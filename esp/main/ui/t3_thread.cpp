/* An opened T3 Code thread: its latest message on the left, its question, suggested reply or Stop on the right. The
 * message is drawn once, at full length, into a picture in PSRAM; scrolling then only moves the picture, so a frame
 * copies pixels instead of laying out and drawing text. */
#include "lvgl_private.h"
#include "screens.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ui {
constexpr int SideW = 413, CardW = ContentW - SideW - 30, Inset = 20, ScrollW = CardW - Inset - 8;
constexpr int ScrollH = BodyH - 2 * Inset, TextW = ScrollW - 23; /* room on the right for the scroll bar */
constexpr int TextMaxH = 4800; /* about 170 lines; the host already cuts a message at 6000 characters */
constexpr int LineSpace = 6;

static struct {
    char id[9] = ""; /* "" while none is open */
    deck_t3_lane_t lane{};
    bool has_info = false;
    uint32_t info_seen = 0, text_seen = 0;
    int question = 0;
    uint8_t picks[DECK_T3_QUESTIONS_MAX]{};
    bool sent = false;
    char sent_text[80] = ""; /* what the panel just sent, until the thread moves on */
    lv_obj_t *root, *title, *chip, *scroll, *image, *side, *note;
    lv_draw_buf_t *picture = nullptr;
    uint32_t hash = 0;                      /* the message on show, and its words' hash */
    char *text = nullptr, *plain = nullptr; /* as the host sent it, and without its Markdown */
} thread;
EXT_RAM_BSS_ATTR static deck_t3_detail_t info;

const char *t3_open_id() { return thread.id; }
static void send_thread(const char *what, const char *rest = "") {
    send("{\"type\":\"t3\",\"do\":\"%s\",\"id\":\"%s\"%s}", what, thread.id, rest);
}

/* ---- The message's picture ---- */
/* It is made a few milliseconds at a time, in scans with nothing to draw (idle_work): made in one go, the longest held
 * the screen still for a third of a second. The old picture stays on the glass until it is done. */
constexpr int LinesMax = 400, BandLines = 3, BandRows = 48;
struct MessageJob {
    bool on = false, ready = false; /* ready: drawn, to be shown at the start of the next free scan */
    uint8_t *runs = nullptr, *run = nullptr;
    int left = 0;
    uint16_t color = 0; /* the host's picture, run-length coded; else text */
    int lines = 0, at = 0, height = 0, y = 0;
    bool measured = false, cut = false; /* text: `at` is the byte read up to, then the line drawn */
    uint32_t hash = 0;
    lv_draw_buf_t *picture = nullptr, *band = nullptr;
    bool turned = false;
    lv_obj_t *sheet = nullptr, *page = nullptr, *words = nullptr;
};
static MessageJob job;
EXT_RAM_BSS_ATTR static uint16_t line_at[LinesMax + 1];
static void job_end() {
    if (job.runs) heap_caps_free(job.runs);
    drop_picture(job.picture);
    if (job.band) lv_draw_buf_destroy(job.band);
    if (job.sheet) lv_obj_delete(job.sheet);
    job = MessageJob{};
}
bool t3_job_running() { return job.on; }
bool t3_job_ready() { return job.ready; }
static void drop_message() {
    job_end();
    lv_image_set_src(thread.image, nullptr);
    drop_picture(thread.picture);
    thread.hash = 0;
}
static void show_note(const char *text) {
    set_text(thread.note, text);
    lv_obj_set_hidden(thread.note, false);
    lv_obj_set_hidden(thread.image, true);
}
static void no_memory() {
    drop_message();
    show_note("Not enough memory to show the message");
}
/* Plain text from the agent's Markdown: no emphasis marks, heading hashes or code fences; line breaks stay. */
static size_t plain_text(const char *in, char *out, size_t size) {
    size_t n = 0;
    bool line_start = true;
    while (*in && n + 1 < size) {
        /* A fence line goes whole */
        if (line_start && !strncmp(in, "```", 3)) {
            while (*in && *in != '\n') ++in;
            if (*in) ++in;
            continue;
        }
        if (line_start && *in == '#') {
            while (*in == '#') ++in;
            while (*in == ' ') ++in;
            line_start = false;
            continue;
        }
        if (!strncmp(in, "**", 2) || !strncmp(in, "__", 2)) {
            in += 2;
            continue;
        }
        if (*in == '`') {
            ++in;
            continue;
        }
        line_start = *in == '\n';
        out[n++] = *in++;
    }
    while (n && (out[n - 1] == '\n' || out[n - 1] == ' ')) --n;
    out[n] = '\0';
    return n;
}
/* A picture as wide as the message, kept turned (bsp_display_picture_begin) so scrolling it is a memcpy per column. */
static bool job_picture(int height, int band) {
    job.height = height;
    auto make = [&] { return lv_draw_buf_create(TextW, height, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO); };
    job.picture = make();
    if (!job.picture) {
        drop_view_pictures();
        job.picture = make();
    }
    if (!job.picture) { /* the two longest together are 12 MB: then the old one goes first */
        lv_image_set_src(thread.image, nullptr);
        drop_picture(thread.picture);
        thread.hash = 0;
        job.picture = make();
    }
    if (job.picture) job.band = lv_draw_buf_create(TextW, band, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    if (!job.band) return false;
    job.turned = bsp_display_picture_begin(job.picture);
    return true;
}
/* Rows y.. of the picture from the band. */
static void job_put(int rows) {
    if (job.turned) {
        const uint32_t h = job.band->header.h;
        job.band->header.h = rows;
        bsp_display_picture_put(job.picture, job.band, job.y);
        job.band->header.h = h;
    } else
        for (int r = 0; r < rows; ++r)
            memcpy(job.picture->data + (job.y + r) * job.picture->header.stride,
                   job.band->data + r * job.band->header.stride, TextW * 2);
    job.y += rows;
}
static void job_show() {
    const int keep = lv_obj_get_scroll_y(thread.scroll), most = LV_MAX(0, job.height - ScrollH);
    auto *old = thread.picture;
    thread.picture = job.picture;
    job.picture = nullptr;
    thread.hash = job.hash;
    lv_image_set_src(thread.image, thread.picture);
    drop_picture(old);
    job_end();
    lv_obj_set_hidden(thread.image, false);
    lv_obj_set_hidden(thread.note, true);
    lv_obj_update_layout(thread.scroll);
    if (keep > most) lv_obj_scroll_to_y(thread.scroll, most, LV_ANIM_OFF);
}
static void draw_text(const char *text);
/* The host's picture, run-length coded: a count, then a colour. */
static void job_unpack() {
    if (!job.picture && !job_picture(job.height, BandRows)) {
        /* The words still fit where the picture did not. */
        const uint32_t hash = job.hash;
        drop_message();
        if (thread.text && hash) {
            draw_text(thread.text);
            job.hash = hash;
        } else
            no_memory();
        return;
    }
    const int rows = LV_MIN(BandRows, job.height - job.y);
    for (int r = 0; r < rows; ++r) {
        auto *row = reinterpret_cast<uint16_t *>(job.band->data + r * job.band->header.stride);
        for (int x = 0; x < TextW;) {
            if (!job.left) {
                job.left = job.run[0];
                job.color = (job.run[1] << 8) | job.run[2];
                job.run += 3;
            }
            const int n = LV_MIN(job.left, TextW - x);
            std::fill_n(row + x, n, job.color);
            x += n;
            job.left -= n;
        }
    }
    job_put(rows);
    if (job.y >= job.height) job.ready = true;
}
static const lv_font_t *const TextFont = &fq_font_dejavu_24;
static int line_pitch() { return lv_font_get_line_height(TextFont) + LineSpace; }
/* Where the lines break, as LVGL's label breaks them; then the picture and the widgets that draw into it. */
static void job_measure() {
    const int pitch = line_pitch(), most = LV_MIN(LinesMax, (TextMaxH + LineSpace) / pitch);
    lv_text_attributes_t look{};
    look.line_space = LineSpace;
    look.max_width = TextW;
    for (int n = 0; n < 4 && !job.measured; ++n) {
        line_at[job.lines] = static_cast<uint16_t>(job.at);
        if (!thread.plain[job.at])
            job.measured = true;
        else if (job.lines == most)
            job.cut = job.measured = true;
        else {
            job.at += lv_text_get_next_line(thread.plain + job.at, LV_TEXT_LEN_MAX, TextFont, nullptr, &look);
            ++job.lines;
        }
    }
    if (!job.measured) return;
    if (job.cut) { /* the last line ends in dots */
        const size_t start = line_at[job.lines - 1];
        size_t end = line_at[job.lines];
        for (int n = 0; n < 4 && end > start; ++n) {
            do --end;
            while (end > start && (thread.plain[end] & 0xC0) == 0x80);
        }
        snprintf(thread.plain + end, DECK_T3_TEXT_MAX - end, "...");
        line_at[job.lines] = static_cast<uint16_t>(end + 3);
    }
    if (!job_picture(job.lines * pitch - LineSpace, BandLines * pitch)) {
        no_memory();
        return;
    }
    /* Drawn on a screen that never shows. The picture is of a plain box around the label: a label's own picture has
     * a margin for glyphs that reach past it, left black. */
    job.sheet = lv_obj_create(nullptr);
    flat(job.sheet, Card);
    job.page = lv_obj_create(job.sheet);
    flat(job.page, Card);
    lv_obj_set_pos(job.page, 0, 0);
    lv_obj_set_size(job.page, TextW, BandLines * pitch);
    job.words = lv_label_create(job.page);
    lv_obj_set_width(job.words, TextW);
    lv_label_set_long_mode(job.words, LV_LABEL_LONG_WRAP);
    lv_obj_add_style(job.words, &flat_style, 0);
    lv_obj_set_style_bg_color(job.words, lv_color_hex(Card), 0);
    lv_obj_set_style_text_font(job.words, TextFont, 0);
    lv_obj_set_style_text_color(job.words, lv_color_hex(Soft), 0);
    lv_obj_set_style_text_line_space(job.words, LineSpace, 0);
    job.at = 0;
}
/* The next lines of the text, into the band and from there into the picture. */
static void job_draw_lines() {
    const int pitch = line_pitch(), last = LV_MIN(job.lines, job.at + BandLines),
              rows = LV_MIN(BandLines * pitch, job.height - job.y);
    char *stop = thread.plain + line_at[last];
    const char kept = *stop;
    *stop = '\0';
    lv_label_set_text_static(job.words, thread.plain + line_at[job.at]);
    lv_obj_update_layout(job.page);
    const bool drawn = lv_snapshot_take_to_draw_buf(job.page, LV_COLOR_FORMAT_RGB565, job.band) == LV_RESULT_OK;
    lv_label_set_text_static(job.words, "");
    *stop = kept;
    if (!drawn) {
        no_memory();
        return;
    }
    job_put(rows);
    job.at = last;
    if (job.at >= job.lines) job.ready = true;
}
/* One step: a few milliseconds of work. */
void t3_job_step() {
    if (!job.on) return;
    if (job.ready)
        job_show();
    else if (job.runs)
        job_unpack();
    else if (!job.measured)
        job_measure();
    else
        job_draw_lines();
}
/* Without the panel's scans (the native UI tests) there are no idle ones to work in: all of it now. */
static void job_start() {
    job.on = true;
    while (job.on && !idle_running()) t3_job_step();
}
static void draw_text(const char *text) {
    job_end();
    if (!thread.plain) thread.plain = static_cast<char *>(malloc(DECK_T3_TEXT_MAX));
    if (!thread.plain) {
        show_note("Not enough memory to show the message");
        return;
    }
    if (!plain_text(text, thread.plain, DECK_T3_TEXT_MAX)) {
        drop_message();
        show_note("No message yet");
        return;
    }
    job_start();
}
static void receive_picture() {
    int height = 0;
    auto *runs = deck_model_t3_take_picture(thread.id, TextW, &height);
    if (!runs) return;
    const uint32_t hash = job.on ? job.hash : thread.hash; /* the words it shows: the same again change nothing */
    job_end();
    job.runs = job.run = runs;
    job.height = height;
    job.hash = hash;
    job_start();
}
void redraw_t3_message() {
    drop_message();
    if (thread.id[0]) thread.text_seen = 0;
}

/* ---- The column on the right ---- */
enum SideAction { PickOption = 1, NextQuestion, SendReply, StopThread };
enum SideKind { Expected, Neutral, Refusing, Picked }; /* Picked: one of several */
static void side_pressed(lv_event_t *event);
static lv_obj_t *side_button(const char *text, int y, SideKind kind, SideAction action, int index = 0) {
    static const struct {
        uint32_t bg, edge, pressed, ink;
    } Looks[] = {{Accent, Accent, 0x3FB87C, 0x06130C},
                 {Card, Line, RailOn, Text},
                 {Card, 0x7A3A42, RailOn, 0xFF8A8A},
                 {PressedBg, Accent, RailOn, Text}};
    constexpr int ButtonH = 78, WordsW = SideW - 40; /* two lines of type fit */
    const auto &look = Looks[kind];
    const lv_font_t *font = &fq_font_dejavu_bold_24;
    auto *item = button(thread.side, 0, y, SideW, ButtonH, 20, look.bg, side_pressed, action << 8 | index);
    border(item, 2, look.edge);
    pressed_bg(item, look.pressed);
    /* One line, or two when it needs them; a longer one ends in dots on the second line. */
    auto *words = caption(item, text, WordsW, font, look.ink);
    lv_obj_set_style_text_line_space(words, -3, 0);
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, -3, WordsW, LV_TEXT_FLAG_NONE);
    lv_obj_set_height(words, LV_MIN(static_cast<int>(size.y), 2 * lv_font_get_line_height(font) + -3));
    return item;
}
static void build_side() {
    constexpr int ButtonH = 78, Pitch = ButtonH + 15;
    marks_off(thread.side);
    lv_obj_clean(thread.side);
    const uint8_t state = thread.has_info ? info.state : thread.lane.state;
    int y = 20; /* level with the message's first line, clear of the header */
    auto heading = [&](const char *text, uint32_t color) {
        label(thread.side, text, 0, y, SideW, &fq_font_dejavu_bold_24, color);
        y += lv_font_get_line_height(&fq_font_dejavu_bold_24) + 13;
    };
    auto words = [&](const char *text, uint32_t color, int lines) {
        y += wrap_label(label(thread.side, text, 0, y, SideW, &fq_font_dejavu_24, color), lines) + 23;
    };
    if (thread.sent) {
        heading("Sent", Accent);
        words(thread.sent_text, Soft, 3);
        words("This changes when the thread moves on.", Dim, 2);
    } else if (!thread.has_info) {
        words("Loading\xE2\x80\xA6", Muted, 1);
    } else if (state == DECK_T3_WAITING && info.question_count) {
        const auto &question = info.questions[thread.question];
        const uint8_t picks = thread.picks[thread.question];
        const bool last = thread.question + 1 >= info.question_count;
        char title[96];
        if (info.question_count > 1)
            snprintf(title, sizeof(title), "Question %d of %d%s%s", thread.question + 1, info.question_count,
                     question.header[0] ? "  \xC2\xB7  " : "", question.header);
        else
            snprintf(title, sizeof(title), "%s", question.header[0] ? question.header : "Question");
        heading(title, Amber);
        words(question.text, Text, 5);
        for (int i = 0; i < question.option_count; ++i) {
            side_button(question.options[i], y, question.multi && (picks >> i & 1) ? Picked : Neutral, PickOption, i);
            y += Pitch;
        }
        if (question.multi) {
            y += 8;
            auto *next = side_button(last ? "Send answer" : "Next", y, Expected, NextQuestion);
            if (!picks) {
                lv_obj_add_state(next, LV_STATE_DISABLED);
                lv_obj_set_style_opa(next, LV_OPA_40, LV_STATE_DISABLED);
            }
            y += Pitch;
        }
    } else if (info.reply_count) {
        /* T3's own suggested next message (its "Suggest next prompt"): read it, tap Send. Nothing else is offered. */
        heading("Suggested next message", Muted);
        words(info.replies[0], Text, 5);
        side_button("Send", y, Expected, SendReply);
        y += Pitch;
    }
    /* Stop sits at the bottom, when the column leaves room for it. */
    const bool running = state == DECK_T3_WORKING || state == DECK_T3_WAITING;
    if (!thread.sent && thread.has_info && running && y <= BodyH - ButtonH)
        side_button("Stop the thread", BodyH - ButtonH, Refusing, StopThread);
    lv_obj_update_layout(thread.side);
    marks_on(thread.side);
    draw_in_strips(thread.side);
}
static void mark_sent(const char *what) {
    snprintf(thread.sent_text, sizeof(thread.sent_text), "%s", what);
    thread.sent = true;
}
/* Every question has its pick: [2,[0,3]] names the options by number; the host looks the question up again. */
static bool send_answer() {
    char rest[52];
    size_t n = snprintf(rest, sizeof(rest), ",\"k\":\"%s\",\"a\":[", info.request_key);
    auto add = [&](const char *text) { n += snprintf(rest + n, sizeof(rest) - n, "%s", text); };
    for (int q = 0; q < info.question_count; ++q) {
        const bool multi = info.questions[q].multi;
        if (q) add(",");
        if (multi) add("[");
        const char *between = "";
        for (int i = 0; i < DECK_T3_OPTIONS_MAX; ++i) {
            if (!(thread.picks[q] >> i & 1)) continue;
            char option[8];
            snprintf(option, sizeof(option), "%s%d", between, i);
            add(option);
            between = ",";
            if (!multi) break;
        }
        if (multi) add("]");
        if (n >= sizeof(rest))
            return false; /* cannot happen at 3 questions of 4 options (51 bytes with the key); never send half */
    }
    add("]");
    send_thread("answer", rest);
    return true;
}
static void act(SideAction action, int index) {
    if (action == StopThread) {
        send_thread("stop");
        mark_sent("Stop");
        return;
    }
    if (action == SendReply) {
        if (index >= info.reply_count) return;
        char rest[32];
        snprintf(rest, sizeof(rest), ",\"k\":\"%s\",\"r\":%d", info.request_key, index);
        send_thread("reply", rest);
        mark_sent(info.replies[index]);
        return;
    }
    if (thread.question >= info.question_count) return;
    const auto &question = info.questions[thread.question];
    auto &picks = thread.picks[thread.question];
    if (action == PickOption) {
        if (index >= question.option_count) return;
        if (question.multi) {
            picks ^= static_cast<uint8_t>(1 << index);
            return;
        }
        picks = static_cast<uint8_t>(1 << index);
    } else if (!picks)
        return;
    if (thread.question + 1 < info.question_count) {
        ++thread.question;
        return;
    }
    if (send_answer())
        mark_sent(info.question_count == 1 && !question.multi ? question.options[index] : "Your answers");
}
static void side_pressed(lv_event_t *event) {
    /* Locked: nothing is answered from the panel. No host: nobody would receive it. */
    if (!can_send() || !thread.id[0] || !thread.has_info || thread.sent) return;
    act(static_cast<SideAction>(slot_of(event) >> 8), slot_of(event) & 0xFF);
    build_side();
}

/* ---- Opening, following and closing ---- */
static void refresh_header() {
    const char *name = thread.has_info && info.name[0] ? info.name : thread.lane.name;
    const char *project = thread.has_info && info.project[0] ? info.project : thread.lane.project;
    const uint8_t state = thread.has_info ? info.state : thread.lane.state;
    set_text(thread.title, name);
    char chip[96];
    snprintf(chip, sizeof(chip), "%s%s%s", project, project[0] ? "  \xC2\xB7  " : "", t3_word(state));
    set_text(thread.chip, chip);
    set_text_color(thread.chip, t3_color(state));
    /* The title takes what the project and state leave, up to half the width for them. */
    const int chip_w = LV_MIN(static_cast<int>(text_size(chip, &fq_font_dejavu_24).x) + 5, ContentW / 2);
    lv_obj_set_x(thread.chip, Pad + ContentW - chip_w);
    lv_obj_set_width(thread.chip, chip_w);
    lv_obj_set_width(thread.title, ContentW - BackW - 15 - chip_w - 30);
}
static uint32_t text_version() {
    uint32_t version = 0;
    deck_model_t3_text(nullptr, nullptr, 0, &version);
    return version;
}
static void forget_answers() {
    thread.question = 0;
    memset(thread.picks, 0, sizeof(thread.picks));
    thread.sent = false;
}
void request_t3_thread() {
    if (!thread.id[0]) return;
    char rest[24];
    snprintf(rest, sizeof(rest), ",\"w\":%d", TextW);
    send_thread("open", rest);
}
static deck_place_t resume{}; /* the thread open before a restart, until it is open again */
void cancel_resume() {
    resume.thread[0] = 0;
    resume.scroll = 0;
}
void open_t3(const deck_t3_lane_t &lane) {
    if (strcmp(resume.thread, lane.id)) cancel_resume();
    snprintf(thread.id, sizeof(thread.id), "%s", lane.id);
    thread.lane = lane;
    deck_model_t3_detail_clear(); /* another thread's question must not show under this one's name */
    thread.info_seen = deck_model_t3_detail_version();
    thread.text_seen = text_version();
    thread.has_info = false;
    forget_answers();
    drop_message();
    show_note("Loading the latest message\xE2\x80\xA6");
    lv_obj_scroll_to_y(thread.scroll, 0, LV_ANIM_OFF);
    refresh_header();
    build_side();
    show_t3_list(false);
    lv_obj_set_hidden(thread.root, false);
    request_t3_thread();
}
void close_t3() {
    cancel_resume();
    if (!thread.id[0]) return;
    send_thread("close");
    thread.id[0] = '\0';
    deck_model_t3_detail_clear();
    if (t3_list_old()) sync_t3_list(); /* lanes that changed while the thread was open */
    const bool ready = t3_list_picture_ready();
    pictures_hold();
    if (!ready) marks_off(views[ViewT3]);
    drop_message();
    lv_obj_set_hidden(thread.root, true);
    show_t3_list(true);
    lv_obj_update_layout(views[ViewT3]);
    if (!ready) marks_on(views[ViewT3]);
    update_tile_cuts();
    if (ready)
        pictures_open();
    else
        draw_in_strips(views[ViewT3]);
}
static void sync_detail() {
    if (thread.info_seen == deck_model_t3_detail_version()) return;
    thread.info_seen = deck_model_t3_detail_version();
    EXT_RAM_BSS_ATTR static deck_t3_detail_t next; /* 2.5 KB: off the LVGL task's stack */
    if (!deck_model_t3_detail(&next) || strcmp(next.id, thread.id)) return;
    const bool same = thread.has_info && next.state == info.state && next.question_count == info.question_count &&
                      !strcmp(next.request_key, info.request_key) &&
                      !memcmp(next.questions, info.questions, sizeof(next.questions));
    const bool shown_same =
        same && next.reply_count == info.reply_count && !memcmp(next.replies, info.replies, sizeof(next.replies));
    info = next;
    thread.has_info = true;
    if (!same) forget_answers(); /* the thread moved on */
    refresh_header();
    /* The host sends the detail again on every change of the thread: an unchanged column stays, so a finger on
     * one of its buttons keeps it and nothing is redrawn. */
    if (!shown_same) build_side();
}
static void sync_text() {
    uint32_t version = text_version();
    if (version == thread.text_seen) return;
    if (!thread.text) thread.text = static_cast<char *>(malloc(DECK_T3_TEXT_MAX));
    if (!thread.text) return;
    /* Pieces still missing, or a late message for a thread closed since: look again next tick. */
    if (deck_model_t3_text(thread.id, thread.text, DECK_T3_TEXT_MAX, &version) < 0) return;
    thread.text_seen = version;
    Hash hash;
    hash.text(thread.text);
    /* The same words again: the picture stays, and so does the scroll. */
    if (job.on ? hash.value == job.hash : hash.value == thread.hash && thread.picture) return;
    draw_text(thread.text);
    if (job.on)
        job.hash = hash.value;
    else if (thread.picture)
        thread.hash = hash.value;
}
/* A new question, state or message for the opened thread. */
void sync_t3_thread() {
    if (!thread.id[0]) return;
    sync_detail();
    sync_text();
    receive_picture();
}
void t3_thread_signature(Hash &hash) {
    hash.text(thread.id);
    hash.add(text_version());
    hash.add(deck_model_t3_detail_version());
    hash.add(thread.hash);
    hash.add(job.on);
    hash.add(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(thread.picture)));
    hash.add(lv_obj_get_scroll_y(thread.scroll));
}

void restore_t3(const deck_place_t &place) { resume = place; }
void reopen_t3(const deck_t3_lane_t &lane) {
    if (resume.thread[0] && !strcmp(resume.thread, lane.id) && !thread.id[0]) open_t3(lane);
}
void remember_t3(deck_place_t &place) {
    snprintf(place.thread, sizeof(place.thread), "%s", thread.id[0] ? thread.id : resume.thread);
    if (thread.picture && thread.id[0]) {
        if (!strcmp(resume.thread, thread.id)) {
            lv_obj_scroll_to_y(thread.scroll, resume.scroll, LV_ANIM_OFF);
            cancel_resume();
        }
        place.scroll = LV_CLAMP(0, lv_obj_get_scroll_y(thread.scroll), 65535);
    } else if (place.thread[0])
        place.scroll = resume.scroll;
}

void build_t3_thread() {
    constexpr int ChipW = 413;
    const lv_font_t *title_font = &fq_font_dejavu_bold_34;
    auto *root = thread.root = clear_box(views[ViewT3], 0, 0, W - Rail, H);
    lv_obj_set_hidden(root, true);
    take_gestures(root, [](lv_event_t *) {
        if (take_swipe(LV_DIR_RIGHT)) close_t3();
    });
    back_button(root, [](lv_event_t *) {
        if (!deck_model_locked()) close_t3();
    });
    thread.title =
        label(root, "", Pad + BackW + 15, head_text_y(title_font), ContentW - BackW - 35 - ChipW, title_font, Text);
    thread.chip = right_aligned(label(root, "", Pad + ContentW - ChipW, 0, ChipW, &fq_font_dejavu_24, Muted));
    align_baseline(thread.chip, thread.title);
    /* The message: a card with the picture in a box that scrolls; the column of answers beside it. */
    auto *card = box(root, Pad, BodyY, CardW, BodyH, 25, Card);
    auto *scroll = thread.scroll = lv_obj_create(card);
    flat(scroll, Card);
    lv_obj_set_pos(scroll, Inset, Inset);
    lv_obj_set_size(scroll, ScrollW, ScrollH);
    lv_obj_set_scrollable(scroll, true);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(scroll, lv_color_hex(Line), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(scroll, 8, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(scroll, 4, LV_PART_SCROLLBAR);
    thread.image = lv_image_create(scroll);
    lv_obj_set_pos(thread.image, 0, 0);
    thread.note = label(scroll, "", 0, 0, TextW, &fq_font_dejavu_24, Muted);
    thread.side = clear_box(root, Pad + CardW + 30, BodyY, SideW, BodyH);
    add_offline_card(thread.side);
}
} // namespace ui
