#pragma once

/* Tessera shared model: everything the host sends and the panel shows, and what the panel sends back.
 *
 * Thread contract: every accessor takes the internal mutex and copies
 * data in/out, so the USB console task and the LVGL timer can both use
 * it without sharing pointers. UI refresh is driven by the monotonically
 * increasing version counters, never by callbacks from other tasks. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Key grid (docs/GRID.md): 6 x 3, 7 x 4 or 8 x 4, chosen by the user; room for 8 x 4 keys. */
#define DECK_MAX_BUTTONS 32
#define DECK_GRID_MAX_COLS 8
#define DECK_GRID_MAX_ROWS 4
#define DECK_GRIDS_MAX 4
#define DECK_BUTTON_LABEL_MAX 24
#define DECK_ICON_NAME_MAX 15
#define DECK_EVENT_RING 32
#define DECK_CONTEXT_TEXT_MAX 31
#define DECK_GAUGE_TEXT_MAX 7
#define DECK_AMBIENT_MAX 80

#define DECK_STYLE_BG 1
#define DECK_STYLE_TEXT 2
#define DECK_STYLE_BORDER 4

typedef struct {
    int id;
    char label[DECK_BUTTON_LABEL_MAX + 1];
    char icon[DECK_ICON_NAME_MAX + 1]; /* logical name, mapped to LV_SYMBOL in ui */
    uint32_t color;                    /* 0xRRGGBB accent */
    uint8_t title_size;                /* 0 uses legacy 16px */
    uint8_t title_position;            /* 0 bottom, 1 top, 2 middle, 3 hidden */
    bool title_bold;
    bool has_hold;                     /* the host has a long-press action: report holds, not clicks, past the hold time */
    bool has_double;                   /* the host has a double-press action: only drawn as a mark; the host tells taps apart */
    uint8_t style;                     /* DECK_STYLE_* bits: which of the colors below replace the defaults */
    uint32_t bg;                       /* key background */
    uint32_t text;                     /* label color */
    uint32_t border;                   /* key outline */
    /* Live gauge tile: a ring filled to gauge_percent with gauge_text in the middle.
     * label, color, gauge_percent and gauge_text change in place without a rebuild,
     * so dynamic labels and status colors never tear down a key under a finger. */
    bool has_gauge;
    uint8_t gauge_percent;             /* 0..100 */
    char gauge_text[DECK_GAUGE_TEXT_MAX + 1];
    char gauge_badge[DECK_ICON_NAME_MAX + 1]; /* optional Lucide icon for what the gauge measures */
    /* Wide key (protocol 4): covers `span` slots to the right; shows a title, a second line and a progress bar or ring. */
    uint8_t span;                      /* 1..3; 0 from an older host counts as 1 */
    char sub[41];                      /* second line, for example the artist */
    bool has_progress;
    uint8_t progress;                  /* 0..100 */
    bool ring;                         /* draw the progress as a ring instead of a bar */
    bool confirm;                      /* "cf":1: the press is sent only after a 600 ms hold, so a brush does nothing */
    bool live;                         /* "live": music, a timer or a widget; stays at least 2 slots wide when rearranged */
} deck_button_t;

/* A key grid: cols x rows slots, numbered from 1 left to right, then top to bottom. */
typedef struct {
    uint8_t cols;
    uint8_t rows;
} deck_grid_t;
#define DECK_GRID_DEFAULT_COLS 6  /* every panel before protocol 5, and a layout without "grid" */
#define DECK_GRID_DEFAULT_ROWS 3
bool deck_grid_valid(deck_grid_t grid);           /* inside the limits and at most DECK_MAX_BUTTONS keys */
bool deck_grid_equal(deck_grid_t a, deck_grid_t b);
bool deck_grid_parse(const char *text, deck_grid_t *out);  /* "7x4" */
/* Rearranges keys made for `from` to fit `to` (docs/GRID.md, rules 1-3), in place: a key keeps its row and column;
 * one outside `to` is dropped; a wide key past the right edge slides left, else shrinks (a live key to no less than
 * 2), else is dropped. Returns the new count, the keys in slot order. */
int deck_grid_convert(deck_button_t *buttons, int count, deck_grid_t from, deck_grid_t to);

typedef struct {
    int id;      /* monotonic event id, survives ring wrap */
    int button_id;
    bool hold;   /* long press instead of a click */
    char label[DECK_BUTTON_LABEL_MAX + 1];
    int64_t timestamp_ms;
} deck_event_t;

typedef struct {
    char profile[DECK_CONTEXT_TEXT_MAX + 1];
    char page[DECK_CONTEXT_TEXT_MAX + 1];
    bool can_go_back;
    /* Where a sideways swipe can go, numbered from 1; 0 when the host did not say (in a folder there is no page row). */
    uint8_t page_no, pages, profile_no, profiles;
} deck_context_t;

void deck_model_init(void);

/* Buttons */
int deck_model_button_count(void);
bool deck_model_get_button(int index, deck_button_t *out);
/* Every key on show and the versions it belongs to, copied at once: with the two calls above a push or a swipe between
 * two keys gives a mix of two pages. The versions may be NULL. Returns the count. */
int deck_model_buttons(deck_button_t *out, int max_out, uint32_t *buttons_version, uint32_t *live_version);
bool deck_model_replace_buttons(const deck_button_t *buttons, int count);
uint32_t deck_model_buttons_version(void);
/* The pages either side of the shown one (step -1 and +1), sent ahead by the host so a swipe can show them at once
 * (AD_CFG_BEGIN -1 / +1, docs/PROTOCOL.md). `page` is its name. A count of -1: none known. */
bool deck_model_set_neighbour(int step, const deck_button_t *buttons, int count, const char *page);
int deck_model_neighbour(int step, deck_button_t *out, int max_out, char *page, size_t page_size);
uint32_t deck_model_neighbour_version(int step);
void deck_model_clear_neighbours(void);
/* A swipe onto the page `step` away, built from neighbour `version`: it becomes the shown page (page and page number
 * too), the page left becomes the neighbour the other way. False if that neighbour changed or is not there. */
typedef struct {
    uint32_t buttons_version, live_version;  /* in: the shown page the UI built; out: the model's after the swipe */
    uint32_t behind_version;                 /* out: the version of the page kept the other way (the page left) */
    bool left_current;                       /* out: the page left was as built (not changed during the swipe) */
} deck_taken_t;
bool deck_model_take_neighbour(int step, uint32_t version, deck_taken_t *taken);
void deck_model_note_page_left(const char *page);  /* a swipe has just left this page (deck_model_page_left) */
bool deck_model_page_left(const char *page);       /* a push of it now is stale: it crossed the swipe on the link */
/* A push or AD_CONTEXT of the shown page: the host has caught up with the swipe, so what follows is not stale. */
void deck_model_page_acknowledged(const char *page);
/* Bumped when only live gauge values changed; the UI updates them in place. */
uint32_t deck_model_live_version(void);
void deck_model_set_context(const char *profile, const char *page, bool can_go_back);
/* The same, with the page's place among the profile's pages and the profile's among the profiles (0 = not given). */
void deck_model_set_context_at(const char *profile, const char *page, bool can_go_back, int page_no, int pages,
                               int profile_no, int profiles);
deck_context_t deck_model_context(void);
uint32_t deck_model_context_version(void);

/* Press events */
uint32_t deck_model_record_press(int button_id); /* returns new event id, 0 if unknown button */
uint32_t deck_model_record_hold(int button_id);  /* same, flagged as a long press */
/* A tap on a key grid built from deck_model_buttons_version() == layout. 0 when the layout changed since: the
 * key under the finger may be another page's now. */
uint32_t deck_model_record_touch(int button_id, bool hold, uint32_t layout);
int deck_model_events_since(int since_id, deck_event_t *out, int max_out);
int deck_model_last_event_id(void);

/* Key feedback (host confirms success/failure): consumed by the UI timer. */
typedef enum {
    DECK_FEEDBACK_OK = 0,
    DECK_FEEDBACK_ALERT,
} deck_feedback_t;
void deck_model_request_feedback(int button_id, deck_feedback_t kind);
/* Pops the oldest pending confirmation: returns its sequence number and fills
 * the details, or 0 when none is queued. Confirmations that arrive between two
 * UI ticks are kept in order instead of overwriting each other. */
uint32_t deck_model_take_feedback(int *button_id, deck_feedback_t *kind);

/* Display state. The host dims the backlight; a touch on a dimmed panel asks
 * for a local wake instead of pressing a key. The USB console applies the
 * wake and tells the host, so the wake works even on empty slots. */
void deck_model_set_dimmed(bool dimmed);
bool deck_model_dimmed(void);
void deck_model_request_wake(void); /* clears dimmed and bumps the sequence */
uint32_t deck_model_wake_sequence(void);

/* Screens: the host asks for the ambient clock when the panel is idle; the UI applies the request on its own
 * timer. A touch on the ambient screen returns to the deck and is reported once to the host. */
typedef enum { DECK_SCREEN_DECK = 0, DECK_SCREEN_AMBIENT = 1 } deck_screen_t;
void deck_model_request_screen(deck_screen_t screen);
int deck_model_take_screen_request(void); /* -1 when nothing is pending */
void deck_model_set_screen(deck_screen_t screen);
deck_screen_t deck_model_screen(void);
void deck_model_note_touch_return(void);
bool deck_model_take_touch_return(void);
void deck_model_set_ambient(const char *line); /* weather or status line under the clock */
void deck_model_ambient(char *out, size_t size);
uint32_t deck_model_ambient_version(void);

/* Panel lock (AD_PANEL_LOCK 1|0): keys and the rail ignore taps until a 2 s hold on the lock badge. */
void deck_model_set_locked(bool locked);
bool deck_model_locked(void);

/* Brightness: main sets the level it applies; the about sheet asks for a new one, which main applies (and
 * saves when `save`, at the end of a drag) on its own task. */
void deck_model_set_brightness(int level);
int deck_model_brightness(void);
void deck_model_request_brightness(int level, bool save);
bool deck_model_take_brightness_request(int *level, bool *save);

/* Host link: every line from the host stamps it; the foot of the rail shows
 * NO PC when no host has spoken within the timeout. */
void deck_model_note_host(void);
bool deck_model_host_linked(int64_t timeout_ms);

/* Cockpit screens (protocol 4): beside the keys the panel shows T3 Code's threads, a sound mixer and the PC's vital
 * signs. The host sends each as one JSON line; the UI redraws when the version changes. */
#define DECK_FADERS_MAX 7  /* the speaker, five programs and the microphone */
#define DECK_STATS_MAX 12  /* three rows of four; sent to the host as statsMax in get_info */
#define DECK_ID_MAX 39
/* The T3 screen (host/t3_link.py): AD_T3 lanes, AD_T3_DETAIL for the opened thread, AD_T3_TEXT its message. */
#define DECK_T3_MAX 6              /* lanes; sent to the host as t3Max in get_info */
#define DECK_T3_QUESTIONS_MAX 3
#define DECK_T3_OPTIONS_MAX 4
#define DECK_T3_REPLIES_MAX 1      /* T3's suggested next message, when it has one */
#define DECK_T3_TEXT_MAX 24576     /* bytes of the opened thread's latest message (PSRAM, allocated on first use) */
typedef enum { DECK_T3_IDLE = 0, DECK_T3_WORKING, DECK_T3_WAITING, DECK_T3_DONE, DECK_T3_FAILED, DECK_T3_STOPPED } deck_t3_state_t;
typedef struct {
    char id[9];          /* the host's short handle for the thread */
    char name[120];      /* the thread's title */
    char project[64];
    uint8_t state;       /* deck_t3_state_t */
    char text[160];      /* what it is doing: the first line of its latest message */
    char at[6];          /* HH:MM of its last change */
} deck_t3_lane_t;
typedef struct {
    char header[48];
    char text[320];
    char options[DECK_T3_OPTIONS_MAX][72];
    uint8_t option_count;
    bool multi;          /* several options may be picked */
} deck_t3_question_t;
typedef struct {
    char id[9];
    char name[160];
    char project[64];
    uint8_t state;
    deck_t3_question_t questions[DECK_T3_QUESTIONS_MAX];
    char request_key[9];
    uint8_t question_count;
    char replies[DECK_T3_REPLIES_MAX][256];
    uint8_t reply_count;
} deck_t3_detail_t;
bool deck_model_t3_from_json(const char *json_text);         /* {"t3":[{id,n,p,s,x,at}],"e":"problem","auth":1} */
int deck_model_t3(deck_t3_lane_t *out, int max_out);
void deck_model_t3_problem(char *out, size_t size, bool *needs_sign_in);  /* "" while T3 Code answers */
uint32_t deck_model_t3_version(void);
bool deck_model_t3_detail_from_json(const char *json_text);  /* {id,n,p,s,q:[{h,t,o:[..],m}],r:[..]} */
bool deck_model_t3_detail(deck_t3_detail_t *out);             /* false: no thread is open */
void deck_model_t3_detail_clear(void);                        /* the panel closed the thread */
uint32_t deck_model_t3_detail_version(void);
/* One page of the settled threads (AD_T3 with "history":true); `out` holds DECK_T3_MAX. prev, more: other pages exist. */
int deck_model_t3_history(deck_t3_lane_t *out, bool *prev, bool *more);
/* The message as a picture: {id,i,n,w,h,d}, base64 characters from i of n. Taken once, whole; heap_caps_free it. */
bool deck_model_t3_tile_from_json(const char *line);
uint8_t *deck_model_t3_take_picture(const char *id, int width, int *height);
bool deck_model_t3_text_from_json(const char *json_text);    /* {id,i,n,t}: piece i of n of the message */
/* Copies the opened thread's message once all its pieces arrived and returns its length; -1 while pieces are missing
 * or nothing is open. A copy, because the console task writes the next message into the same buffer. */
int deck_model_t3_text(const char *id, char *out, size_t size, uint32_t *version);  /* -1 too when it is another thread's */
/* The to-do screen (host/todo_service.py): the PC syncs Google Tasks and sends the list as AD_TODO pieces. The panel
 * keeps the list, and every tick made on it, in /store/todo.json, so the screen works while the PC is off. A tick is an
 * op with a sequence number; the panel sends it to the PC ({"type":"todo","do":"done|undo|clear","id":..,"n":seq}) and
 * keeps it until a list arrives whose "ack" is at least its number, sending the rest again whenever a list arrives that
 * has not seen them. The list shown is the PC's with the ops still waiting applied on top. */
#define DECK_TODO_MAX 40
#define DECK_TODO_OPS_MAX 32
#define DECK_TODO_TITLE_MAX 128   /* bytes of UTF-8; the host sends at most 100 characters */
typedef struct {
    char id[9];          /* the host's short handle: eight hex digits */
    char title[DECK_TODO_TITLE_MAX];
    int32_t due;         /* the day it is due as yyyymmdd (Google Tasks keeps no time), 0 for none */
    bool important;      /* the title started with ! or a star in Google Tasks */
    bool done;
    bool waiting;        /* a tick on the panel the PC has not confirmed yet */
} deck_todo_t;
/* One piece: {"i":0,"n":2,"ack":7,"at":"14:32","e":"problem","auth":1,"items":[{id,t,d:20261214,s:1,x:1}]}. Pieces come
 * in order; the list changes when the last one arrives. {"i":0,"n":1,"keep":1,"ack":..,"e":..} keeps the panel's list
 * (the PC has none from Google) and changes only the rest. */
bool deck_model_todo_from_json(const char *json_text);
int deck_model_todo(deck_todo_t *out, int max_out);  /* the PC's order; done ones still there until cleared */
/* "" while Google Tasks answers; needs_sign_in when the PC has no sign-in. synced: HH:MM of the PC's last good read. */
void deck_model_todo_status(char *problem, size_t problem_size, bool *needs_sign_in, char *synced, size_t synced_size);
int deck_model_todo_waiting(void);                   /* ticks the PC has not confirmed */
uint32_t deck_model_todo_version(void);
bool deck_model_todo_toggle(const char *id);         /* a tap on the panel: done <-> not done */
bool deck_model_todo_clear_done(void);               /* the Clear done button: false when nothing is done */
/* Saving and restoring (main.cpp writes the file off the console task): a malloc'd JSON text the caller frees. */
char *deck_model_todo_save_json(uint32_t *version);
bool deck_model_todo_restore(const char *json_text);
typedef struct {
    char id[DECK_ID_MAX + 1]; /* the host's audio target: speaker, mic or app:NAME.exe */
    char name[32];
    uint8_t level;            /* 0..100 */
    bool muted;
    bool mic;
    uint32_t color;
} deck_fader_t;
typedef struct {
    char name[16];
    char value[8];
    char unit[6];
    uint8_t percent;
    uint32_t color;
    bool warn;
} deck_stat_t;
#define DECK_DISCORD_MAX 6
typedef struct {
    char title[64], channels[3][36];
    bool ready, mute, deaf, self_speaking;
    int page, pages, count;
    struct { char id[21], name[48]; int level; bool speaking; } users[DECK_DISCORD_MAX];
} deck_discord_t;
bool deck_model_discord_from_json(const char *json_text);
void deck_model_discord(deck_discord_t *out);
uint32_t deck_model_discord_version(void);
/* The Spotify screen (host/spotify_service.py): what plays, and six rows of the open list. */
#define DECK_SPOTIFY_ROWS 6
#define DECK_SPOTIFY_TABS 6   /* playlists, albums, liked, recent, search, devices */
#define DECK_SPOTIFY_QUERY 61 /* what is typed in the search, with its end */
typedef struct {
    char title[96], artist[96], device[44], note[96];
    bool ok, playing, shuffle;  /* ok: signed in */
    int liked, volume;          /* 0, 1 or -1 when unknown; 0..100, or -1 when the device has none */
    int position, length;       /* seconds */
} deck_spotify_now_t;
typedef struct {
    int tab, page, pages, rev, count;
    bool open, busy;            /* open: the songs of one playlist or album */
    char head[84], note[96], query[DECK_SPOTIFY_QUERY];
    struct { char title[84], sub[64], right[20]; bool play, on; } rows[DECK_SPOTIFY_ROWS];
} deck_spotify_list_t;
bool deck_model_spotify_now_from_json(const char *json_text);
bool deck_model_spotify_list_from_json(const char *json_text);
void deck_model_spotify_now(deck_spotify_now_t *out);
void deck_model_spotify_list(deck_spotify_list_t *out);
uint32_t deck_model_spotify_now_version(void);
uint32_t deck_model_spotify_list_version(void);

bool deck_model_faders_from_json(const char *json_text);  /* {"faders":[{id,name,level,muted,mic,color}]} */
bool deck_model_stats_from_json(const char *json_text);   /* {"stats":[{name,value,unit,p,color,warn}]} */
int deck_model_faders(deck_fader_t *out, int max_out);
int deck_model_stats(deck_stat_t *out, int max_out);
uint32_t deck_model_faders_version(void);
uint32_t deck_model_stats_version(void);
/* The rail (protocol 4): which screens have a button, and the shortcuts to a page of a profile. */
#define DECK_RAIL_MAX 7
typedef struct {
    uint8_t kind;                      /* 0 keys, 1 T3, 2 mixer, 3 status, 4 page shortcut, 5 action shortcut, 6 to-do, 8 discord, 9 spotify, 10 couch */
    char icon[DECK_ICON_NAME_MAX + 1]; /* shortcut icon, a Lucide name like lc:e0e8 */
    char profile[DECK_CONTEXT_TEXT_MAX + 1];
    char page[DECK_CONTEXT_TEXT_MAX + 1];
} deck_rail_item_t;
bool deck_model_rail_from_json(const char *json_text);  /* {"rail":[{"k":"keys"},{"k":"page","i":"lc:e0e8","p":"Chrome","g":"main"}]} */
int deck_model_rail(deck_rail_item_t *out, int max_out);
uint32_t deck_model_rail_version(void);
/* Where the user is, so the panel comes back there after a restart. */
typedef struct {
    uint16_t scroll;
    uint8_t view, todo_page;
    char thread[9];
    uint8_t quiet;
} deck_place_t;
void deck_model_set_place(const deck_place_t *place);
void deck_model_place(deck_place_t *out);
/* The names of the PC's speaker and microphone. */
void deck_model_set_endpoint(bool mic, const char *name);
void deck_model_endpoint(bool mic, char *out, size_t size);
/* The host can bring one of the screens to the front (AD_VIEW): 0 keys, 1 T3, 2 mixer, 3 status, 4 to-do, 5 discord, 6 spotify. */
void deck_model_request_view(int view);
int deck_model_take_view_request(void); /* -1 when nothing is pending */
/* A touch the host must hear about (a T3 button, a fader): one ready JSON line, sent by the USB console. */
void deck_model_queue_line(const char *line);
bool deck_model_take_line(char *out, size_t size);

/* A short message from the host (AD_NOTIFY <level> <seconds> <text>), shown as a banner over any screen. The text is
 * the host's, so it is cut to DECK_NOTICE_MAX bytes and only ever drawn, never formatted. */
#define DECK_NOTICE_HISTORY 16
#define DECK_NOTICE_MAX 400 /* bytes: the host sends at most 100 characters */
#define DECK_NOTICE_SECONDS_MAX 30
typedef enum { DECK_NOTICE_INFO = 0, DECK_NOTICE_OK, DECK_NOTICE_WARN, DECK_NOTICE_ERROR } deck_notice_level_t;
bool deck_model_notice_from_line(const char *args); /* "<info|ok|warn|error> <1-30> <text>"; false leaves it unchanged */
/* Oldest pending message in the bounded history window. */
bool deck_model_take_notice(char *text, size_t size, int *level, int *seconds);

/* The panel's grid and the grids it can switch to. Every board starts on 6 x 3 and offers only that; main sets the
 * board's own list at boot. Switching rearranges the keys on show by deck_grid_convert and redraws them. */
deck_grid_t deck_model_grid(void);
void deck_model_offer_grids(const deck_grid_t *grids, int count);
int deck_model_grids(deck_grid_t *out, int max_out);
bool deck_model_grid_offered(deck_grid_t grid);
bool deck_model_set_grid(deck_grid_t grid);  /* false when the board does not offer it */

/* Parser for the layout the host pushes over the USB console: {"grid":[cols,rows],"buttons":[...]}. A layout
 * without "grid" is 6 x 3. Ids run from 1 to cols x rows, without duplicates. */
typedef enum {
    DECK_LAYOUT_OK = 0,
    DECK_LAYOUT_INVALID,     /* count untouched */
    DECK_LAYOUT_OTHER_GRID,  /* valid JSON for a grid this call does not take */
} deck_layout_result_t;
/* `want` is the grid the layout must be for; NULL takes any valid grid. `grid` (may be NULL) receives the layout's. */
deck_layout_result_t deck_model_layout_from_json(const char *json_text, const deck_grid_t *want, deck_button_t *out,
                                                 int max_out, int *count, deck_grid_t *grid);
/* A layout for the panel's current grid: true only for DECK_LAYOUT_OK. */
bool deck_model_buttons_from_json(const char *json_text, deck_button_t *out,
                                  int max_out, int *count);

#ifdef __cplusplus
}
#endif
