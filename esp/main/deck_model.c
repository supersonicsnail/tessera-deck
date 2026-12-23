#include "deck_model.h"

/* Big tables that are not on any hot path go to PSRAM (EXT_RAM_BSS_ATTR, zero-initialised only): internal RAM is
 * where the draw stripes and the console task's stack must fit. When it ran out (the page cache added 36 KB here),
 * that stack landed in the slow RTC RAM and the console, so the host link, ran about 25 times slower. */
#if __has_include("esp_attr.h")
#include "esp_attr.h"
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "deck_model";

static SemaphoreHandle_t s_lock;
static deck_button_t s_buttons[DECK_MAX_BUTTONS];
static int s_button_count;
static uint32_t s_buttons_version = 1;
static uint32_t s_live_version = 1;
static deck_context_t s_context = {"LOCAL", "MAIN", false, 0, 0, 0, 0};
static uint32_t s_context_version = 1;

static deck_event_t s_events[DECK_EVENT_RING];
static int s_event_next; /* next write slot */
static int s_event_last_id;

/* Pending key feedback: a small FIFO so two confirmations inside one UI
 * tick (a key that presses another key) both flash. */
#define DECK_FEEDBACK_QUEUE 8
static struct {
    int button_id;
    deck_feedback_t kind;
    uint32_t seq;
} s_feedback[DECK_FEEDBACK_QUEUE];
static int s_feedback_head, s_feedback_count;
static uint32_t s_feedback_seq;

static bool s_dimmed;
static uint32_t s_wake_seq;
static int64_t s_host_seen_ms = -1;

/* Copy at most dst_size-1 bytes and always NUL-terminate; returns false
 * when the source was truncated so callers can log it. */
static bool copy_text(char *dst, size_t dst_size, const char *src)
{
    if (!src) return false;
    size_t len = strlen(src);
    bool full = len < dst_size;
    if (!full) {
        len = dst_size - 1;
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) --len;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
    /* LVGL does not render control characters; flatten them. */
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)dst[i];
        if (c < 0x20) dst[i] = ' ';
    }
    return full;
}

static void model_lock(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void model_unlock(void)
{
    if (s_lock) xSemaphoreGive(s_lock);
}

static void deck_model_defaults(void);
static void neighbours_reset(void);
void deck_model_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    neighbours_reset();
    model_lock();
    model_unlock();
    deck_model_defaults();
    ESP_LOGI(TAG, "model ready (%d buttons)", s_button_count);
}

static void deck_model_defaults(void)
{
    /* A practical starter deck for a dev panel; the host script can
     * replace the whole set at runtime over POST /api/deck/config.
     * Colors use accent green, muted gray and error red. */
    static const deck_button_t defaults[] = {
        {1, "Build", "bolt", 0x35D07F},
        {2, "Run", "play", 0x35D07F},
        {3, "Test", "ok", 0x35D07F},
        {4, "Deploy", "upload", 0x35D07F},
        {5, "Git", "edit", 0x35D07F},
        {6, "Sync", "loop", 0x35D07F},
        {7, "Pause", "pause", 0xA3B2BC},
        {8, "Stop", "stop", 0xFF7070},
        {9, "Log", "list", 0x35D07F},
        {10, "Alert", "bell", 0xFF7070},
        {11, "Clean", "trash", 0xA3B2BC},
        {12, "Home", "home", 0x35D07F},
    };
    model_lock();
    s_button_count = (int)(sizeof(defaults) / sizeof(defaults[0]));
    memcpy(s_buttons, defaults, sizeof(defaults));
    s_buttons_version++;
    model_unlock();
}

int deck_model_button_count(void)
{
    model_lock();
    int count = s_button_count;
    model_unlock();
    return count;
}

bool deck_model_get_button(int index, deck_button_t *out)
{
    if (!out || index < 0) return false;
    model_lock();
    bool ok = index < s_button_count;
    if (ok) *out = s_buttons[index];
    model_unlock();
    return ok;
}

/* Same tile layout; label text, color and gauge values may differ. */
static bool same_structure(const deck_button_t *a, const deck_button_t *b)
{
    deck_button_t x = *a, y = *b;
    x.gauge_percent = y.gauge_percent = 0;
    memset(x.gauge_text, 0, sizeof(x.gauge_text));
    memset(y.gauge_text, 0, sizeof(y.gauge_text));
    memset(x.label, 0, sizeof(x.label));
    memset(y.label, 0, sizeof(y.label));
    memset(x.sub, 0, sizeof(x.sub));
    memset(y.sub, 0, sizeof(y.sub));
    x.progress = y.progress = 0;
    x.color = y.color = 0;
    return memcmp(&x, &y, sizeof(x)) == 0;
}

bool deck_model_replace_buttons(const deck_button_t *buttons, int count)
{
    if (!buttons || count < 0 || count > DECK_MAX_BUTTONS) return false;
    model_lock();
    /* The host re-pushes the whole layout on every refresh (dynamic titles,
     * page switches). Identical content must not re-render the grid, and
     * changing gauge values must not tear down the tile under a finger. */
    if (count == s_button_count) {
        bool same = true;
        for (int i = 0; same && i < count; ++i) same = same_structure(&s_buttons[i], &buttons[i]);
        if (same) {
            if (memcmp(s_buttons, buttons, sizeof(deck_button_t) * (size_t)count) != 0) {
                memcpy(s_buttons, buttons, sizeof(deck_button_t) * (size_t)count);
                s_live_version++;
            }
            model_unlock();
            return true;
        }
    }
    s_button_count = count;
    memcpy(s_buttons, buttons, sizeof(deck_button_t) * (size_t)count);
    s_buttons_version++;
    model_unlock();
    return true;
}

/* ---- Pages either side (the page cache) --------------------------------------------------------- */
typedef struct {
    deck_button_t buttons[DECK_MAX_BUTTONS];
    int count;                                 /* -1: none */
    char page[DECK_CONTEXT_TEXT_MAX + 1];
    uint32_t version;
} neighbour_t;
EXT_RAM_BSS_ATTR static neighbour_t s_neighbours[2];  /* [0] the page before, [1] the page after; count -1 from init */

/* Zero-initialised in PSRAM, so "none" (-1) is set at init. */
static void neighbours_reset(void)
{
    s_neighbours[0].count = s_neighbours[1].count = -1;
}

static char s_left_page[DECK_CONTEXT_TEXT_MAX + 1];  /* deck_model_page_left */
static int64_t s_left_at_us;

static neighbour_t *neighbour_at(int step)
{
    return step == -1 ? &s_neighbours[0] : step == 1 ? &s_neighbours[1] : NULL;
}

bool deck_model_set_neighbour(int step, const deck_button_t *buttons, int count, const char *page)
{
    neighbour_t *n = neighbour_at(step);
    if (!n || (count > 0 && !buttons) || count > DECK_MAX_BUTTONS) return false;
    model_lock();
    const bool same = n->count == count && strcmp(n->page, page ? page : "") == 0 &&
                      (count <= 0 || memcmp(n->buttons, buttons, sizeof(deck_button_t) * (size_t)count) == 0);
    if (!same) {
        n->count = count;
        if (count > 0) memcpy(n->buttons, buttons, sizeof(deck_button_t) * (size_t)count);
        copy_text(n->page, sizeof(n->page), page ? page : "");
        ++n->version;
    }
    model_unlock();
    return true;
}

int deck_model_neighbour(int step, deck_button_t *out, int max_out, char *page, size_t page_size)
{
    const neighbour_t *n = neighbour_at(step);
    if (!n) return -1;
    model_lock();
    const int count = n->count;
    if (count > 0 && out) memcpy(out, n->buttons, sizeof(deck_button_t) * (size_t)(count < max_out ? count : max_out));
    if (page && page_size) copy_text(page, page_size, n->page);
    model_unlock();
    return count;
}

uint32_t deck_model_neighbour_version(int step)
{
    const neighbour_t *n = neighbour_at(step);
    return n ? n->version : 0;
}

bool deck_model_take_neighbour(int step, uint32_t version, deck_taken_t *taken)
{
    neighbour_t *n = neighbour_at(step), *back = neighbour_at(-step);
    if (!n || !taken) return false;
    model_lock();
    const bool ok = n->version == version && n->count >= 0 && s_context.page_no && s_context.page_no + step >= 1 &&
                    s_context.page_no + step <= s_context.pages;
    if (ok) {
        /* The shown page as the UI built it, or changed since (its widgets then are not the page kept the other way). */
        taken->left_current = s_buttons_version == taken->buttons_version && s_live_version == taken->live_version;
        /* The page left becomes the one the other way; the one beyond the new page is not known yet. */
        back->count = s_button_count;
        memcpy(back->buttons, s_buttons, sizeof(deck_button_t) * (size_t)s_button_count);
        copy_text(back->page, sizeof(back->page), s_context.page);
        ++back->version;
        copy_text(s_left_page, sizeof(s_left_page), s_context.page);
        s_left_at_us = esp_timer_get_time();
        s_button_count = n->count;
        memcpy(s_buttons, n->buttons, sizeof(deck_button_t) * (size_t)n->count);
        ++s_buttons_version;
        copy_text(s_context.page, sizeof(s_context.page), n->page);
        s_context.page_no = (uint8_t)(s_context.page_no + step);
        ++s_context_version;
        n->count = -1;
        ++n->version;
        taken->buttons_version = s_buttons_version;
        taken->live_version = s_live_version;
        taken->behind_version = back->version;
    }
    model_unlock();
    return ok;
}

/* A swipe shows the page ahead at once and tells the host afterwards, so a push of the page it left can still be on its
 * way. For two seconds such a push is taken as stale. */

void deck_model_note_page_left(const char *page)
{
    model_lock();
    copy_text(s_left_page, sizeof(s_left_page), page ? page : "");
    s_left_at_us = esp_timer_get_time();
    model_unlock();
}

void deck_model_page_acknowledged(const char *page)
{
    model_lock();
    if (page && strcmp(page, s_context.page) == 0) s_left_page[0] = '\0';
    model_unlock();
}

bool deck_model_page_left(const char *page)
{
    model_lock();
    const bool left = page && s_left_page[0] && strcmp(page, s_left_page) == 0 &&
                      esp_timer_get_time() - s_left_at_us < 2000000;
    model_unlock();
    return left;
}

void deck_model_clear_neighbours(void)
{
    model_lock();
    for (int i = 0; i < 2; ++i) {
        if (s_neighbours[i].count != -1) {
            s_neighbours[i].count = -1;
            ++s_neighbours[i].version;
        }
    }
    model_unlock();
}

/* ---- Key grid (docs/GRID.md) -------------------------------------------------------------------- */
static deck_grid_t s_grid = {DECK_GRID_DEFAULT_COLS, DECK_GRID_DEFAULT_ROWS};
static deck_grid_t s_grids[DECK_GRIDS_MAX] = {{DECK_GRID_DEFAULT_COLS, DECK_GRID_DEFAULT_ROWS}};
static int s_grid_count = 1;

bool deck_grid_valid(deck_grid_t grid)
{
    return grid.cols >= 1 && grid.cols <= DECK_GRID_MAX_COLS && grid.rows >= 1 && grid.rows <= DECK_GRID_MAX_ROWS &&
           grid.cols * grid.rows <= DECK_MAX_BUTTONS;
}

bool deck_grid_equal(deck_grid_t a, deck_grid_t b)
{
    return a.cols == b.cols && a.rows == b.rows;
}

bool deck_grid_parse(const char *text, deck_grid_t *out)
{
    if (!text || !out || text[0] < '1' || text[0] > '9' || text[1] != 'x' || text[2] < '1' || text[2] > '9' || text[3])
        return false;
    const deck_grid_t grid = {(uint8_t)(text[0] - '0'), (uint8_t)(text[2] - '0')};
    if (!deck_grid_valid(grid)) return false;
    *out = grid;
    return true;
}

static uint8_t span_of(const deck_button_t *button)
{
    return button->span > 1 ? button->span : 1;
}

int deck_grid_convert(deck_button_t *buttons, int count, deck_grid_t from, deck_grid_t to)
{
    if (!buttons || count <= 0 || count > DECK_MAX_BUTTONS || !deck_grid_valid(from) || !deck_grid_valid(to)) return 0;
    bool used[DECK_GRID_MAX_ROWS][DECK_GRID_MAX_COLS] = {{false}};
    int order[DECK_MAX_BUTTONS] = {0}, moving[DECK_MAX_BUTTONS] = {0}, moving_count = 0;
    int slot[DECK_MAX_BUTTONS];   /* the new id, 0 while hidden */
    uint8_t span[DECK_MAX_BUTTONS];
    for (int i = 0; i < count; ++i) {  /* slot order: the stored order does not change the result */
        int at = i;
        while (at > 0 && buttons[order[at - 1]].id > buttons[i].id) { order[at] = order[at - 1]; --at; }
        order[at] = i;
        slot[i] = 0;
        span[i] = 0;
    }
    for (int n = 0; n < count; ++n) {
        const int i = order[n], index = buttons[i].id - 1, width = span_of(&buttons[i]);
        if (index < 0 || index >= from.cols * from.rows) continue;
        const int row = index / from.cols, col = index % from.cols;
        if (row >= to.rows || col >= to.cols || used[row][col]) continue;  /* outside, or a key that stays is there */
        bool room = col + width <= to.cols;
        for (int w = 0; room && w < width; ++w) room = !used[row][col + w];
        if (!room) { moving[moving_count++] = i; continue; }  /* after the keys that keep their place */
        for (int w = 0; w < width; ++w) used[row][col + w] = true;
        slot[i] = row * to.cols + col + 1;
        span[i] = (uint8_t)width;
    }
    for (int n = 0; n < moving_count; ++n) {
        const int i = moving[n], index = buttons[i].id - 1, width = span_of(&buttons[i]);
        const int row = index / from.cols, col = index % from.cols, start = to.cols - width;
        bool room = start >= 0 && start < col;  /* slide left just far enough */
        for (int w = 0; room && w < width; ++w) room = !used[row][start + w];
        int at = start, fit = width;
        if (!room) {  /* else shrink in place, a live key to no less than 2 */
            at = col;
            fit = width < to.cols - col ? width : to.cols - col;
            for (; fit >= (buttons[i].live ? 2 : 1); --fit) {
                bool free = true;
                for (int w = 0; free && w < fit; ++w) free = !used[row][col + w];
                if (free) break;
            }
            if (fit < (buttons[i].live ? 2 : 1)) continue;
        }
        for (int w = 0; w < fit; ++w) used[row][at + w] = true;
        slot[i] = row * to.cols + at + 1;
        span[i] = (uint8_t)fit;
    }
    /* Static, not on the stack (32 keys are about 5 KB): the callers never overlap. The boot restore runs before the
     * USB console task starts, and AD_GRID runs on that task. */
    EXT_RAM_BSS_ATTR static deck_button_t kept[DECK_MAX_BUTTONS];
    int kept_count = 0;
    for (int first = 1; first <= to.cols * to.rows; ++first)
        for (int i = 0; i < count; ++i)
            if (slot[i] == first) {
                kept[kept_count] = buttons[i];
                kept[kept_count].id = first;
                kept[kept_count].span = span[i];
                ++kept_count;
            }
    memcpy(buttons, kept, sizeof(deck_button_t) * (size_t)kept_count);
    return kept_count;
}

deck_grid_t deck_model_grid(void)
{
    model_lock();
    const deck_grid_t grid = s_grid;
    model_unlock();
    return grid;
}

void deck_model_offer_grids(const deck_grid_t *grids, int count)
{
    if (!grids || count < 1) return;
    model_lock();
    s_grid_count = 0;
    for (int i = 0; i < count && s_grid_count < DECK_GRIDS_MAX; ++i)
        if (deck_grid_valid(grids[i])) s_grids[s_grid_count++] = grids[i];
    if (!s_grid_count) s_grids[s_grid_count++] = (deck_grid_t){DECK_GRID_DEFAULT_COLS, DECK_GRID_DEFAULT_ROWS};
    model_unlock();
}

int deck_model_grids(deck_grid_t *out, int max_out)
{
    model_lock();
    int count = 0;
    for (; out && count < s_grid_count && count < max_out; ++count) out[count] = s_grids[count];
    model_unlock();
    return count;
}

bool deck_model_grid_offered(deck_grid_t grid)
{
    model_lock();
    bool offered = false;
    for (int i = 0; i < s_grid_count; ++i) offered |= deck_grid_equal(s_grids[i], grid);
    model_unlock();
    return offered;
}

bool deck_model_set_grid(deck_grid_t grid)
{
    if (!deck_model_grid_offered(grid)) return false;
    model_lock();
    if (!deck_grid_equal(grid, s_grid)) {
        s_button_count = deck_grid_convert(s_buttons, s_button_count, s_grid, grid);
        s_grid = grid;
        s_buttons_version++;  /* the UI rebuilds the deck for the new grid */
        for (int i = 0; i < 2; ++i) {  /* the pages kept ahead were placed for the old grid: the host sends them again */
            s_neighbours[i].count = -1;
            ++s_neighbours[i].version;
        }
    }
    model_unlock();
    return true;
}

uint32_t deck_model_buttons_version(void)
{
    return s_buttons_version; /* atomic-enough read of a uint32 */
}

uint32_t deck_model_live_version(void)
{
    return s_live_version;
}

void deck_model_set_context(const char *profile, const char *page, bool can_go_back)
{
    deck_model_set_context_at(profile, page, can_go_back, 0, 0, 0, 0);
}

static uint8_t place_or_zero(int no, int count)
{
    return no >= 1 && no <= count && count <= 255 ? (uint8_t)no : 0;
}

void deck_model_set_context_at(const char *profile, const char *page, bool can_go_back, int page_no, int pages,
                               int profile_no, int profiles)
{
    deck_context_t next = {};
    copy_text(next.profile, sizeof(next.profile), profile ? profile : "LOCAL");
    copy_text(next.page, sizeof(next.page), page ? page : "MAIN");
    next.can_go_back = can_go_back;
    next.page_no = place_or_zero(page_no, pages);
    next.pages = next.page_no ? (uint8_t)pages : 0;
    next.profile_no = place_or_zero(profile_no, profiles);
    next.profiles = next.profile_no ? (uint8_t)profiles : 0;
    model_lock();
    if (memcmp(&next, &s_context, sizeof(next)) != 0) {
        s_context = next;
        ++s_context_version;
    }
    model_unlock();
}

deck_context_t deck_model_context(void)
{
    model_lock(); deck_context_t copy=s_context; model_unlock(); return copy;
}

uint32_t deck_model_context_version(void) { return s_context_version; }

static uint32_t record_event(int button_id, bool hold, uint32_t layout)
{
    model_lock();
    if (layout && layout != s_buttons_version) {
        model_unlock();
        ESP_LOGI(TAG, "press for button id %d dropped: the layout changed under the finger", button_id);
        return 0;
    }
    deck_button_t *button = NULL;
    for (int i = 0; i < s_button_count; ++i) {
        if (s_buttons[i].id == button_id) {
            button = &s_buttons[i];
            break;
        }
    }
    if (!button) {
        model_unlock();
        ESP_LOGW(TAG, "press for unknown button id %d", button_id);
        return 0;
    }
    deck_event_t *slot = &s_events[s_event_next];
    s_event_next = (s_event_next + 1) % DECK_EVENT_RING;
    slot->id = ++s_event_last_id;
    slot->button_id = button_id;
    slot->hold = hold;
    copy_text(slot->label, sizeof(slot->label), button->label);
    slot->timestamp_ms = esp_timer_get_time() / 1000;
    uint32_t id = (uint32_t)slot->id;
    char label[sizeof(slot->label)];
    memcpy(label, slot->label, sizeof(label));
    model_unlock();
    /* Log from the local copy: another task may recycle the ring slot once unlocked. */
    ESP_LOGI(TAG, "deck event #%u: %s (%d)", (unsigned)id, label, button_id);
    return id;
}

uint32_t deck_model_record_press(int button_id)
{
    return record_event(button_id, false, 0);
}

uint32_t deck_model_record_hold(int button_id)
{
    return record_event(button_id, true, 0);
}

uint32_t deck_model_record_touch(int button_id, bool hold, uint32_t layout)
{
    return record_event(button_id, hold, layout);
}

int deck_model_events_since(int since_id, deck_event_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;
    model_lock();
    int written = 0;
    /* Ring holds the newest DECK_EVENT_RING events; walk oldest first. */
    for (int i = DECK_EVENT_RING; i > 0 && written < max_out; --i) {
        const deck_event_t *slot = &s_events[(s_event_next + DECK_EVENT_RING - i) % DECK_EVENT_RING];
        if (slot->id <= 0 || slot->id <= since_id) continue;
        out[written++] = *slot;
    }
    model_unlock();
    return written;
}

int deck_model_last_event_id(void)
{
    model_lock();
    int id = s_event_last_id;
    model_unlock();
    return id;
}

void deck_model_request_feedback(int button_id, deck_feedback_t kind)
{
    model_lock();
    if (s_feedback_count == DECK_FEEDBACK_QUEUE) { /* drop the oldest */
        s_feedback_head = (s_feedback_head + 1) % DECK_FEEDBACK_QUEUE;
        --s_feedback_count;
    }
    int at = (s_feedback_head + s_feedback_count) % DECK_FEEDBACK_QUEUE;
    s_feedback[at].button_id = button_id;
    s_feedback[at].kind = kind;
    s_feedback[at].seq = ++s_feedback_seq;
    ++s_feedback_count;
    model_unlock();
}

uint32_t deck_model_take_feedback(int *button_id, deck_feedback_t *kind)
{
    model_lock();
    uint32_t seq = 0;
    if (s_feedback_count) {
        seq = s_feedback[s_feedback_head].seq;
        if (button_id) *button_id = s_feedback[s_feedback_head].button_id;
        if (kind) *kind = s_feedback[s_feedback_head].kind;
        s_feedback_head = (s_feedback_head + 1) % DECK_FEEDBACK_QUEUE;
        --s_feedback_count;
    }
    model_unlock();
    return seq;
}

void deck_model_set_dimmed(bool dimmed)
{
    model_lock(); s_dimmed = dimmed; model_unlock();
}

bool deck_model_dimmed(void)
{
    model_lock(); bool dimmed = s_dimmed; model_unlock(); return dimmed;
}

static int s_screen_request = -1;
static deck_screen_t s_screen = DECK_SCREEN_DECK;
static bool s_touch_return;
static char s_ambient[DECK_AMBIENT_MAX + 1];
static uint32_t s_ambient_version = 1;

void deck_model_request_screen(deck_screen_t screen)
{
    model_lock(); s_screen_request = screen; model_unlock();
}

int deck_model_take_screen_request(void)
{
    model_lock(); int request = s_screen_request; s_screen_request = -1; model_unlock();
    return request;
}

void deck_model_set_screen(deck_screen_t screen)
{
    model_lock(); s_screen = screen; model_unlock();
}

deck_screen_t deck_model_screen(void)
{
    model_lock(); deck_screen_t screen = s_screen; model_unlock(); return screen;
}

void deck_model_note_touch_return(void)
{
    model_lock(); s_touch_return = true; model_unlock();
}

bool deck_model_take_touch_return(void)
{
    model_lock(); bool value = s_touch_return; s_touch_return = false; model_unlock();
    return value;
}

void deck_model_set_ambient(const char *line)
{
    model_lock();
    if (strncmp(s_ambient, line ? line : "", sizeof(s_ambient)) != 0) {
        copy_text(s_ambient, sizeof(s_ambient), line ? line : "");
        ++s_ambient_version;
    }
    model_unlock();
}

void deck_model_ambient(char *out, size_t size)
{
    model_lock(); copy_text(out, size, s_ambient); model_unlock();
}

uint32_t deck_model_ambient_version(void)
{
    model_lock(); uint32_t version = s_ambient_version; model_unlock();
    return version;
}

static bool s_locked;
static int s_brightness = 100, s_brightness_wanted = -1;
static bool s_brightness_save;

void deck_model_set_locked(bool locked)
{
    model_lock(); s_locked = locked; model_unlock();
}

bool deck_model_locked(void)
{
    model_lock(); bool locked = s_locked; model_unlock(); return locked;
}

void deck_model_set_brightness(int level)
{
    model_lock(); s_brightness = level; model_unlock();
}

int deck_model_brightness(void)
{
    model_lock(); int level = s_brightness; model_unlock(); return level;
}

void deck_model_request_brightness(int level, bool save)
{
    if (level < 1 || level > 100) return;
    /* A save stays pending until main takes it, even if a later drag step only previews. */
    model_lock(); s_brightness = s_brightness_wanted = level; s_brightness_save = s_brightness_save || save; model_unlock();
}

bool deck_model_take_brightness_request(int *level, bool *save)
{
    model_lock();
    const bool pending = s_brightness_wanted >= 0;
    if (pending) { *level = s_brightness_wanted; *save = s_brightness_save; s_brightness_wanted = -1; s_brightness_save = false; }
    model_unlock();
    return pending;
}

void deck_model_request_wake(void)
{
    model_lock(); s_dimmed = false; ++s_wake_seq; model_unlock();
}

uint32_t deck_model_wake_sequence(void)
{
    model_lock(); uint32_t seq = s_wake_seq; model_unlock(); return seq;
}

void deck_model_note_host(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    model_lock(); s_host_seen_ms = now; model_unlock();
}

bool deck_model_host_linked(int64_t timeout_ms)
{
    int64_t now = esp_timer_get_time() / 1000;
    model_lock(); int64_t seen = s_host_seen_ms; model_unlock();
    return seen >= 0 && now - seen <= timeout_ms;
}

static const char *text_of(const cJSON *item, const char *key);

static bool parse_color_hex(const char *text, uint32_t *out)
{
    if (!text) return false;
    while (*text == ' ') ++text;
    if (text[0] == '#') ++text;
    if (strlen(text) != 6) return false;
    uint32_t value = 0;
    for (int i = 0; i < 6; ++i) {
        char c = text[i];
        int digit = c >= '0' && c <= '9' ? c - '0' :
                    c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                    c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) return false;
        value = (value << 4) | (uint32_t)digit;
    }
    *out = value;
    return true;
}

deck_layout_result_t deck_model_layout_from_json(const char *json_text, const deck_grid_t *want, deck_button_t *out,
                                                 int max_out, int *count, deck_grid_t *grid_out)
{
    if (!json_text || !out || max_out <= 0 || !count) return DECK_LAYOUT_INVALID;
    cJSON *json = cJSON_Parse(json_text);
    if (!json) return DECK_LAYOUT_INVALID;
    const cJSON *buttons = cJSON_GetObjectItemCaseSensitive(json, "buttons");
    /* "grid":[cols,rows] names the grid the ids count in (protocol 5); a layout without it is 6 x 3. */
    deck_grid_t grid = {DECK_GRID_DEFAULT_COLS, DECK_GRID_DEFAULT_ROWS};
    const cJSON *grid_json = cJSON_GetObjectItemCaseSensitive(json, "grid");
    bool valid = cJSON_IsArray(buttons);
    if (grid_json) {
        const cJSON *cols = cJSON_GetArrayItem(grid_json, 0), *rows = cJSON_GetArrayItem(grid_json, 1);
        valid = valid && cJSON_IsArray(grid_json) && cJSON_GetArraySize(grid_json) == 2 && cJSON_IsNumber(cols) &&
                cJSON_IsNumber(rows) && cols->valuedouble == (int)cols->valuedouble && rows->valuedouble == (int)rows->valuedouble &&
                cols->valuedouble >= 1 && cols->valuedouble <= DECK_GRID_MAX_COLS && rows->valuedouble >= 1 &&
                rows->valuedouble <= DECK_GRID_MAX_ROWS;
        if (valid) grid = (deck_grid_t){(uint8_t)cols->valueint, (uint8_t)rows->valueint};
        valid = valid && deck_grid_valid(grid);
    }
    if (valid && want && !deck_grid_equal(*want, grid)) {
        cJSON_Delete(json);
        if (grid_out) *grid_out = grid;
        return DECK_LAYOUT_OTHER_GRID;
    }
    const int slots = grid.cols * grid.rows;
    valid = valid && cJSON_GetArraySize(buttons) <= max_out && cJSON_GetArraySize(buttons) <= slots;
    int parsed = 0;
    for (cJSON *item = valid ? buttons->child : NULL; item && parsed < max_out;
         item = item->next) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        const cJSON *label = cJSON_GetObjectItemCaseSensitive(item, "label");
        const cJSON *icon = cJSON_GetObjectItemCaseSensitive(item, "icon");
        const cJSON *color = cJSON_GetObjectItemCaseSensitive(item, "color");
        if (!cJSON_IsNumber(id) || id->valuedouble < 1 || id->valuedouble > slots ||
            id->valuedouble != (int)id->valuedouble ||
            !cJSON_IsString(label) || label->valuestring[0] == '\0') {
            valid = false;
            break;
        }
        for (int previous = 0; previous < parsed; ++previous)
            if (out[previous].id == (int)id->valuedouble) valid = false;
        if (!valid) break;
        memset(&out[parsed], 0, sizeof(out[parsed]));
        out[parsed].id = (int)id->valuedouble;
        copy_text(out[parsed].label, sizeof(out[parsed].label), label->valuestring);
        snprintf(out[parsed].icon, sizeof(out[parsed].icon), "%s",
                 cJSON_IsString(icon) && icon->valuestring[0] ? icon->valuestring : "ok");
        uint32_t color_value = 0x35D07F;
        if (color && (!cJSON_IsString(color) || !parse_color_hex(color->valuestring, &color_value))) {
            valid = false;
            break;
        }
        out[parsed].color = color_value;
        const cJSON *gauge = cJSON_GetObjectItemCaseSensitive(item, "gauge");
        if (cJSON_IsObject(gauge)) {
            const cJSON *percent = cJSON_GetObjectItemCaseSensitive(gauge, "p");
            const cJSON *gauge_text = cJSON_GetObjectItemCaseSensitive(gauge, "t");
            if (!cJSON_IsNumber(percent) || !cJSON_IsString(gauge_text)) {valid = false; break;}
            out[parsed].has_gauge = true;
            out[parsed].gauge_percent = (uint8_t)(percent->valuedouble < 0 ? 0 : percent->valuedouble > 100 ? 100 : percent->valuedouble);
            copy_text(out[parsed].gauge_text, sizeof(out[parsed].gauge_text), gauge_text->valuestring);
            const cJSON *badge = cJSON_GetObjectItemCaseSensitive(gauge, "b");
            if (cJSON_IsString(badge)) snprintf(out[parsed].gauge_badge, sizeof(out[parsed].gauge_badge), "%s", badge->valuestring);
        }
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(item, "title");
        const cJSON *size = cJSON_GetObjectItemCaseSensitive(title, "size");
        const cJSON *position = cJSON_GetObjectItemCaseSensitive(title, "position");
        if (cJSON_IsNumber(size)) {
            if (size->valueint != 16 && size->valueint != 20 && size->valueint != 24 && size->valueint != 28) {valid=false;break;}
            out[parsed].title_size=size->valueint;
        }
        out[parsed].title_bold=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(title,"bold"));
        {
            const cJSON *span = cJSON_GetObjectItemCaseSensitive(item, "span");
            out[parsed].span = 1;
            if (span) {
                if (!cJSON_IsNumber(span) || span->valuedouble < 1 || span->valuedouble > 3) {valid = false; break;}
                out[parsed].span = (uint8_t)span->valueint;
            }
            copy_text(out[parsed].sub, sizeof(out[parsed].sub), text_of(item, "sub"));
            const cJSON *progress = cJSON_GetObjectItemCaseSensitive(item, "progress");
            if (cJSON_IsNumber(progress)) {
                out[parsed].has_progress = true;
                out[parsed].progress = (uint8_t)(progress->valuedouble < 0 ? 0 : progress->valuedouble > 100 ? 100 : progress->valuedouble);
            }
            out[parsed].ring = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "ring"));
        }
        out[parsed].has_hold=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item,"hold"));
        out[parsed].has_double=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item,"double"));
        {const cJSON *confirm=cJSON_GetObjectItemCaseSensitive(item,"cf");out[parsed].confirm=cJSON_IsTrue(confirm)||(cJSON_IsNumber(confirm)&&confirm->valueint==1);}
        {const cJSON *live=cJSON_GetObjectItemCaseSensitive(item,"live");out[parsed].live=cJSON_IsTrue(live)||(cJSON_IsNumber(live)&&live->valueint==1);}
        {
            const struct {const char *key; uint8_t bit; uint32_t *target;} styles[] = {
                {"bg", DECK_STYLE_BG, &out[parsed].bg}, {"text_color", DECK_STYLE_TEXT, &out[parsed].text},
                {"border", DECK_STYLE_BORDER, &out[parsed].border}};
            for (size_t s = 0; s < sizeof(styles) / sizeof(styles[0]); ++s) {
                const cJSON *value = cJSON_GetObjectItemCaseSensitive(item, styles[s].key);
                if (!value) continue;
                if (!cJSON_IsString(value) || !parse_color_hex(value->valuestring, styles[s].target)) {valid = false; break;}
                out[parsed].style |= styles[s].bit;
            }
            if (!valid) break;
        }
        if (cJSON_IsString(position)) {
            if (!strcmp(position->valuestring,"top")) out[parsed].title_position=1;
            else if (!strcmp(position->valuestring,"middle")) out[parsed].title_position=2;
            else if (!strcmp(position->valuestring,"hidden")) out[parsed].title_position=3;
            else if (strcmp(position->valuestring,"bottom")) {valid=false;break;}
        }
        ++parsed;
    }
    cJSON_Delete(json);
    if (!valid) return DECK_LAYOUT_INVALID;
    *count = parsed;
    if (grid_out) *grid_out = grid;
    return DECK_LAYOUT_OK;
}

bool deck_model_buttons_from_json(const char *json_text, deck_button_t *out,
                                  int max_out, int *count)
{
    const deck_grid_t grid = deck_model_grid();
    return deck_model_layout_from_json(json_text, &grid, out, max_out, count, NULL) == DECK_LAYOUT_OK;
}


/* ---- Cockpit screens: T3, mixer, PC status ------------------------------------------------------ */
static deck_fader_t s_faders[DECK_FADERS_MAX];
static deck_stat_t s_stats[DECK_STATS_MAX];
static int s_fader_count, s_stat_count;
static uint32_t s_faders_version = 1, s_stats_version = 1;

#define DECK_LINE_QUEUE 8
#define DECK_LINE_MAX 96
static char s_lines[DECK_LINE_QUEUE][DECK_LINE_MAX];
static int s_line_head, s_line_count;

/* An id travels back to the host inside a JSON string, so it may not contain what would end that string. */
static bool id_is_safe(const char *id)
{
    if (!id || !id[0] || strlen(id) > DECK_ID_MAX) return false;
    for (const char *c = id; *c; ++c) {
        if ((unsigned char)*c < 0x20 || *c == '"' || *c == '\\') return false;
    }
    return true;
}

static const char *text_of(const cJSON *item, const char *key)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(item, key);
    return cJSON_IsString(value) ? value->valuestring : "";
}

static uint8_t percent_of(const cJSON *item, const char *key)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(item, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < 0) return 0;
    return (uint8_t)(value->valuedouble > 100 ? 100 : value->valuedouble);
}

/* Parses {"<key>":[...]} with at most `max` entries; NULL when the text is not that. */
static cJSON *list_from_json(const char *json_text, const char *key, int max, const cJSON **list)
{
    cJSON *json = json_text ? cJSON_Parse(json_text) : NULL;
    *list = json ? cJSON_GetObjectItemCaseSensitive(json, key) : NULL;
    if (!cJSON_IsArray(*list) || cJSON_GetArraySize(*list) > max) {
        cJSON_Delete(json);
        return NULL;
    }
    return json;
}

/* ---- The T3 screen (host/t3_link.py) ------------------------------------------------------------- */
static deck_t3_lane_t s_t3[DECK_T3_MAX];
static int s_t3_count;
static char s_t3_problem[96];
static bool s_t3_auth;
static uint32_t s_t3_version = 1, s_t3_detail_version = 1, s_t3_text_version = 1;
EXT_RAM_BSS_ATTR static deck_t3_detail_t s_t3_detail;
static bool s_t3_open;
/* The opened thread's message: pieces i of n arrive in order (the host sends them in one go). The UI task reads
 * s_t3_text_done; the console task only writes s_t3_text before it sets s_t3_text_done again. */
static char *s_t3_text;
static size_t s_t3_text_used;
static int s_t3_text_next, s_t3_text_pieces;
static bool s_t3_text_done;
static char s_t3_text_id[9];

static uint8_t t3_state_of(const char *code)
{
    switch (code[0]) {
        case 'r': return DECK_T3_WORKING;
        case 'w': return DECK_T3_WAITING;
        case 'd': return DECK_T3_DONE;
        case 'f': return DECK_T3_FAILED;
        case 's': return DECK_T3_STOPPED;
        default: return DECK_T3_IDLE;
    }
}

/* A handle is the host's eight hex digits: nothing that could end the JSON string it travels back in. */
static bool t3_id_is_safe(const char *id)
{
    if (strlen(id) != 8) return false;
    for (const char *c = id; *c; ++c) {
        if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) return false;
    }
    return true;
}

EXT_RAM_BSS_ATTR static deck_t3_lane_t s_history[DECK_T3_MAX];
static int s_history_count;
static bool s_history_prev, s_history_more;

int deck_model_t3_history(deck_t3_lane_t *out, bool *prev, bool *more)
{
    model_lock();
    memcpy(out, s_history, sizeof(s_history));
    *prev = s_history_prev;
    *more = s_history_more;
    int count = s_history_count;
    model_unlock();
    return count;
}

/* One bounded compressed picture in flight. Transfer ownership to the UI only when every
 * run is present and the decoded length matches. A new detail invalidates a partial upload. */
static uint8_t *s_runs;
static int s_run_chars, s_received, s_width, s_height, s_pixels;

static void discard_tiles(void)
{
    heap_caps_free(s_runs);
    s_runs = NULL;
}

bool deck_model_t3_tile_from_json(const char *line)
{
    cJSON *json = cJSON_Parse(line);
    if (!json) return false;
    const char *id = text_of(json, "id");
    const char *data = text_of(json, "d");
    const int size = strlen(data);
    int fields[4];
    const char *keys[] = {"i","n","w","h"};
    for (int k = 0; k < 4; k++) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, keys[k]);
        if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint) {
            cJSON_Delete(json);
            return false;
        }
        fields[k] = item->valueint;
    }
    const int offset = fields[0], total = fields[1], w = fields[2], h = fields[3];
    bool ok = offset >= 0 && total > 0 && total <= 1048576 && offset <= total - size &&
              size > 0 && size <= 960 && !(size % 4) && !(total % 4) &&
              w >= 256 && w <= 1024 && h > 0 && h <= 4800;
    model_lock();
    ok = ok && s_t3_open && !strcmp(id, s_t3_detail.id);
    if (ok && !offset) {
        discard_tiles();
        s_runs = heap_caps_malloc((size_t)(total / 4 * 3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_run_chars = total;
        s_width = w;
        s_height = h;
        s_received = s_pixels = 0;
    }
    ok = ok && s_runs && offset == s_received && total == s_run_chars && w == s_width && h == s_height;
    if (ok) {
        static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; ok && i < size; i += 4) {
            unsigned run = 0;
            for (int j = 0; j < 4; j++) {
                const char *digit = strchr(alphabet, data[i+j]);
                if (!digit) { ok = false; break; }
                run = (run << 6) | (unsigned)(digit - alphabet);
            }
            int pos = (offset+i)/4*3;
            s_runs[pos] = run >> 16;
            s_runs[pos+1] = run >> 8;
            s_runs[pos+2] = run;
            s_pixels += run >> 16;
            if (!(run >> 16) || s_pixels > w*h) ok = false;
        }
        s_received += size;
        if (s_received == total && s_pixels != w*h) ok = false;
        if (!ok) discard_tiles();
    }
    model_unlock();
    cJSON_Delete(json);
    return ok;
}

uint8_t *deck_model_t3_take_picture(const char *id, int width, int *height)
{
    model_lock();
    uint8_t *runs = NULL;
    if (s_runs && s_received == s_run_chars && width == s_width && !strcmp(id, s_t3_detail.id)) {
        runs = s_runs;
        s_runs = NULL;
        *height = s_height;
    }
    model_unlock();
    return runs;
}

bool deck_model_t3_from_json(const char *json_text)
{
    const cJSON *list = NULL;
    cJSON *json = list_from_json(json_text, "t3", DECK_T3_MAX, &list);
    if (!json) return false;
    deck_t3_lane_t parsed[DECK_T3_MAX];
    memset(parsed, 0, sizeof(parsed));
    int count = 0;
    bool valid = true;
    for (const cJSON *item = list->child; item; item = item->next) {
        const char *id = text_of(item, "id");
        if (!t3_id_is_safe(id)) { valid = false; break; }
        copy_text(parsed[count].id, sizeof(parsed[count].id), id);
        copy_text(parsed[count].name, sizeof(parsed[count].name), text_of(item, "n"));
        copy_text(parsed[count].project, sizeof(parsed[count].project), text_of(item, "p"));
        copy_text(parsed[count].text, sizeof(parsed[count].text), text_of(item, "x"));
        copy_text(parsed[count].at, sizeof(parsed[count].at), text_of(item, "at"));
        parsed[count].state = t3_state_of(text_of(item, "s"));
        ++count;
    }
    char problem[sizeof(s_t3_problem)] = "";
    copy_text(problem, sizeof(problem), text_of(json, "e"));
    const cJSON *auth = cJSON_GetObjectItemCaseSensitive(json, "auth");
    if (valid && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "history"))) {
        model_lock();
        memcpy(s_history, parsed, sizeof(parsed));
        s_history_count = count;
        s_history_prev = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "prev"));
        s_history_more = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "more"));
        ++s_t3_version;
        model_unlock();
        cJSON_Delete(json);
        return true;
    }
    const bool needs_sign_in = cJSON_IsNumber(auth) && auth->valueint == 1;
    cJSON_Delete(json);
    if (!valid) return false;
    model_lock();
    if (count != s_t3_count || memcmp(parsed, s_t3, sizeof(parsed)) != 0 || strcmp(problem, s_t3_problem) != 0
        || needs_sign_in != s_t3_auth) {
        memcpy(s_t3, parsed, sizeof(parsed));
        s_t3_count = count;
        memcpy(s_t3_problem, problem, sizeof(problem));
        s_t3_auth = needs_sign_in;
        ++s_t3_version;
    }
    model_unlock();
    return true;
}

int deck_model_t3(deck_t3_lane_t *out, int max_out)
{
    if (!out) return 0;
    model_lock();
    int count = s_t3_count < max_out ? s_t3_count : max_out;
    if (count > 0) memcpy(out, s_t3, sizeof(deck_t3_lane_t) * (size_t)count);
    model_unlock();
    return count;
}

void deck_model_t3_problem(char *out, size_t size, bool *needs_sign_in)
{
    model_lock();
    if (out && size) copy_text(out, size, s_t3_problem);
    if (needs_sign_in) *needs_sign_in = s_t3_auth;
    model_unlock();
}

uint32_t deck_model_t3_version(void) { return s_t3_version; }

bool deck_model_t3_detail_from_json(const char *json_text)
{
    cJSON *json = json_text ? cJSON_Parse(json_text) : NULL;
    if (!cJSON_IsObject(json) || !t3_id_is_safe(text_of(json, "id"))) {
        cJSON_Delete(json);
        return false;
    }
    deck_t3_detail_t *parsed = calloc(1, sizeof(*parsed));
    if (!parsed) {
        cJSON_Delete(json);
        return false;
    }
    bool valid = true;
    copy_text(parsed->id, sizeof(parsed->id), text_of(json, "id"));
    copy_text(parsed->name, sizeof(parsed->name), text_of(json, "n"));
    copy_text(parsed->project, sizeof(parsed->project), text_of(json, "p"));
    parsed->state = t3_state_of(text_of(json, "s"));
    const char *key = text_of(json, "k");
    if (key && strlen(key) == 8 && strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == 8)
        copy_text(parsed->request_key, sizeof(parsed->request_key), key);
    const cJSON *questions = cJSON_GetObjectItemCaseSensitive(json, "q");
    if (questions && (!cJSON_IsArray(questions) || cJSON_GetArraySize(questions) > DECK_T3_QUESTIONS_MAX)) valid = false;
    for (const cJSON *item = questions ? questions->child : NULL; valid && item; item = item->next) {
        deck_t3_question_t *question = &parsed->questions[parsed->question_count++];
        copy_text(question->header, sizeof(question->header), text_of(item, "h"));
        copy_text(question->text, sizeof(question->text), text_of(item, "t"));
        const cJSON *multi = cJSON_GetObjectItemCaseSensitive(item, "m");
        question->multi = cJSON_IsNumber(multi) && multi->valueint == 1;
        const cJSON *options = cJSON_GetObjectItemCaseSensitive(item, "o");
        if (!cJSON_IsArray(options) || cJSON_GetArraySize(options) < 1 || cJSON_GetArraySize(options) > DECK_T3_OPTIONS_MAX) {
            valid = false;
            break;
        }
        for (const cJSON *option = options->child; option; option = option->next) {
            if (!cJSON_IsString(option)) { valid = false; break; }
            copy_text(question->options[question->option_count++], sizeof(question->options[0]), option->valuestring);
        }
    }
    const cJSON *replies = cJSON_GetObjectItemCaseSensitive(json, "r");
    if (replies && (!cJSON_IsArray(replies) || cJSON_GetArraySize(replies) > DECK_T3_REPLIES_MAX)) valid = false;
    for (const cJSON *reply = replies ? replies->child : NULL; valid && reply; reply = reply->next) {
        if (!cJSON_IsString(reply)) { valid = false; break; }
        copy_text(parsed->replies[parsed->reply_count++], sizeof(parsed->replies[0]), reply->valuestring);
    }
    cJSON_Delete(json);
    if (valid) {
        model_lock();
        discard_tiles();
        s_t3_detail = *parsed;
        s_t3_open = true;
        ++s_t3_detail_version;
        model_unlock();
    }
    free(parsed);
    return valid;
}

bool deck_model_t3_detail(deck_t3_detail_t *out)
{
    model_lock();
    const bool open = s_t3_open;
    if (open && out) *out = s_t3_detail;
    model_unlock();
    return open;
}

void deck_model_t3_detail_clear(void)
{
    model_lock();
    discard_tiles();
    s_t3_open = false;
    s_t3_text_done = false;
    s_t3_text_pieces = 0;
    ++s_t3_detail_version;
    ++s_t3_text_version;
    model_unlock();
}

uint32_t deck_model_t3_detail_version(void) { return s_t3_detail_version; }

bool deck_model_t3_text_from_json(const char *json_text)
{
    cJSON *json = json_text ? cJSON_Parse(json_text) : NULL;
    const cJSON *index = json ? cJSON_GetObjectItemCaseSensitive(json, "i") : NULL;
    const cJSON *pieces = json ? cJSON_GetObjectItemCaseSensitive(json, "n") : NULL;
    const cJSON *text = json ? cJSON_GetObjectItemCaseSensitive(json, "t") : NULL;
    const char *id = json ? text_of(json, "id") : "";
    if (!cJSON_IsNumber(index) || !cJSON_IsNumber(pieces) || !cJSON_IsString(text) || !t3_id_is_safe(id)
        || pieces->valueint < 1 || pieces->valueint > 64 || index->valueint < 0 || index->valueint >= pieces->valueint) {
        cJSON_Delete(json);
        return false;
    }
    if (!s_t3_text) s_t3_text = malloc(DECK_T3_TEXT_MAX);  /* over the internal-RAM limit: lands in PSRAM */
    if (!s_t3_text) {
        cJSON_Delete(json);
        return false;
    }
    model_lock();
    if (index->valueint == 0) {  /* a new message starts: the UI stops reading the old one until this one is whole */
        s_t3_text_done = false;
        s_t3_text_used = 0;
        s_t3_text_next = 0;
        s_t3_text_pieces = pieces->valueint;
        copy_text(s_t3_text_id, sizeof(s_t3_text_id), id);
    }
    bool ok = index->valueint == s_t3_text_next && pieces->valueint == s_t3_text_pieces && !strcmp(id, s_t3_text_id);
    if (ok) {
        size_t length = strlen(text->valuestring);
        if (s_t3_text_used + length >= DECK_T3_TEXT_MAX) {  /* the host caps the message; cut on a character */
            length = DECK_T3_TEXT_MAX - 1 - s_t3_text_used;
            while (length > 0 && ((unsigned char)text->valuestring[length] & 0xC0) == 0x80) --length;
        }
        for (size_t i = 0; i < length; ++i) {  /* keep line breaks for the reader; other control characters go */
            const unsigned char c = (unsigned char)text->valuestring[i];
            s_t3_text[s_t3_text_used + i] = c < 0x20 && c != '\n' ? ' ' : (char)c;
        }
        s_t3_text_used += length;
        s_t3_text[s_t3_text_used] = '\0';
        if (++s_t3_text_next == s_t3_text_pieces) {
            s_t3_text_done = true;
            ++s_t3_text_version;
        }
    }
    model_unlock();
    cJSON_Delete(json);
    return ok;
}

int deck_model_t3_text(const char *id, char *out, size_t size, uint32_t *version)
{
    int length = -1;
    model_lock();
    if (version) *version = s_t3_text_version;
    if (out && size && id && s_t3_text_done && s_t3_open && !strcmp(s_t3_text_id, id)) {
        length = (int)(s_t3_text_used < size - 1 ? s_t3_text_used : size - 1);
        memcpy(out, s_t3_text, (size_t)length);
        out[length] = '\0';
    }
    model_unlock();
    return length;
}

EXT_RAM_BSS_ATTR static deck_discord_t s_discord;
EXT_RAM_BSS_ATTR static deck_discord_t s_discord_scratch;  /* parsed off the console task's stack, under the lock */
static uint32_t s_discord_version = 1;

void deck_model_discord(deck_discord_t *out)
{
    if (!out) return;
    model_lock();
    *out = s_discord;
    model_unlock();
}

uint32_t deck_model_discord_version(void) { return s_discord_version; }

bool deck_model_discord_from_json(const char *json_text)
{
    const cJSON *list = NULL;
    cJSON *json = list_from_json(json_text, "users", DECK_DISCORD_MAX, &list);
    if (!json) return false;
    const cJSON *page = cJSON_GetObjectItemCaseSensitive(json, "page");
    const cJSON *pages = cJSON_GetObjectItemCaseSensitive(json, "pages");
    const cJSON *channels = cJSON_GetObjectItemCaseSensitive(json, "channels");
    if ((page && !cJSON_IsNumber(page)) || (pages && !cJSON_IsNumber(pages))
        || (channels && !cJSON_IsArray(channels))) {
        cJSON_Delete(json);
        return false;
    }
    int page_v = page ? page->valueint : 1;
    int pages_v = pages ? pages->valueint : 1;
    if (pages_v < 1) pages_v = 1;
    if (page_v < 1) page_v = 1;
    if (page_v > pages_v) page_v = pages_v;

    for (const cJSON *item = list->child; item; item = item->next) {
        if (!cJSON_IsObject(item)) { cJSON_Delete(json); return false; }
        const char *id = text_of(item, "id");
        const cJSON *level = cJSON_GetObjectItemCaseSensitive(item, "level");
        size_t id_len = strlen(id);
        if (!id_len || id_len > 20 || strspn(id, "0123456789") != id_len
            || !cJSON_IsNumber(level) || level->valuedouble < 0.0 || level->valuedouble > 200.0
            || (double)level->valueint != level->valuedouble) {
            cJSON_Delete(json);
            return false;
        }
    }

    model_lock();
    memset(&s_discord_scratch, 0, sizeof(s_discord_scratch));
    copy_text(s_discord_scratch.title, sizeof(s_discord_scratch.title), text_of(json, "title"));
    s_discord_scratch.ready = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ready"));
    s_discord_scratch.mute = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "mute"));
    s_discord_scratch.deaf = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "deaf"));
    s_discord_scratch.self_speaking = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "selfSpeaking"));
    s_discord_scratch.page = page_v;
    s_discord_scratch.pages = pages_v;
    if (channels) {
        for (int i = 0; i < 3; ++i) {
            const cJSON *name = cJSON_GetArrayItem(channels, i);
            if (cJSON_IsString(name)) copy_text(s_discord_scratch.channels[i], sizeof(s_discord_scratch.channels[i]), name->valuestring);
        }
    }
    for (const cJSON *item = list->child; item; item = item->next) {
        int i = s_discord_scratch.count++;
        copy_text(s_discord_scratch.users[i].id, sizeof(s_discord_scratch.users[i].id), text_of(item, "id"));
        copy_text(s_discord_scratch.users[i].name, sizeof(s_discord_scratch.users[i].name), text_of(item, "name"));
        s_discord_scratch.users[i].level = cJSON_GetObjectItemCaseSensitive(item, "level")->valueint;
        s_discord_scratch.users[i].speaking = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "speaking"));
    }
    if (memcmp(&s_discord_scratch, &s_discord, sizeof(s_discord)) != 0) {
        s_discord = s_discord_scratch;
        ++s_discord_version;
    }
    model_unlock();
    cJSON_Delete(json);
    return true;
}

EXT_RAM_BSS_ATTR static deck_spotify_now_t s_spotify_now, s_spotify_now_scratch;
EXT_RAM_BSS_ATTR static deck_spotify_list_t s_spotify_list, s_spotify_list_scratch;
static uint32_t s_spotify_now_version = 1, s_spotify_list_version = 1;

/* A whole number in the range, `missing` when absent; false for anything else. */
static bool whole_of(const cJSON *json, const char *key, int low, int high, int missing, int *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, key);
    *out = missing;
    if (!item) return true;
    if (!cJSON_IsNumber(item) || item->valuedouble != (double)item->valueint || item->valueint < low || item->valueint > high) return false;
    *out = item->valueint;
    return true;
}

bool deck_model_spotify_now_from_json(const char *json_text)
{
    cJSON *json = json_text ? cJSON_Parse(json_text) : NULL;
    int ok, playing, shuffle, liked, volume, position, length;
    const bool valid = cJSON_IsObject(json) && whole_of(json, "ok", 0, 1, 0, &ok) && whole_of(json, "on", 0, 1, 0, &playing) &&
                       whole_of(json, "sh", 0, 1, 0, &shuffle) && whole_of(json, "lk", -1, 1, -1, &liked) &&
                       whole_of(json, "vol", -1, 100, -1, &volume) && whole_of(json, "pos", 0, 864000, 0, &position) &&
                       whole_of(json, "len", 0, 864000, 0, &length);
    if (valid) {
        model_lock();
        deck_spotify_now_t *next = &s_spotify_now_scratch;
        memset(next, 0, sizeof(*next));
        copy_text(next->title, sizeof(next->title), text_of(json, "t"));
        copy_text(next->artist, sizeof(next->artist), text_of(json, "a"));
        copy_text(next->device, sizeof(next->device), text_of(json, "d"));
        copy_text(next->note, sizeof(next->note), text_of(json, "e"));
        next->ok = ok; next->playing = playing; next->shuffle = shuffle;
        next->liked = liked; next->volume = volume; next->position = position; next->length = length;
        s_spotify_now = *next;
        ++s_spotify_now_version;  /* also when nothing differs: the position was read again */
        model_unlock();
    }
    cJSON_Delete(json);
    return valid;
}

bool deck_model_spotify_list_from_json(const char *json_text)
{
    const cJSON *list = NULL;
    cJSON *json = list_from_json(json_text, "rows", DECK_SPOTIFY_ROWS, &list);
    if (!json) return false;
    int tab, page, pages, rev, open, busy;
    bool valid = whole_of(json, "tab", 0, DECK_SPOTIFY_TABS - 1, 0, &tab) && whole_of(json, "pages", 1, 100000, 1, &pages) &&
                 whole_of(json, "page", 1, pages, 1, &page) && whole_of(json, "rev", 0, 9999, 0, &rev) &&
                 whole_of(json, "open", 0, 1, 0, &open) && whole_of(json, "busy", 0, 1, 0, &busy);
    for (const cJSON *item = list->child; valid && item; item = item->next) valid = cJSON_IsObject(item);
    if (valid) {
        model_lock();
        deck_spotify_list_t *next = &s_spotify_list_scratch;
        memset(next, 0, sizeof(*next));
        next->tab = tab; next->page = page; next->pages = pages; next->rev = rev; next->open = open; next->busy = busy;
        copy_text(next->head, sizeof(next->head), text_of(json, "head"));
        copy_text(next->note, sizeof(next->note), text_of(json, "note"));
        copy_text(next->query, sizeof(next->query), text_of(json, "q"));
        for (const cJSON *item = list->child; item; item = item->next) {
            const int i = next->count++;
            copy_text(next->rows[i].title, sizeof(next->rows[i].title), text_of(item, "t"));
            copy_text(next->rows[i].sub, sizeof(next->rows[i].sub), text_of(item, "s"));
            copy_text(next->rows[i].right, sizeof(next->rows[i].right), text_of(item, "r"));
            next->rows[i].play = cJSON_GetObjectItemCaseSensitive(item, "p") != NULL;
            next->rows[i].on = cJSON_GetObjectItemCaseSensitive(item, "on") != NULL;
        }
        if (memcmp(next, &s_spotify_list, sizeof(*next)) != 0) {
            s_spotify_list = *next;
            ++s_spotify_list_version;
        }
        model_unlock();
    }
    cJSON_Delete(json);
    return valid;
}

void deck_model_spotify_now(deck_spotify_now_t *out)
{
    if (!out) return;
    model_lock();
    *out = s_spotify_now;
    model_unlock();
}

void deck_model_spotify_list(deck_spotify_list_t *out)
{
    if (!out) return;
    model_lock();
    *out = s_spotify_list;
    model_unlock();
}

uint32_t deck_model_spotify_now_version(void) { return s_spotify_now_version; }
uint32_t deck_model_spotify_list_version(void) { return s_spotify_list_version; }

bool deck_model_faders_from_json(const char *json_text)
{
    const cJSON *list = NULL;
    cJSON *json = list_from_json(json_text, "faders", DECK_FADERS_MAX, &list);
    if (!json) return false;
    deck_fader_t parsed[DECK_FADERS_MAX];
    memset(parsed, 0, sizeof(parsed));
    int count = 0;
    bool valid = true;
    for (const cJSON *item = list->child; item; item = item->next) {
        const char *id = text_of(item, "id");
        uint32_t color = 0x58E09B;
        const cJSON *shade = cJSON_GetObjectItemCaseSensitive(item, "color");
        if (!id_is_safe(id) || (shade && (!cJSON_IsString(shade) || !parse_color_hex(shade->valuestring, &color)))) {
            valid = false;
            break;
        }
        copy_text(parsed[count].id, sizeof(parsed[count].id), id);
        copy_text(parsed[count].name, sizeof(parsed[count].name), text_of(item, "name"));
        parsed[count].level = percent_of(item, "level");
        parsed[count].muted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "muted"));
        parsed[count].mic = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "mic"));
        parsed[count].color = color;
        ++count;
    }
    cJSON_Delete(json);
    if (!valid) return false;
    model_lock();
    if (count != s_fader_count || memcmp(parsed, s_faders, sizeof(parsed)) != 0) {
        memcpy(s_faders, parsed, sizeof(parsed));
        s_fader_count = count;
        ++s_faders_version;
    }
    model_unlock();
    return true;
}

bool deck_model_stats_from_json(const char *json_text)
{
    const cJSON *list = NULL;
    cJSON *json = list_from_json(json_text, "stats", DECK_STATS_MAX, &list);
    if (!json) return false;
    deck_stat_t parsed[DECK_STATS_MAX];
    memset(parsed, 0, sizeof(parsed));
    int count = 0;
    bool valid = true;
    for (const cJSON *item = list->child; item; item = item->next) {
        uint32_t color = 0x58E09B;
        const cJSON *shade = cJSON_GetObjectItemCaseSensitive(item, "color");
        if (shade && (!cJSON_IsString(shade) || !parse_color_hex(shade->valuestring, &color))) { valid = false; break; }
        copy_text(parsed[count].name, sizeof(parsed[count].name), text_of(item, "name"));
        copy_text(parsed[count].value, sizeof(parsed[count].value), text_of(item, "value"));
        copy_text(parsed[count].unit, sizeof(parsed[count].unit), text_of(item, "unit"));
        parsed[count].percent = percent_of(item, "p");
        parsed[count].warn = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "warn"));
        parsed[count].color = color;
        ++count;
    }
    cJSON_Delete(json);
    if (!valid) return false;
    model_lock();
    if (count != s_stat_count || memcmp(parsed, s_stats, sizeof(parsed)) != 0) {
        memcpy(s_stats, parsed, sizeof(parsed));
        s_stat_count = count;
        ++s_stats_version;
    }
    model_unlock();
    return true;
}

int deck_model_faders(deck_fader_t *out, int max_out)
{
    if (!out) return 0;
    model_lock();
    int count = s_fader_count < max_out ? s_fader_count : max_out;
    if (count > 0) memcpy(out, s_faders, sizeof(deck_fader_t) * (size_t)count);
    model_unlock();
    return count;
}

int deck_model_stats(deck_stat_t *out, int max_out)
{
    if (!out) return 0;
    model_lock();
    int count = s_stat_count < max_out ? s_stat_count : max_out;
    if (count > 0) memcpy(out, s_stats, sizeof(deck_stat_t) * (size_t)count);
    model_unlock();
    return count;
}

uint32_t deck_model_faders_version(void) { return s_faders_version; }
uint32_t deck_model_stats_version(void) { return s_stats_version; }

static deck_place_t s_place;
static char s_endpoints[2][128];
void deck_model_set_place(const deck_place_t *place)
{
    model_lock(); s_place = *place; model_unlock();
}
void deck_model_place(deck_place_t *out)
{
    model_lock(); *out = s_place; model_unlock();
}
void deck_model_set_endpoint(bool mic, const char *name)
{
    model_lock(); copy_text(s_endpoints[mic], sizeof(s_endpoints[mic]), name); model_unlock();
}
void deck_model_endpoint(bool mic, char *out, size_t size)
{
    model_lock(); copy_text(out, size, s_endpoints[mic]); model_unlock();
}
static int s_view_request = -1;

void deck_model_request_view(int view)
{
    model_lock(); s_view_request = view; model_unlock();
}

int deck_model_take_view_request(void)
{
    model_lock(); int request = s_view_request; s_view_request = -1; model_unlock();
    return request;
}

void deck_model_queue_line(const char *line)
{
    if (!line || strlen(line) >= DECK_LINE_MAX) return;
    model_lock();
    if (s_line_count == DECK_LINE_QUEUE) { /* drop the oldest: the newest touch matters most */
        s_line_head = (s_line_head + 1) % DECK_LINE_QUEUE;
        --s_line_count;
    }
    strcpy(s_lines[(s_line_head + s_line_count) % DECK_LINE_QUEUE], line);
    ++s_line_count;
    model_unlock();
}

static bool todo_next_resend(char *out, size_t size);
bool deck_model_take_line(char *out, size_t size)
{
    bool found = false;
    model_lock();
    if (s_line_count && out && size >= DECK_LINE_MAX) {
        strcpy(out, s_lines[s_line_head]);
        s_line_head = (s_line_head + 1) % DECK_LINE_QUEUE;
        --s_line_count;
        found = true;
    } else if (out && size >= DECK_LINE_MAX) {
        /* To-do ticks the PC has not seen go out one at a time behind the touches, so a long list of them made
           while the PC was off never pushes a touch out of the queue. */
        found = todo_next_resend(out, size);
    }
    model_unlock();
    return found;
}

/* ---- Messages from the host --------------------------------------------------------------------- */
/* Bursts can arrive between display ticks. Keep the most recent history window. */
typedef struct { char text[DECK_NOTICE_MAX + 1]; int level, seconds; } notice_t;
EXT_RAM_BSS_ATTR static notice_t s_notices[DECK_NOTICE_HISTORY];
static int s_notice_next, s_notice_count;

bool deck_model_notice_from_line(const char *args)
{
    static const char *const levels[] = {"info", "ok", "warn", "error"};
    const char *space = args ? strchr(args, ' ') : NULL;
    if (!space) return false;
    int level = -1;
    for (int i = 0; i < 4; ++i)
        if ((size_t)(space - args) == strlen(levels[i]) && !strncmp(args, levels[i], (size_t)(space - args))) level = i;
    int seconds = 0;
    const char *at = space + 1;
    for (; *at >= '0' && *at <= '9' && seconds <= DECK_NOTICE_SECONDS_MAX; ++at) seconds = seconds * 10 + (*at - '0');
    if (level < 0 || at == space + 1 || *at != ' ' || seconds < 1 || seconds > DECK_NOTICE_SECONDS_MAX || !at[1])
        return false;
    model_lock();
    notice_t *notice = &s_notices[s_notice_next];
    copy_text(notice->text, sizeof(notice->text), at + 1);
    notice->level = level;
    notice->seconds = seconds;
    s_notice_next = (s_notice_next + 1) % DECK_NOTICE_HISTORY;
    if (s_notice_count < DECK_NOTICE_HISTORY) ++s_notice_count;
    model_unlock();
    return true;
}

bool deck_model_take_notice(char *text, size_t size, int *level, int *seconds)
{
    model_lock();
    const bool fresh = s_notice_count && text && size;
    if (fresh) {
        const notice_t *notice = &s_notices[(s_notice_next + DECK_NOTICE_HISTORY - s_notice_count) % DECK_NOTICE_HISTORY];
        copy_text(text, size, notice->text);
        if (level) *level = notice->level;
        if (seconds) *seconds = notice->seconds;
        --s_notice_count;
    }
    model_unlock();
    return fresh;
}

/* ---- The rail ----------------------------------------------------------------------------------- */
static deck_rail_item_t s_rail[DECK_RAIL_MAX];
static int s_rail_count;
static uint32_t s_rail_version = 1;

bool deck_model_rail_from_json(const char *json_text)
{
    const cJSON *list = NULL;
    cJSON *json = list_from_json(json_text, "rail", DECK_RAIL_MAX, &list);
    if (!json) return false;
    deck_rail_item_t parsed[DECK_RAIL_MAX];
    memset(parsed, 0, sizeof(parsed));
    static const char *const kinds[] = {"keys", "t3", "mixer", "status", "page", "act", "todo", "agents", "discord", "spotify"};
    int count = 0;
    bool valid = true;
    for (const cJSON *item = list->child; item; item = item->next) {
        const char *kind = text_of(item, "k");
        int found = -1;
        for (int i = 0; i < 10; ++i) if (!strcmp(kind, kinds[i])) found = i;
        if (found == 7) found = 1;  /* "agents": an older host's name for the screen the T3 screen replaced */
        if (found < 0) { valid = false; break; }
        parsed[count].kind = (uint8_t)found;
        if (found == 5) {  /* a shortcut that runs steps on the PC: only its icon is drawn */
            copy_text(parsed[count].icon, sizeof(parsed[count].icon), text_of(item, "i"));
        } else if (found == 4) {
            if (!text_of(item, "p")[0] || !text_of(item, "g")[0]) { valid = false; break; }
            copy_text(parsed[count].icon, sizeof(parsed[count].icon), text_of(item, "i"));
            copy_text(parsed[count].profile, sizeof(parsed[count].profile), text_of(item, "p"));
            copy_text(parsed[count].page, sizeof(parsed[count].page), text_of(item, "g"));
        }
        ++count;
    }
    cJSON_Delete(json);
    if (!valid) return false;
    model_lock();
    if (count != s_rail_count || memcmp(parsed, s_rail, sizeof(parsed)) != 0) {
        memcpy(s_rail, parsed, sizeof(parsed));
        s_rail_count = count;
        ++s_rail_version;
    }
    model_unlock();
    return true;
}

int deck_model_rail(deck_rail_item_t *out, int max_out)
{
    if (!out) return 0;
    model_lock();
    int count = s_rail_count < max_out ? s_rail_count : max_out;
    if (count > 0) memcpy(out, s_rail, sizeof(deck_rail_item_t) * (size_t)count);
    model_unlock();
    return count;
}

uint32_t deck_model_rail_version(void) { return s_rail_version; }

/* ---- The to-do screen (host/todo_service.py) ------------------------------------------------------ */
typedef struct {
    uint32_t seq;
    char kind;    /* 'd' done, 'u' not done, 'c' clear the done ones */
    char id[9];
} todo_op_t;
EXT_RAM_BSS_ATTR static deck_todo_t s_todo[DECK_TODO_MAX];
EXT_RAM_BSS_ATTR static deck_todo_t s_todo_stage[DECK_TODO_MAX];  /* the pieces of the next list as they arrive */
EXT_RAM_BSS_ATTR static deck_todo_t s_todo_scratch[DECK_TODO_MAX];  /* used only under the lock */
static int s_todo_count, s_todo_stage_count, s_todo_stage_next = -1, s_todo_stage_pieces;
static todo_op_t s_todo_ops[DECK_TODO_OPS_MAX];
static int s_todo_op_count;
static uint32_t s_todo_seq;       /* the last op's number; kept in the file, so numbers only grow */
static uint32_t s_todo_sent;      /* ops up to this number went to the PC since it last said what it has */
static uint32_t s_todo_version = 1;
static char s_todo_problem[96], s_todo_synced[8];
static bool s_todo_auth;

static int32_t todo_due_of(const cJSON *item)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(item, "d");
    if (!cJSON_IsNumber(value)) return 0;
    const double due = value->valuedouble;
    const int day = (int)due % 100, month = (int)due / 100 % 100;
    return due >= 19700101 && due <= 99991231 && month >= 1 && month <= 12 && day >= 1 && day <= 31 ? (int32_t)due : 0;
}

static bool todo_flag(const cJSON *item, const char *key)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(item, key);
    return cJSON_IsTrue(value) || (cJSON_IsNumber(value) && value->valueint == 1);
}

/* Items of a list or of the saved file into `out`; -1 when one is not an item. */
static int todo_items_of(const cJSON *list, deck_todo_t *out, int room)
{
    if (!cJSON_IsArray(list) || cJSON_GetArraySize(list) > room) return -1;
    int count = 0;
    for (const cJSON *item = list->child; item; item = item->next) {
        const char *id = text_of(item, "id");
        if (!t3_id_is_safe(id)) return -1;
        deck_todo_t *todo = &out[count++];
        memset(todo, 0, sizeof(*todo));
        copy_text(todo->id, sizeof(todo->id), id);
        copy_text(todo->title, sizeof(todo->title), text_of(item, "t"));
        todo->due = todo_due_of(item);
        todo->important = todo_flag(item, "s");
        todo->done = todo_flag(item, "x");
    }
    return count;
}

/* Ops up to `ack` reached Google: they go. The rest are sent again, from the first. */
static void todo_acknowledge(uint32_t ack)
{
    int kept = 0;
    for (int i = 0; i < s_todo_op_count; ++i)
        if (s_todo_ops[i].seq > ack) s_todo_ops[kept++] = s_todo_ops[i];
    s_todo_op_count = kept;
    s_todo_sent = ack;
}

bool deck_model_todo_from_json(const char *json_text)
{
    cJSON *json = json_text ? cJSON_Parse(json_text) : NULL;
    if (!json) return false;
    const cJSON *index = cJSON_GetObjectItemCaseSensitive(json, "i"), *pieces = cJSON_GetObjectItemCaseSensitive(json, "n");
    const cJSON *ack = cJSON_GetObjectItemCaseSensitive(json, "ack");
    bool valid = cJSON_IsNumber(index) && cJSON_IsNumber(pieces) && pieces->valueint >= 1 && pieces->valueint <= 16
                 && index->valueint >= 0 && index->valueint < pieces->valueint && (!ack || cJSON_IsNumber(ack));
    model_lock();
    if (valid && todo_flag(json, "keep") && pieces->valueint == 1) {
        /* The PC has no list from Google (no sign-in, or Google unreachable): the panel keeps its own, and hears why. */
        copy_text(s_todo_problem, sizeof(s_todo_problem), text_of(json, "e"));
        s_todo_auth = todo_flag(json, "auth");
        todo_acknowledge(ack && ack->valuedouble > 0 ? (uint32_t)ack->valuedouble : 0);
        ++s_todo_version;
        model_unlock();
        cJSON_Delete(json);
        return true;
    }
    if (valid && index->valueint == 0) {
        s_todo_stage_count = 0;
        s_todo_stage_pieces = pieces->valueint;
        s_todo_stage_next = 0;
    }
    /* A piece out of order (one was lost): the whole list waits for the PC's next one. */
    valid = valid && index->valueint == s_todo_stage_next && pieces->valueint == s_todo_stage_pieces;
    const int got = valid ? todo_items_of(cJSON_GetObjectItemCaseSensitive(json, "items"), &s_todo_stage[s_todo_stage_count],
                                          DECK_TODO_MAX - s_todo_stage_count) : -1;
    if (got < 0) {
        s_todo_stage_next = -1;
        model_unlock();
        cJSON_Delete(json);
        return false;
    }
    s_todo_stage_count += got;
    ++s_todo_stage_next;
    if (s_todo_stage_next == s_todo_stage_pieces) {
        memcpy(s_todo, s_todo_stage, sizeof(deck_todo_t) * (size_t)s_todo_stage_count);
        s_todo_count = s_todo_stage_count;
        s_todo_stage_next = -1;
        copy_text(s_todo_problem, sizeof(s_todo_problem), text_of(json, "e"));
        copy_text(s_todo_synced, sizeof(s_todo_synced), text_of(json, "at"));
        s_todo_auth = todo_flag(json, "auth");
        todo_acknowledge(ack && ack->valuedouble > 0 ? (uint32_t)ack->valuedouble : 0);
        ++s_todo_version;
    }
    model_unlock();
    cJSON_Delete(json);
    return true;
}

static bool todo_next_resend(char *out, size_t size)
{
    for (int i = 0; i < s_todo_op_count; ++i) {
        const todo_op_t *op = &s_todo_ops[i];
        if (op->seq <= s_todo_sent) continue;
        s_todo_sent = op->seq;
        if (op->kind == 'c') snprintf(out, size, "{\"type\":\"todo\",\"do\":\"clear\",\"n\":%lu}", (unsigned long)op->seq);
        else snprintf(out, size, "{\"type\":\"todo\",\"do\":\"%s\",\"id\":\"%s\",\"n\":%lu}", op->kind == 'd' ? "done" : "undo",
                      op->id, (unsigned long)op->seq);
        return true;
    }
    return false;
}

/* The PC's list with the waiting ops applied in order. Called with the lock held. */
static int todo_shown(deck_todo_t *out, int max_out)
{
    int count = s_todo_count < max_out ? s_todo_count : max_out;
    memcpy(out, s_todo, sizeof(deck_todo_t) * (size_t)count);
    for (int k = 0; k < s_todo_op_count; ++k) {
        const todo_op_t *op = &s_todo_ops[k];
        if (op->kind == 'c') {
            int kept = 0;
            for (int i = 0; i < count; ++i) if (!out[i].done) out[kept++] = out[i];
            count = kept;
            continue;
        }
        for (int i = 0; i < count; ++i)
            if (!strcmp(out[i].id, op->id)) { out[i].done = op->kind == 'd'; out[i].waiting = true; }
    }
    return count;
}

int deck_model_todo(deck_todo_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;
    model_lock();
    const int count = todo_shown(out, max_out);
    model_unlock();
    return count;
}

void deck_model_todo_status(char *problem, size_t problem_size, bool *needs_sign_in, char *synced, size_t synced_size)
{
    model_lock();
    if (problem && problem_size) copy_text(problem, problem_size, s_todo_problem);
    if (synced && synced_size) copy_text(synced, synced_size, s_todo_synced);
    if (needs_sign_in) *needs_sign_in = s_todo_auth;
    model_unlock();
}

int deck_model_todo_waiting(void)
{
    model_lock();
    const int count = s_todo_op_count;
    model_unlock();
    return count;
}

uint32_t deck_model_todo_version(void) { return s_todo_version; }

/* Called with the lock held. An op for the same item since the last clear is replaced: only where it ends up matters. */
static bool todo_add_op(char kind, const char *id)
{
    if (kind != 'c') {
        for (int i = s_todo_op_count - 1; i >= 0 && s_todo_ops[i].kind != 'c'; --i) {
            if (strcmp(s_todo_ops[i].id, id)) continue;
            memmove(&s_todo_ops[i], &s_todo_ops[i + 1], sizeof(todo_op_t) * (size_t)(s_todo_op_count - i - 1));
            --s_todo_op_count;
            break;
        }
    }
    if (s_todo_op_count == DECK_TODO_OPS_MAX) return false;
    todo_op_t *op = &s_todo_ops[s_todo_op_count++];
    memset(op, 0, sizeof(*op));
    op->seq = ++s_todo_seq;
    op->kind = kind;
    if (id) copy_text(op->id, sizeof(op->id), id);
    ++s_todo_version;
    return true;
}

bool deck_model_todo_toggle(const char *id)
{
    if (!id || !t3_id_is_safe(id)) return false;
    model_lock();
    deck_todo_t *shown = s_todo_scratch;
    const int count = todo_shown(shown, DECK_TODO_MAX);
    bool ok = false;
    for (int i = 0; i < count; ++i)
        if (!strcmp(shown[i].id, id)) { ok = todo_add_op(shown[i].done ? 'u' : 'd', id); break; }  /* false: the log is full */
    model_unlock();
    return ok;
}

bool deck_model_todo_clear_done(void)
{
    model_lock();
    deck_todo_t *shown = s_todo_scratch;
    const int count = todo_shown(shown, DECK_TODO_MAX);
    bool any = false;
    for (int i = 0; i < count; ++i) any = any || shown[i].done;
    const bool ok = any && todo_add_op('c', NULL);
    model_unlock();
    return ok;
}

char *deck_model_todo_save_json(uint32_t *version)
{
    cJSON *json = cJSON_CreateObject();
    if (!json) return NULL;
    model_lock();
    if (version) *version = s_todo_version;
    cJSON *items = cJSON_AddArrayToObject(json, "items");
    for (int i = 0; i < s_todo_count; ++i) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", s_todo[i].id);
        cJSON_AddStringToObject(item, "t", s_todo[i].title);
        if (s_todo[i].due) cJSON_AddNumberToObject(item, "d", s_todo[i].due);
        if (s_todo[i].important) cJSON_AddNumberToObject(item, "s", 1);
        if (s_todo[i].done) cJSON_AddNumberToObject(item, "x", 1);
        cJSON_AddItemToArray(items, item);
    }
    cJSON *ops = cJSON_AddArrayToObject(json, "ops");
    for (int i = 0; i < s_todo_op_count; ++i) {
        cJSON *op = cJSON_CreateObject();
        cJSON_AddNumberToObject(op, "n", s_todo_ops[i].seq);
        const char kind[2] = {s_todo_ops[i].kind, 0};
        cJSON_AddStringToObject(op, "do", kind);
        if (s_todo_ops[i].kind != 'c') cJSON_AddStringToObject(op, "id", s_todo_ops[i].id);
        cJSON_AddItemToArray(ops, op);
    }
    cJSON_AddNumberToObject(json, "seq", s_todo_seq);
    cJSON_AddStringToObject(json, "at", s_todo_synced);
    model_unlock();
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    return text;
}

bool deck_model_todo_restore(const char *json_text)
{
    cJSON *json = json_text ? cJSON_Parse(json_text) : NULL;
    if (!json) return false;
    deck_todo_t *items = s_todo_stage;  /* once, at boot, before any list arrives */
    const int count = todo_items_of(cJSON_GetObjectItemCaseSensitive(json, "items"), items, DECK_TODO_MAX);
    const cJSON *ops = cJSON_GetObjectItemCaseSensitive(json, "ops"), *seq = cJSON_GetObjectItemCaseSensitive(json, "seq");
    todo_op_t parsed[DECK_TODO_OPS_MAX];
    int op_count = 0;
    bool valid = count >= 0 && cJSON_IsArray(ops) && cJSON_GetArraySize(ops) <= DECK_TODO_OPS_MAX && cJSON_IsNumber(seq)
                 && seq->valuedouble >= 0;
    for (const cJSON *item = valid ? ops->child : NULL; item && valid; item = item->next) {
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(item, "n");
        const char *kind = text_of(item, "do"), *id = text_of(item, "id");
        valid = cJSON_IsNumber(n) && n->valuedouble >= 1 && n->valuedouble <= seq->valuedouble && strlen(kind) == 1
                && (kind[0] == 'c' || ((kind[0] == 'd' || kind[0] == 'u') && t3_id_is_safe(id)));
        if (!valid) break;
        memset(&parsed[op_count], 0, sizeof(parsed[op_count]));
        parsed[op_count].seq = (uint32_t)n->valuedouble;
        parsed[op_count].kind = kind[0];
        if (kind[0] != 'c') copy_text(parsed[op_count].id, sizeof(parsed[op_count].id), id);
        ++op_count;
    }
    if (valid) {
        model_lock();
        memcpy(s_todo, items, sizeof(deck_todo_t) * (size_t)count);
        s_todo_count = count;
        memcpy(s_todo_ops, parsed, sizeof(todo_op_t) * (size_t)op_count);
        s_todo_op_count = op_count;
        s_todo_seq = (uint32_t)seq->valuedouble;
        s_todo_sent = 0;
        copy_text(s_todo_synced, sizeof(s_todo_synced), text_of(json, "at"));
        ++s_todo_version;
        model_unlock();
    }
    cJSON_Delete(json);
    return valid;
}
