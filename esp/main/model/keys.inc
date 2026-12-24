/* Part of deck_model.c: the keys on show, the pages either side, the grid, and presses. */

#define COLOR_GREEN 0x35D07F  /* also a key without a color */
#define COLOR_GRAY 0xA3B2BC
#define COLOR_RED 0xFF7070

static deck_button_t s_buttons[DECK_MAX_BUTTONS];
static int s_button_count;
static uint32_t s_buttons_version = 1;
static uint32_t s_live_version = 1;
static deck_context_t s_context = {"LOCAL", "MAIN", false, 0, 0, 0, 0};
static uint32_t s_context_version = 1;

typedef struct {
    deck_button_t buttons[DECK_MAX_BUTTONS];
    int count;                                 /* -1: none */
    char page[DECK_CONTEXT_TEXT_MAX + 1];
    uint32_t version;
} neighbour_t;
/* [0] the page before, [1] the page after. Zero-initialised in PSRAM, so deck_model_init sets count to "none". */
EXT_RAM_BSS_ATTR static neighbour_t s_neighbours[2];

static size_t buttons_size(int count)
{
    return sizeof(deck_button_t) * (size_t)count;
}

void deck_model_init(void)
{
    /* On show until the host or the saved layout replaces them. */
    static const deck_button_t defaults[] = {
        {1, "Build", "bolt", COLOR_GREEN},
        {2, "Run", "play", COLOR_GREEN},
        {3, "Test", "ok", COLOR_GREEN},
        {4, "Deploy", "upload", COLOR_GREEN},
        {5, "Git", "edit", COLOR_GREEN},
        {6, "Sync", "loop", COLOR_GREEN},
        {7, "Pause", "pause", COLOR_GRAY},
        {8, "Stop", "stop", COLOR_RED},
        {9, "Log", "list", COLOR_GREEN},
        {10, "Alert", "bell", COLOR_RED},
        {11, "Clean", "trash", COLOR_GRAY},
        {12, "Home", "home", COLOR_GREEN},
    };
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    model_lock();
    s_neighbours[0].count = s_neighbours[1].count = -1;
    s_button_count = (int)(sizeof(defaults) / sizeof(defaults[0]));
    memcpy(s_buttons, defaults, sizeof(defaults));
    ++s_buttons_version;
    model_unlock();
    ESP_LOGI(TAG, "model ready (%d buttons)", s_button_count);
}

int deck_model_button_count(void) { return LOCKED_GET(s_button_count); }

bool deck_model_get_button(int index, deck_button_t *out)
{
    if (!out || index < 0) return false;
    model_lock();
    const bool ok = index < s_button_count;
    if (ok) *out = s_buttons[index];
    model_unlock();
    return ok;
}

int deck_model_buttons(deck_button_t *out, int max_out, uint32_t *buttons_version, uint32_t *live_version)
{
    if (!out || max_out <= 0) return 0;
    model_lock();
    const int count = s_button_count < max_out ? s_button_count : max_out;
    memcpy(out, s_buttons, buttons_size(count));
    if (buttons_version) *buttons_version = s_buttons_version;
    if (live_version) *live_version = s_live_version;
    model_unlock();
    return count;
}

/* Clears what a key can change without being built again. */
static void clear_live_values(deck_button_t *button)
{
    memset(button->label, 0, sizeof(button->label));
    memset(button->sub, 0, sizeof(button->sub));
    memset(button->gauge_text, 0, sizeof(button->gauge_text));
    button->gauge_percent = button->progress = 0;
    button->color = 0;
}

static bool same_structure(const deck_button_t *a, const deck_button_t *b)
{
    deck_button_t x = *a, y = *b;
    clear_live_values(&x);
    clear_live_values(&y);
    return memcmp(&x, &y, sizeof(x)) == 0;
}

bool deck_model_replace_buttons(const deck_button_t *buttons, int count)
{
    if (!buttons || count < 0 || count > DECK_MAX_BUTTONS) return false;
    model_lock();
    /* The host re-pushes the whole layout on every refresh (dynamic titles,
     * page switches). Identical content must not re-render the grid, and
     * changing gauge values must not tear down the tile under a finger. */
    bool same = count == s_button_count;
    for (int i = 0; same && i < count; ++i) same = same_structure(&s_buttons[i], &buttons[i]);
    if (same) {
        keep_if_changed(s_buttons, buttons, buttons_size(count), &s_live_version);
    } else {
        s_button_count = count;
        memcpy(s_buttons, buttons, buttons_size(count));
        ++s_buttons_version;
    }
    model_unlock();
    return true;
}

uint32_t deck_model_buttons_version(void) { return LOCKED_GET(s_buttons_version); }
uint32_t deck_model_live_version(void) { return LOCKED_GET(s_live_version); }

/* ---- The page's name and place ------------------------------------------------------------------ */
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
    COPY_TEXT(next.profile, profile ? profile : "LOCAL");
    COPY_TEXT(next.page, page ? page : "MAIN");
    next.can_go_back = can_go_back;
    next.page_no = place_or_zero(page_no, pages);
    next.pages = next.page_no ? (uint8_t)pages : 0;
    next.profile_no = place_or_zero(profile_no, profiles);
    next.profiles = next.profile_no ? (uint8_t)profiles : 0;
    LOCKED(keep_if_changed(&s_context, &next, sizeof(next), &s_context_version));
}

deck_context_t deck_model_context(void) { return LOCKED_GET(s_context); }
uint32_t deck_model_context_version(void) { return LOCKED_GET(s_context_version); }

/* ---- Pages either side (the page cache) --------------------------------------------------------- */
static neighbour_t *neighbour_at(int step)
{
    return step == -1 ? &s_neighbours[0] : step == 1 ? &s_neighbours[1] : NULL;
}

static void forget_neighbour(neighbour_t *neighbour)
{
    neighbour->count = -1;
    ++neighbour->version;
}

bool deck_model_set_neighbour(int step, const deck_button_t *buttons, int count, const char *page)
{
    neighbour_t *n = neighbour_at(step);
    if (!n || (count > 0 && !buttons) || count > DECK_MAX_BUTTONS) return false;
    if (!page) page = "";
    model_lock();
    const bool same = n->count == count && strcmp(n->page, page) == 0 &&
                      (count <= 0 || memcmp(n->buttons, buttons, buttons_size(count)) == 0);
    if (!same) {
        n->count = count;
        if (count > 0) memcpy(n->buttons, buttons, buttons_size(count));
        COPY_TEXT(n->page, page);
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
    if (count > 0 && out) memcpy(out, n->buttons, buttons_size(count < max_out ? count : max_out));
    copy_text(page, page_size, n->page);
    model_unlock();
    return count;
}

uint32_t deck_model_neighbour_version(int step)
{
    const neighbour_t *n = neighbour_at(step);
    return n ? LOCKED_GET(n->version) : 0;
}

void deck_model_clear_neighbours(void)
{
    model_lock();
    for (int i = 0; i < 2; ++i)
        if (s_neighbours[i].count != -1) forget_neighbour(&s_neighbours[i]);
    model_unlock();
}

/* A swipe shows the page ahead at once and tells the host afterwards, so a push of the page it left can still be on its
 * way. For two seconds such a push is taken as stale. */
#define STALE_PUSH_US 2000000
static char s_left_page[DECK_CONTEXT_TEXT_MAX + 1];
static int64_t s_left_at_us;

/* Called with the lock held. */
static void remember_page_left(const char *page)
{
    COPY_TEXT(s_left_page, page);
    s_left_at_us = esp_timer_get_time();
}

void deck_model_note_page_left(const char *page)
{
    LOCKED(remember_page_left(page ? page : ""));
}

void deck_model_page_acknowledged(const char *page)
{
    LOCKED(if (page && strcmp(page, s_context.page) == 0) s_left_page[0] = '\0');
}

bool deck_model_page_left(const char *page)
{
    model_lock();
    const bool left = page && s_left_page[0] && strcmp(page, s_left_page) == 0 &&
                      esp_timer_get_time() - s_left_at_us < STALE_PUSH_US;
    model_unlock();
    return left;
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
        back->count = s_button_count;
        memcpy(back->buttons, s_buttons, buttons_size(s_button_count));
        COPY_TEXT(back->page, s_context.page);
        ++back->version;
        remember_page_left(s_context.page);
        s_button_count = n->count;
        memcpy(s_buttons, n->buttons, buttons_size(n->count));
        ++s_buttons_version;
        COPY_TEXT(s_context.page, n->page);
        s_context.page_no = (uint8_t)(s_context.page_no + step);
        ++s_context_version;
        forget_neighbour(n);  /* the page beyond the new one is not known yet */
        taken->buttons_version = s_buttons_version;
        taken->live_version = s_live_version;
        taken->behind_version = back->version;
    }
    model_unlock();
    return ok;
}

/* ---- Key grid (docs/GRID.md) -------------------------------------------------------------------- */
#define GRID_DEFAULT {DECK_GRID_DEFAULT_COLS, DECK_GRID_DEFAULT_ROWS}
static deck_grid_t s_grid = GRID_DEFAULT;
static deck_grid_t s_grids[DECK_GRIDS_MAX] = {GRID_DEFAULT};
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

/* Whether `width` slots from `at` are inside the row and free. */
static bool slots_free(const bool *used_row, int cols, int at, int width)
{
    if (at < 0 || at + width > cols) return false;
    for (int w = 0; w < width; ++w)
        if (used_row[at + w]) return false;
    return true;
}

int deck_grid_convert(deck_button_t *buttons, int count, deck_grid_t from, deck_grid_t to)
{
    if (!buttons || count <= 0 || count > DECK_MAX_BUTTONS || !deck_grid_valid(from) || !deck_grid_valid(to)) return 0;
    bool used[DECK_GRID_MAX_ROWS][DECK_GRID_MAX_COLS] = {{false}};
    int slot[DECK_MAX_BUTTONS] = {0};  /* the new id, 0 while hidden */
    uint8_t span[DECK_MAX_BUTTONS] = {0};
    int moving[DECK_MAX_BUTTONS] = {0}, moving_count = 0;
    /* First the keys that keep their place, by id: the stored order does not change the result. */
    for (int index = 0; index < from.cols * from.rows; ++index) {
        const int row = index / from.cols, col = index % from.cols;
        if (row >= to.rows || col >= to.cols) continue;
        for (int i = 0; i < count; ++i) {
            if (buttons[i].id != index + 1 || used[row][col]) continue;
            const int width = buttons[i].span > 1 ? buttons[i].span : 1;
            if (!slots_free(used[row], to.cols, col, width)) {
                moving[moving_count++] = i;
                continue;
            }
            memset(&used[row][col], true, (size_t)width);
            slot[i] = row * to.cols + col + 1;
            span[i] = (uint8_t)width;
        }
    }
    for (int n = 0; n < moving_count; ++n) {
        const int i = moving[n], index = buttons[i].id - 1, row = index / from.cols, col = index % from.cols;
        const int least = buttons[i].live ? 2 : 1;
        int width = buttons[i].span > 1 ? buttons[i].span : 1;
        int at = to.cols - width;  /* slide left just far enough */
        if (at >= col || !slots_free(used[row], to.cols, at, width)) {  /* else shrink in place */
            at = col;
            while (width >= least && !slots_free(used[row], to.cols, at, width)) --width;
            if (width < least) continue;
        }
        memset(&used[row][at], true, (size_t)width);
        slot[i] = row * to.cols + at + 1;
        span[i] = (uint8_t)width;
    }
    /* Static, not on the stack (32 keys are about 5 KB): the callers never overlap. The boot restore runs before the
     * USB console task starts, and AD_GRID runs on that task. */
    EXT_RAM_BSS_ATTR static deck_button_t kept[DECK_MAX_BUTTONS];
    int kept_count = 0;
    for (int id = 1; id <= to.cols * to.rows; ++id)
        for (int i = 0; i < count; ++i)
            if (slot[i] == id) {
                kept[kept_count] = buttons[i];
                kept[kept_count].id = id;
                kept[kept_count].span = span[i];
                ++kept_count;
            }
    memcpy(buttons, kept, buttons_size(kept_count));
    return kept_count;
}

deck_grid_t deck_model_grid(void) { return LOCKED_GET(s_grid); }

void deck_model_offer_grids(const deck_grid_t *grids, int count)
{
    if (!grids || count < 1) return;
    model_lock();
    s_grid_count = 0;
    for (int i = 0; i < count && s_grid_count < DECK_GRIDS_MAX; ++i)
        if (deck_grid_valid(grids[i])) s_grids[s_grid_count++] = grids[i];
    if (!s_grid_count) s_grids[s_grid_count++] = (deck_grid_t)GRID_DEFAULT;
    model_unlock();
}

int deck_model_grids(deck_grid_t *out, int max_out)
{
    return copy_list(out, max_out, s_grids, &s_grid_count, sizeof(s_grids[0]));
}

bool deck_model_grid_offered(deck_grid_t grid)
{
    bool offered = false;
    model_lock();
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
        ++s_buttons_version;  /* the UI rebuilds the deck for the new grid */
        /* The pages kept ahead were placed for the old grid: the host sends them again. */
        forget_neighbour(&s_neighbours[0]);
        forget_neighbour(&s_neighbours[1]);
    }
    model_unlock();
    return true;
}

/* ---- Presses ------------------------------------------------------------------------------------ */
static deck_event_t s_events[DECK_EVENT_RING];
static int s_event_next; /* next write slot */
static int s_event_last_id;

/* `layout` is the buttons version the key was built from, 0 to take the press whatever is on show. */
uint32_t deck_model_record_touch(int button_id, bool hold, uint32_t layout)
{
    model_lock();
    if (layout && layout != s_buttons_version) {
        model_unlock();
        ESP_LOGI(TAG, "press for button id %d dropped: the layout changed under the finger", button_id);
        return 0;
    }
    int index = 0;
    while (index < s_button_count && s_buttons[index].id != button_id) ++index;
    if (index == s_button_count) {
        model_unlock();
        ESP_LOGW(TAG, "press for unknown button id %d", button_id);
        return 0;
    }
    deck_event_t *slot = &s_events[s_event_next];
    s_event_next = (s_event_next + 1) % DECK_EVENT_RING;
    slot->id = ++s_event_last_id;
    slot->button_id = button_id;
    slot->hold = hold;
    COPY_TEXT(slot->label, s_buttons[index].label);
    slot->timestamp_ms = esp_timer_get_time() / 1000;
    const deck_event_t event = *slot;  /* for the log: another task may reuse the slot once unlocked */
    model_unlock();
    ESP_LOGI(TAG, "deck event #%u: %s (%d)", (unsigned)event.id, event.label, button_id);
    return (uint32_t)event.id;
}

uint32_t deck_model_record_press(int button_id) { return deck_model_record_touch(button_id, false, 0); }
uint32_t deck_model_record_hold(int button_id) { return deck_model_record_touch(button_id, true, 0); }

int deck_model_events_since(int since_id, deck_event_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;
    int written = 0;
    model_lock();
    for (int i = 0; i < DECK_EVENT_RING && written < max_out; ++i) {  /* oldest first */
        const deck_event_t *slot = &s_events[(s_event_next + i) % DECK_EVENT_RING];
        if (slot->id > 0 && slot->id > since_id) out[written++] = *slot;
    }
    model_unlock();
    return written;
}

int deck_model_last_event_id(void) { return LOCKED_GET(s_event_last_id); }

#define DECK_FEEDBACK_QUEUE 8
static struct {
    int button_id;
    deck_feedback_t kind;
    uint32_t seq;
} s_feedback[DECK_FEEDBACK_QUEUE];
static queue_t s_feedback_queue;
static uint32_t s_feedback_seq;

void deck_model_request_feedback(int button_id, deck_feedback_t kind)
{
    model_lock();
    const int slot = queue_push(&s_feedback_queue, DECK_FEEDBACK_QUEUE);
    s_feedback[slot].button_id = button_id;
    s_feedback[slot].kind = kind;
    s_feedback[slot].seq = ++s_feedback_seq;
    model_unlock();
}

uint32_t deck_model_take_feedback(int *button_id, deck_feedback_t *kind)
{
    uint32_t seq = 0;
    model_lock();
    if (s_feedback_queue.count) {
        const int slot = queue_pop(&s_feedback_queue, DECK_FEEDBACK_QUEUE);
        seq = s_feedback[slot].seq;
        if (button_id) *button_id = s_feedback[slot].button_id;
        if (kind) *kind = s_feedback[slot].kind;
    }
    model_unlock();
    return seq;
}
