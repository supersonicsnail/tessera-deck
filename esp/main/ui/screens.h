/* What the files of the panel's UI offer each other. ui.cpp builds the screens and runs their updates; each other file
 * is one screen or one job, and keeps its own state. Everything runs on the LVGL task. */
#pragma once
#include "deck_model.h"
#include "widgets.h"

namespace ui {
/* ---- Frame: the rail and the screens beside it (rail.cpp) ---- */
enum View { ViewKeys = 0, ViewT3, ViewMixer, ViewStatus, ViewTodo, ViewDiscord, ViewSpotify, ViewCouch, ViewCount };
extern const char *const ViewNames[ViewCount], *const ViewIcons[ViewCount];
extern lv_obj_t *screen, *views[ViewCount];
extern lv_obj_t *cards[ViewCount]; /* what holds a screen's cards: tiles are cut along them (update_tile_cuts) */
extern int view;                   /* the screen that shows, or would without the drawer or the clock over it */
/* Model state that several widgets show. update() sets these on the LVGL task and bound widgets follow; a widget's
 * bindings go away with it when it is deleted. */
extern lv_subject_t *link_subject; /* 1 while the PC answers pings, else 0; -1 until update_link has looked */
extern lv_subject_t *lock_subject; /* 1 while the panel is locked */
inline bool shows_linked() { return lv_subject_get_int(link_subject) == 1; }
void build_rail(lv_obj_t *rail);
void fill_rail();
void set_view(int next);
void refresh_rail();
void update_rail();
void update_rail_dot();
void show_unread(int all, int t3); /* the red counts on the clock and the T3 button */
/* While the PC does not answer: a card over the screen, which is dimmed, and a `summary` that says so. */
void add_offline_card(lv_obj_t *area, lv_obj_t *summary = nullptr);
void update_link();
void back_to_keys(lv_event_t *event); /* a swipe right on a screen */

/* ---- Keys (keys.cpp, key_swipe.cpp; keys.h between them) ---- */
void build_keys_view();
void sync_keys_view(); /* everything the model has, at boot */
void update_keys();    /* a new page, images and live values */
void animate_keys();   /* moving images, feedback, flashes and confirm holds */
void confirm_stop();
bool key_page_moving(); /* a swipe holds the page */
bool keys_picture_fresh();
void keep_keys_picture(bool fresh); /* around showing or hiding the keys, which is no change to them */
void show_keys_picture();
void drop_key_pictures();

/* ---- T3 Code: the list (t3_list.cpp) and the opened thread (t3_thread.cpp) ---- */
void build_t3_list();
void sync_t3_list();
void mark_t3_list_old();
bool t3_list_old();
void t3_list_signature(Hash &hash);
int t3_list_rows(); /* lanes drawn as fast rows */
void show_t3_list(bool shown);
void update_t3();
uint32_t t3_color(uint8_t state);
const char *t3_word(uint8_t state);
void build_t3_thread();
const char *t3_open_id(); /* "" while the list shows */
void open_t3(const deck_t3_lane_t &lane);
void close_t3();
void request_t3_thread();
void sync_t3_thread();
void t3_thread_signature(Hash &hash);
bool t3_job_running();
bool t3_job_ready();
void t3_job_step();
void redraw_t3_message(); /* the display turned: its picture is of no use */
/* The thread that was open before a restart opens again, where it was scrolled to. */
void restore_t3(const deck_place_t &place);
void reopen_t3(const deck_t3_lane_t &lane);
void cancel_resume();
void remember_t3(deck_place_t &place);

/* ---- The other screens ---- */
void build_mixer();
void sync_faders();
void update_mixer();
void build_status();
void sync_stats();
void update_status();
void build_todo();
void open_todo(); /* a tick does not wait for its row to move any more */
void update_todo();
void todo_scan(); /* in idle_work: marks filled rows for drawing */
void measure_todo_ahead();
void todo_signature(Hash &hash);
int todo_page();
void set_todo_page(int page);
void build_discord();
void sync_discord();
void update_discord();
void build_couch();
void update_couch();
void build_spotify();
void sync_spotify();
void spotify_scan();
void spotify_signature(Hash &hash);
constexpr int SpotifyBarY = H - Top - 96;

/* ---- Over the screens ---- */
void build_logo(lv_obj_t *rail); /* logo.cpp: the mark, the About sheet behind it and the lock badge */
bool about_open();
void update_lock();
void build_ambient(); /* ambient.cpp: the clock */
void update_ambient();
extern lv_obj_t *ambient;
extern const char *weather_shown; /* the icon on the clock now, for the tests */
extern char firmware_version[32];
bool booting();      /* boot.cpp */
void close_notice(); /* notice.cpp */
void update_notice();
extern lv_obj_t *drawer; /* drawer.cpp: quick settings and the notifications */
extern bool quiet;       /* game mode: no banners */
extern int unread;
inline bool drawer_open() { return drawer && !lv_obj_is_hidden(drawer); }
void build_drawer();
void close_drawer();
void sync_drawer();
void update_drawer(); /* the drawer, and threads that finished */
void drawer_gesture(lv_event_t *event);
void drawer_signature(Hash &hash);
void record_event(const char *text, const char *thread = "");

/* ---- Pictures of whole screens, drawn ahead (view_pictures.cpp) ---- */
void drop_picture(lv_draw_buf_t *&picture);
bool idle_running(); /* the panel's scans call idle_work; without them (the native tests) work is done at once */
void idle_work(lv_event_t *event);
void picture_invalidated(lv_event_t *event);
void drop_view_pictures();
void pictures_hold(); /* around hiding one screen and showing another */
void pictures_open();
bool t3_list_picture_ready();
bool view_needs_strips();
void draw_in_strips(lv_obj_t *obj);
void update_tile_cuts();
} // namespace ui

/* ---- What the board does itself (bsp/esp-bsp.h, link_commands.h). board_defaults.cpp stands in where there is none:
 * the native UI tests. ---- */
extern "C" {
/* Turns a picture for the board's turned stripes; `begin` and `put` make one a band at a time. */
bool bsp_display_picture_turn(lv_draw_buf_t *picture);
bool bsp_display_picture_begin(lv_draw_buf_t *picture);
void bsp_display_picture_put(lv_draw_buf_t *picture, const lv_draw_buf_t *band, int32_t y);
void bsp_display_picture_forget(const lv_draw_buf_t *picture);
/* A swipe's frames, put together from the turned pictures instead of LVGL drawing the slide. */
bool bsp_display_glide(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *const *pictures,
                       const int32_t *at);
bool bsp_display_show_picture(lv_obj_t *under, const lv_area_t *box, lv_color_t bg, lv_draw_buf_t *picture, int32_t x);
/* Full redraws walk the widgets once per tile: a tile then skips the children it cannot touch. */
void bsp_display_cull_children(lv_obj_t *parent);
void bsp_display_set_tile_cuts(const int16_t *xs, int nx, const int16_t *ys, int ny);
uint32_t bsp_display_scan_age_us(void);
int link_wifi_line(char *out, size_t size);
}
