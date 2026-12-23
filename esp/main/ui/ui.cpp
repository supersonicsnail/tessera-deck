// Tessera cockpit UI: a rail of four screens (keys, T3 Code, mixer, status) beside the content.
#include "ui.h"
#if __has_include("bsp/label_run.h")
#include "bsp/label_run.h"
#endif
/* Big tables that are not on any hot path go to PSRAM (EXT_RAM_BSS_ATTR, zero-initialised only): internal RAM is
 * where the draw stripes and the console task's stack must fit. When it ran out (the page cache added 36 KB here),
 * that stack landed in the slow RTC RAM and the console, so the host link, ran about 25 times slower. */
#if __has_include("esp_attr.h")
#include "esp_attr.h"
#endif
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
#include "icon_pack.h"
#include "a8_font.h"
#include "lvgl_private.h"  /* lv_cover_check_info_t, for the swipe's slide */
#include "deck_images.h"
#include "deck_model.h"
#include "esp_heap_caps.h"
#include "time_service.h"
#include "ui_palette.h"
#include <Arduino.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <lvgl.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#include <cstdlib>

extern const lv_font_t fq_font_dejavu_16;
extern const lv_font_t fq_font_dejavu_20;
extern const lv_font_t fq_font_dejavu_24;
extern const lv_font_t fq_font_dejavu_28;
extern const lv_font_t fq_font_dejavu_bold_20;
extern const lv_font_t fq_font_dejavu_bold_24;
extern const lv_font_t fq_font_dejavu_bold_28;
extern const lv_font_t fq_font_dejavu_bold_40;
/* The type one size up, for the 1280 x 800 screen. */
extern const lv_font_t fq_font_dejavu_30;
extern const lv_font_t fq_font_dejavu_34;
extern const lv_font_t fq_font_dejavu_bold_30;
extern const lv_font_t fq_font_dejavu_bold_34;
extern const lv_font_t fq_font_dejavu_bold_50;
extern const lv_font_t fq_font_montserrat_60;

namespace {
/* The screen is 1280 x 800 (the Waveshare 10.1", turned to landscape). The layout is written in units of a 1024 x 600
 * design and every length goes through sc(), a quarter larger; the text is one size up from the design (fit). */
int W=1280,H=800,Rail=84,Pad=26,Top=22,ContentW=W-Rail-2*Pad,HeadH=50,RailTop=84,RailPitch=60;
float scale=1.25f;
int sc(int v) {return static_cast<int>(std::lround(v*scale));}
/* The type for text drawn at `font` in the 1024 x 600 design: one size up when `up`. */
const lv_font_t *fit_to(const lv_font_t *font,bool up) {
    if(up){
        if(font==&fq_font_dejavu_16)return &fq_font_dejavu_20;
        if(font==&fq_font_dejavu_20)return &fq_font_dejavu_24;
        if(font==&fq_font_dejavu_24)return &fq_font_dejavu_30;
        if(font==&fq_font_dejavu_28)return &fq_font_dejavu_34;
        if(font==&fq_font_dejavu_bold_20)return &fq_font_dejavu_bold_24;
        if(font==&fq_font_dejavu_bold_24)return &fq_font_dejavu_bold_30;
        if(font==&fq_font_dejavu_bold_28)return &fq_font_dejavu_bold_34;
        if(font==&fq_font_dejavu_bold_40)return &fq_font_dejavu_bold_50;
        if(font==&lv_font_montserrat_48)return &fq_font_montserrat_60;
        if(font==&lv_font_montserrat_40)return &lv_font_montserrat_48;
        if(font==&lv_font_montserrat_32)return &lv_font_montserrat_40;
        if(font==&lv_font_montserrat_24)return &lv_font_montserrat_32;
    }
    return font;
}
const lv_font_t *fit(const lv_font_t *font) {return fit_to(font,true);}
/* Inside a key, lengths and type follow the key's own size: 7 x 4 keys (145 x 159) are about the size of the design's
 * keys and are drawn like them; 6 x 3 keys are a quarter larger and get the larger type, 8 x 4 keys a little smaller. */
float key_scale=1;bool key_large=false;
/* Titles go one size up from the design on 7 x 4 keys too (16 px is under 3 mm on the 10.1" glass); 8 x 4 keeps them. */
bool title_up=false;
int ks(int v) {return static_cast<int>(std::lround(v*key_scale));}
/* A key's icon stays at the font's own 60 px when the key is within 10% of that size: a scaled glyph is drawn through a
 * layer, which doubled the cost of drawing a page of 28 keys for 1 or 2 px of size nobody sees. */
int key_icon_px() {const int px=ks(60);return px>=54&&px<=66?60:px;}
const lv_font_t *kfit(const lv_font_t *font) {return fit_to(font,key_large);}
/* From a label's top to its baseline. */
int ascent(lv_obj_t *shown) {const auto *font=lv_obj_get_style_text_font(shown,LV_PART_MAIN);return lv_font_get_line_height(font)-font->base_line;}
using namespace ui_palette;
uint32_t mix(uint32_t from,uint32_t to,float t);
/* A key marked "confirm" sends its press only after this long a hold; the lock badge unlocks after LockHoldMs. */
constexpr uint32_t ConfirmMs=600,LockHoldMs=2000;
char firmware_version[32]="unknown";
/* The host pings every second; three missed pings mean nobody runs the keys. */
constexpr int64_t HostTimeoutMs=3500;
/* A pressed key stays highlighted until the host confirms it. Long multi-step
 * actions confirm late, so the highlight only gives up after this long. */
constexpr uint32_t PendingMs=10000;

enum View {ViewKeys=0,ViewT3,ViewMixer,ViewStatus,ViewTodo,ViewDiscord,ViewSpotify,ViewCount};
const char *const ViewIcons[ViewCount]={"lc:e0ff","lc:e1bb","lc:e162","lc:e038","lc:e4c3","lc:e118","lc:e122"};
const char *const ViewNames[ViewCount]={"keys","t3","mixer","status","todo","discord","spotify"};
const char *const ViewCaptions[ViewCount]={"Keys","T3","Mixer","PC","To-do","Discord","Spotify"};
/* The screen a rail entry shows: kinds 0-3 are the first four screens, 6 the to-do list; -1 for a shortcut. */
int view_of(uint8_t kind) {return kind<4?kind:kind==6?ViewTodo:kind==8?ViewDiscord:kind==9?ViewSpotify:-1;}
lv_obj_t *screen=nullptr,*views[ViewCount]{},*rail_items=nullptr,*rail_btn[DECK_RAIL_MAX]{},*rail_gl[DECK_RAIL_MAX]{};
deck_rail_item_t rail_list[DECK_RAIL_MAX]{};
int rail_count=0,rail_t3=-1;uint32_t rail_version=0;
void refresh_rail();
void build_rail();
lv_obj_t *rail_marker=nullptr,*rail_dot=nullptr,*clock_label=nullptr,*link_label=nullptr;
int rail_pitch=0,rail_button_h=0;  /* set by build_rail: the rail spreads its buttons over its height */
int view=ViewKeys;
lv_obj_t *drawer=nullptr,*t3_badge=nullptr;
int unread_t3=0;
deck_place_t resume{};
void cancel_resume(){resume.thread[0]=0;resume.scroll=0;}
bool drawer_open(){return drawer&&!lv_obj_is_hidden(drawer);}
/* view_pictures.inc */
bool idle_running();
void drop_view_pictures();
void pictures_hold();
void pictures_open();
bool picture_ready(int i);
void draw_in_strips(lv_obj_t *obj);
bool view_needs_strips();
/* Nothing is marked for drawing until marks_on(). Sizes changed before this are laid out first: done in between, the areas
 * they mark would be lost, and the glass kept the old ones. */
void marks_off(lv_obj_t *obj) {lv_obj_update_layout(obj);lv_display_enable_invalidation(lv_obj_get_display(obj),false);}
void marks_on(lv_obj_t *obj) {lv_display_enable_invalidation(lv_obj_get_display(obj),true);}
void update_tile_cuts();
/* Model state that several widgets show. update() sets these on the LVGL task and bound widgets follow; a widget's
 * bindings go away with it when it is deleted. */
lv_subject_t *link_subject=nullptr;        /* 1 while the PC answers pings, else 0; -1 until update_link has looked */
lv_subject_t *lock_subject=nullptr;        /* 1 while the panel is locked */
lv_subject_t *brightness_subject=nullptr;  /* the About sheet's slider and its percentage */

/* Keys: indexed by slot (id - 1), six to a row. */
lv_obj_t *keys_area=nullptr,*page_label=nullptr,*profile_label=nullptr,*back_button=nullptr,*profile_chip=nullptr,*profile_dot=nullptr;
char profile_text[64]="";
int BackW=56;  /* set by ui_init */
/* By button id: a press waits for its answer; a new layout makes that answer stale, since the id then names
 * another key (a folder key's feedback arrives after the page it opened). Feedback nobody pressed for still shows. */
bool awaiting[DECK_MAX_BUTTONS+1]{},stale[DECK_MAX_BUTTONS+1]{};
uint32_t button_version=0,live_version=0,context_version=0;
struct ImageTile {
    std::shared_ptr<const DeckImage> image;
    lv_obj_t *widget=nullptr;
    lv_image_dsc_t descriptor{};
    uint32_t due=0;
    size_t frame=0;
};
struct ImageWait {char icon[DECK_ICON_NAME_MAX+1];int cx,cy;};  /* where an image the host has not sent yet goes */
/* Cached label draw state for a 1-slot key: the child lv_label widgets stay in the widget tree (preserving ui_tree,
 * tests and live updates), while the tile draws them directly in LV_EVENT_DRAW_MAIN and temporarily hides them for the
 * children loop (restored in LV_EVENT_DRAW_POST_END), skipping 56 widget walks per 28-key redraw. */
struct FastKeyDraw {
    lv_obj_t *glyph_obj=nullptr,*name_obj=nullptr;
    const lv_font_t *icon_font=nullptr,*title_font=nullptr;
    lv_color_t icon_color{},text_color{};
    bool draw_name=false,hid_glyph=false,hid_name=false;
};
/* One page of keys and everything known about each slot. The page on the glass is *K; the pages either side of it can be
 * built ahead, off the glass, so a swipe shows them at once (the page cache, see "Swipes" below). */
struct KeyPage {
    lv_obj_t *area=nullptr;  /* the keys' parent: inside keys_area while shown, else on a screen that never shows */
    lv_obj_t *keys[DECK_MAX_BUTTONS]{},*name_label[DECK_MAX_BUTTONS]{},*glyph_label[DECK_MAX_BUTTONS]{},*value_label[DECK_MAX_BUTTONS]{};
    lv_obj_t *sub_label[DECK_MAX_BUTTONS]{},*bar_fill[DECK_MAX_BUTTONS]{},*ring_arc[DECK_MAX_BUTTONS]{};
    FastKeyDraw fast[DECK_MAX_BUTTONS]{};
    bool gauge[DECK_MAX_BUTTONS]{};  /* ring_arc shows gauge_percent, not progress */
    int bar_width[DECK_MAX_BUTTONS]{};
    int ids[DECK_MAX_BUTTONS]{};
    uint32_t flash_until[DECK_MAX_BUTTONS]{},base_bg[DECK_MAX_BUTTONS]{};
    ImageTile images[DECK_MAX_BUTTONS];
    ImageWait image_wait[DECK_MAX_BUTTONS]{};
    /* What each slot shows, for building the next page in place (build_keys_now). */
    deck_button_t shown_key[DECK_MAX_BUTTONS]{};
    bool shown_plain[DECK_MAX_BUTTONS]{};
    lv_obj_t *blank[DECK_MAX_BUTTONS]{};  /* the faint tile of an empty slot */
    int built_cols=0,built_rows=0,built_key_w=0,built_key_h=0;
};
EXT_RAM_BSS_ATTR KeyPage key_pages[3];
KeyPage *K=&key_pages[0];
lv_obj_t *shelf=nullptr;  /* the screen the pages built ahead wait on */
bool building_ahead=false;  /* K points at a page kept ahead while it is built (build_ahead) */

lv_obj_t *t3_list=nullptr,*t3_area=nullptr,*t3_summary=nullptr,*t3_detail=nullptr;
int LaneH=105;  /* set by ui_init: six lanes fill the screen */
uint32_t t3_version=0,t3_dot=0;bool t3_dirty=false;  /* a hidden T3 screen is rebuilt when shown */

int FaderW=163,FaderGap=18,TrackH=340,TrackW=110;  /* set by ui_init */
lv_obj_t *mixer_area=nullptr,*fader_zone[DECK_FADERS_MAX]{},*fader_fill[DECK_FADERS_MAX]{},*fader_knob[DECK_FADERS_MAX]{};
lv_obj_t *fader_value[DECK_FADERS_MAX]{},*fader_mute[DECK_FADERS_MAX]{},*fader_icon[DECK_FADERS_MAX]{};
deck_fader_t faders[DECK_FADERS_MAX]{};
int fader_count=0;
uint32_t fader_hold[DECK_FADERS_MAX]{},fader_sent[DECK_FADERS_MAX]{},faders_version=0;

int StatW=211,StatH=156,StatGap=14,StatInset=18;  /* set by ui_init */
lv_obj_t *stats_area=nullptr,*stats_summary=nullptr,*stat_card[DECK_STATS_MAX]{},*stat_value[DECK_STATS_MAX]{};
lv_obj_t *stat_unit[DECK_STATS_MAX]{},*stat_spark[DECK_STATS_MAX]{},*stat_name[DECK_STATS_MAX]{};
/* Each card's last few minutes: the panel samples the level itself every StatSampleMs, so the history moves at an even
 * pace whatever the host sends; a card that changes reading starts again. Bars, newest on the right, older ones fainter. */
constexpr int StatSamples=36;constexpr uint32_t StatSampleMs=3000;
struct StatHistory {char name[sizeof(deck_stat_t::name)];uint8_t level[StatSamples];int count;uint32_t color;bool known;};
StatHistory stat_history[DECK_STATS_MAX]{};uint8_t stat_now[DECK_STATS_MAX]{};uint32_t stat_sampled=0;
int stat_count=-1;
uint32_t stats_version=0;

/* To-do: eight rows to a page, built once and filled in place, so a tick redraws one row. */
constexpr int TodoRows=8;
int TodoRowH=79,TodoGap=10,TodoClearW=212,TodoUpX=0;  /* set by build_todo */
lv_obj_t *todo_area=nullptr,*todo_summary=nullptr,*todo_title=nullptr,*todo_clear=nullptr,*todo_up=nullptr,*todo_down=nullptr,*todo_page_label=nullptr,*todo_empty=nullptr;
lv_obj_t *todo_row[TodoRows]{},*todo_ring[TodoRows]{},*todo_tick[TodoRows]{},*todo_star[TodoRows]{},*todo_text[TodoRows]{},*todo_due[TodoRows]{};
lv_obj_t *todo_empty_icon=nullptr,*todo_empty_title=nullptr,*todo_empty_hint=nullptr;
EXT_RAM_BSS_ATTR deck_todo_t todo_list[DECK_TODO_MAX]{};
int todo_order[DECK_TODO_MAX]{},todo_count=0,todo_page=0;
uint32_t todo_version=0;int todo_today=-1;bool todo_dirty=true,todo_linked=false;

/* Shared styles: LVGL keeps one copy for all objects instead of the same local properties on each one.
 * An added style still wins over the theme; a local property (a key's own color) wins over both. */
lv_style_t flat_style,key_down_style;
void init_styles() {
    lv_style_init(&flat_style);lv_style_set_bg_opa(&flat_style,LV_OPA_COVER);lv_style_set_border_width(&flat_style,0);
    lv_style_set_pad_all(&flat_style,0);lv_style_set_shadow_width(&flat_style,0);
    /* A key under the finger: it darkens and sinks. */
    lv_style_init(&key_down_style);lv_style_set_bg_color(&key_down_style,lv_color_hex(PressedBg));
    lv_style_set_transform_width(&key_down_style,sc(-4));lv_style_set_transform_height(&key_down_style,sc(-4));
}
void flat(lv_obj_t *object,uint32_t color) {
    lv_obj_add_style(object,&flat_style,0);lv_obj_set_style_bg_color(object,lv_color_hex(color),0);
    lv_obj_set_scrollable(object,false);
}
/* Maps U+2713 ('✓', absent from DejaVu Sans subset) to U+F00C (LV_SYMBOL_OK, present in every fq_dejavu text font). */
const char *map_check_glyph(const char *s,char *buf,size_t size) {
    if(!s)return "";
    if(!strstr(s,"\xE2\x9C\x93"))return s;
    size_t o=0;
    for(size_t i=0;s[i]&&o+4<size;){
        if(static_cast<unsigned char>(s[i])==0xE2&&static_cast<unsigned char>(s[i+1])==0x9C&&static_cast<unsigned char>(s[i+2])==0x93){
            buf[o++]='\xEF';buf[o++]='\x80';buf[o++]='\x8C';i+=3;
        }else buf[o++]=s[i++];
    }
    buf[o]='\0';
    return buf;
}
lv_obj_t *label(lv_obj_t *parent,const char *value,int x,int y,int width,const lv_font_t *font,uint32_t color) {
    char mapped[256];
    auto *result=lv_label_create(parent);lv_obj_set_pos(result,x,y);lv_obj_set_width(result,width);
    lv_label_set_text(result,map_check_glyph(value,mapped,sizeof(mapped)));lv_label_set_long_mode(result,LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(result,font,0);lv_obj_set_style_text_color(result,lv_color_hex(color),0);
    lv_obj_set_height(result,lv_font_get_line_height(font));  /* one line that ends in dots, never a second line */
    return result;
}
/* A plain surface that touches pass through. */
lv_obj_t *box(lv_obj_t *parent,int x,int y,int w,int h,int radius,uint32_t color) {
    auto *item=lv_obj_create(parent);flat(item,color);lv_obj_set_pos(item,x,y);lv_obj_set_size(item,w,h);
    lv_obj_set_style_radius(item,radius,0);lv_obj_set_clickable(item,false);
    return item;
}
lv_obj_t *clear_box(lv_obj_t *parent,int x,int y,int w,int h) {
    auto *item=box(parent,x,y,w,h,0,Bg);lv_obj_set_style_bg_opa(item,LV_OPA_TRANSP,0);
    return item;
}
/* A Lucide icon centred on (cx, cy) and drawn `px` high: decoded and scaled once into an A8 bitmap cache
 * (a8_font_scaled), avoiding LVGL's per-frame ARGB8888 transform layer on every rail, mixer and T3 icon. */
const lv_font_t *lucide(int px=60) {return a8_font_scaled(&deck_lucide_60,60,px);}
lv_obj_t *glyph(lv_obj_t *parent,const char *name,int cx,int cy,int px,uint32_t color) {
    char packed[5]{};
    if(!deck_lucide_glyph(name,packed))return nullptr;
    const lv_font_t *font=lucide(px);
    const int line=lv_font_get_line_height(font),w=px+4;
    auto *item=label(parent,packed,cx-w/2,cy-line/2,w,font,color);
    lv_obj_set_style_text_align(item,LV_TEXT_ALIGN_CENTER,0);lv_obj_set_clickable(item,false);
    return item;
}
/* A full circle that fills clockwise from the top for 0..100, with no knob and no touch of its own. */
lv_obj_t *make_ring(lv_obj_t *parent,int size,int width,uint32_t track,uint32_t fill,int value) {
    auto *arc=lv_arc_create(parent);lv_obj_set_size(arc,size,size);
    lv_arc_set_rotation(arc,270);lv_arc_set_bg_angles(arc,0,360);lv_arc_set_range(arc,0,100);lv_arc_set_value(arc,value);
    lv_obj_remove_style(arc,nullptr,LV_PART_KNOB);lv_obj_set_clickable(arc,false);
    lv_obj_set_style_arc_width(arc,width,LV_PART_MAIN);lv_obj_set_style_arc_width(arc,width,LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc,lv_color_hex(track),LV_PART_MAIN);lv_obj_set_style_arc_color(arc,lv_color_hex(fill),LV_PART_INDICATOR);
    return arc;
}
const char *fallback_icon(const char *name) {
    struct Entry{const char *name,*symbol;};
    static const Entry values[]={
      {"ok",LV_SYMBOL_OK},{"close",LV_SYMBOL_CLOSE},{"settings",LV_SYMBOL_SETTINGS},
      {"home",LV_SYMBOL_HOME},{"folder",LV_SYMBOL_DIRECTORY},{"download",LV_SYMBOL_DOWNLOAD},
      {"refresh",LV_SYMBOL_REFRESH},{"play",LV_SYMBOL_PLAY},{"pause",LV_SYMBOL_PAUSE},
      {"stop",LV_SYMBOL_STOP},{"plus",LV_SYMBOL_PLUS},{"minus",LV_SYMBOL_MINUS},
      {"loop",LV_SYMBOL_LOOP},{"list",LV_SYMBOL_LIST},{"upload",LV_SYMBOL_UPLOAD},
      {"bolt",LV_SYMBOL_CHARGE},{"bell",LV_SYMBOL_BELL},{"wifi",LV_SYMBOL_WIFI},
      {"trash",LV_SYMBOL_TRASH},{"edit",LV_SYMBOL_EDIT}};
    for(const auto& item:values)if(!strcmp(name,item.name))return item.symbol;
    return nullptr;  /* unknown: the caller shows a neutral icon */
}
int slot_of(lv_event_t *event) {return static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));}
void *slot_data(int slot) {return reinterpret_cast<void*>(static_cast<intptr_t>(slot));}

/* Set a color only when it differs: LVGL redraws the object on every set, even to the same value. */
void set_color(lv_obj_t *object,lv_style_prop_t prop,uint32_t hex,lv_style_selector_t selector=0) {
    const lv_color_t color=lv_color_hex(hex);lv_style_value_t value{};
    if(lv_obj_get_local_style_prop(object,prop,&value,selector)==LV_STYLE_RES_FOUND&&lv_color_eq(value.color,color))return;
    value.color=color;lv_obj_set_local_style_prop(object,prop,value,selector);
}

/* ---- Keys ---------------------------------------------------------------------------------------- */
void image_frame(ImageTile& value) {
    value.descriptor.header.magic=LV_IMAGE_HEADER_MAGIC;value.descriptor.header.cf=LV_COLOR_FORMAT_RGB565A8;
    value.descriptor.header.w=value.image->width;value.descriptor.header.h=value.image->height;
    value.descriptor.header.stride=value.image->width*2;value.descriptor.data=value.image->frames[value.frame].data();
    value.descriptor.data_size=value.image->frames[value.frame].size();lv_image_cache_drop(&value.descriptor);
    lv_image_set_src(value.widget,&value.descriptor);lv_obj_invalidate(value.widget);
    value.due=millis()+value.image->durations[value.frame];
}
/* The "done" answer: green at once, then back to the key's own colour over DoneFadeMs, so the key feels released the
 * moment the PC confirms (a solid half-second flash read as a slow release on the board). The key's colour rides in
 * the animation's user data. */
constexpr uint32_t DoneFadeMs=200;
void done_fade(lv_anim_t *anim,int32_t mix) {
    const auto base=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_anim_get_user_data(anim)));
    lv_obj_set_style_bg_color(static_cast<lv_obj_t*>(anim->var),lv_color_mix(lv_color_hex(ui_palette::OkBg),lv_color_hex(base),static_cast<uint8_t>(mix)),0);
}
void stop_key_anims(lv_obj_t *tile) {lv_anim_delete(tile,nullptr);}
void shown_changed_now();
void flash(int slot,uint32_t color,uint32_t ms) {
    auto *tile=K->keys[slot];stop_key_anims(tile);lv_obj_set_style_bg_opa(tile,LV_OPA_COVER,0);
    lv_obj_set_style_bg_color(tile,lv_color_hex(color),0);K->flash_until[slot]=millis()+ms;shown_changed_now();
    /* Waiting for the PC the key just stays in its pressed colour: no pulse (it read as a second, pointless blink after
     * every tap). The answer ends it with one green flash, or red for a failure. */
}
void send_press(int slot,bool hold) {
    /* Without a host nothing runs the action: say so at once, and keep nothing back, or a PC that wakes from sleep
     * or answers late would run the press the panel just showed as refused. */
    if(!deck_model_host_linked(HostTimeoutMs)){flash(slot,AlertBg,500);return;}
    /* Refused when a new layout arrived since this grid was built: the key at this slot may belong to it. */
    if(!deck_model_record_touch(K->ids[slot],hold,button_version))return;
    awaiting[K->ids[slot]]=true;stale[K->ids[slot]]=false;
    flash(slot,PressedBg,PendingMs);
}
void press(lv_event_t *event) {
    const int slot=slot_of(event);
    if(slot<0||slot>=DECK_MAX_BUTTONS||!K->ids[slot]||deck_model_locked())return;
    send_press(slot,lv_event_get_code(event)==LV_EVENT_LONG_PRESSED);
}
/* A confirm key: a ring fills over ConfirmMs while the finger stays, and only then is the press sent
 * (by update()); lifting the finger or sliding off early sends nothing. */
lv_obj_t *confirm_ring=nullptr;int confirm_slot=-1;uint32_t confirm_started=0;lv_indev_t *confirm_indev=nullptr;
void confirm_fill(void *arc,int32_t value) {lv_arc_set_value(static_cast<lv_obj_t*>(arc),value);}
void confirm_stop() {if(confirm_ring)lv_obj_delete(confirm_ring);confirm_ring=nullptr;confirm_slot=-1;}  /* the delete ends its anim */
void confirm_touch(lv_event_t *event) {
    const int slot=slot_of(event);
    if(slot<0||slot>=DECK_MAX_BUTTONS||!K->ids[slot])return;
    confirm_stop();
    if(lv_event_get_code(event)!=LV_EVENT_PRESSED||deck_model_locked())return;
    auto *tile=K->keys[slot];const int size=LV_MIN(lv_obj_get_width(tile),lv_obj_get_height(tile))-ks(28);
    auto *arc=confirm_ring=make_ring(tile,size,ks(8),Bg,Accent,0);lv_obj_center(arc);
    confirm_slot=slot;confirm_started=millis();confirm_indev=lv_indev_active();
    lv_anim_t fill;lv_anim_init(&fill);lv_anim_set_var(&fill,arc);lv_anim_set_exec_cb(&fill,confirm_fill);
    lv_anim_set_values(&fill,0,100);lv_anim_set_duration(&fill,ConfirmMs);lv_anim_start(&fill);
}
void confirm_tick() {
    if(confirm_slot<0)return;
    if(deck_model_locked()){confirm_stop();return;}
    /* LVGL keeps a pressed key pressed wherever the finger goes, so PRESS_LOST never comes: check the point here. */
    if(confirm_indev){lv_point_t at;lv_indev_get_point(confirm_indev,&at);lv_area_t area;lv_obj_get_coords(K->keys[confirm_slot],&area);
        if(at.x<area.x1||at.x>area.x2||at.y<area.y1||at.y>area.y2){confirm_stop();return;}}
    if(millis()-confirm_started<ConfirmMs)return;
    const int slot=confirm_slot;confirm_stop();send_press(slot,false);
}
/* Swipes on the keys (docs/USING.md, "Swipes"): one finger sideways moves along the profile's pages, two fingers along
 * the profiles; inside a folder a swipe right is Back. The host moves and pushes the page; the panel only asks. A swipe
 * is never a tap on the key it started on. */
int (*finger_peak)()=nullptr,(*finger_now)()=nullptr;  /* the most fingers during this touch, and now; none natively: one */
lv_obj_t *page_dots=nullptr,*profile_toast=nullptr,*profile_toast_label=nullptr;
uint32_t toast_until=0;bool toast_shown=false;
int toast_for=0;  /* the profile number a two-finger swipe asked for: its name shows when the host gets there */
void send_nav(const char *what,int step) {
    if(deck_model_locked()||!deck_model_host_linked(HostTimeoutMs))return;
    char line[48];snprintf(line,sizeof(line),"{\"type\":\"nav\",\"do\":\"%s\",\"step\":%d}",what,step);deck_model_queue_line(line);
}
void go_back() {send_nav("back",-1);}
/* At the first or last page the dots (or, past the first or last profile, the profile chip) give a short shake toward the
 * swipe: there is nothing further. Only that small thing moves, so the keys are not drawn again. */
void shake(lv_obj_t *what,int step) {
    if(!what||lv_obj_is_hidden(what))return;
    lv_anim_t shake;lv_anim_init(&shake);lv_anim_set_var(&shake,what);lv_anim_set_values(&shake,0,180);lv_anim_set_duration(&shake,220);
    lv_anim_set_user_data(&shake,reinterpret_cast<void*>(static_cast<intptr_t>(step)));
    lv_anim_set_custom_exec_cb(&shake,[](lv_anim_t *anim,int32_t v){
        const int step=static_cast<int>(reinterpret_cast<intptr_t>(lv_anim_get_user_data(anim)));
        lv_obj_set_style_translate_x(static_cast<lv_obj_t*>(anim->var),-step*sc(10)*lv_trigo_sin(static_cast<int16_t>(v))/LV_TRIGO_SIN_MAX,0);});
    lv_anim_start(&shake);
}
bool start_drag(lv_indev_t *indev,int step);
int32_t touch_x=0,touch_y=0;
int moving_height() {
    return K->built_cols==7&&K->built_rows==4 ? 3*(K->built_key_h+sc(12)) : H-2*Top-HeadH;
}
void swipe(lv_event_t *) {
    auto *indev=lv_indev_active();if(!indev)return;
    confirm_stop();  /* any swipe, up and down too, cancels a confirm hold, even one that stays on the key */
    const lv_dir_t dir=lv_indev_get_gesture_dir(indev);
    if(dir!=LV_DIR_LEFT&&dir!=LV_DIR_RIGHT)return;
    lv_indev_wait_release(indev);
    const int step=dir==LV_DIR_LEFT?1:-1;  /* the keys go left: the next page comes in from the right */
    const auto context=deck_model_context();
    if(finger_peak&&finger_peak()>=2) {
        /* One of two fingers came up: LVGL's point jumped to the other finger, which looks like a fast swipe. Not one. */
        if(finger_now&&finger_now()<finger_peak())return;
        if(context.profiles&&(context.profile_no+step<1||context.profile_no+step>context.profiles)){shake(profile_chip,step);return;}
        toast_for=context.profile_no?context.profile_no+step:-1;send_nav("profile",step);return;
    }
    if(touch_y>=Top+HeadH+moving_height())return;
    if(context.can_go_back||!context.pages){if(step<0)go_back();return;}  /* a folder, or a host that gave no page row */
    if(context.page_no+step<1||context.page_no+step>context.pages) {
        if(step<0)go_back();  /* the first page: back to where a rail shortcut came from, if one did, so no shake */
        else shake(page_dots,step);
        return;
    }
    if(finger_peak&&finger_peak()>=2)return;
    if(start_drag(indev,step))return;  /* the page follows the finger: the host hears of it when it lands */
    send_nav("page",step);
}
/* One dot per page of the profile, the current one lit, in the edge under the keys; none for a single page or in a folder. */
void update_dots(const deck_context_t& context) {
    if(!page_dots)return;
    const int count=context.pages>1&&!context.can_go_back?LV_MIN(context.pages,12):0;
    lv_obj_set_hidden(page_dots,!count);
    if(!count)return;
    while(static_cast<int>(lv_obj_get_child_count(page_dots))>count)lv_obj_delete(lv_obj_get_child(page_dots,-1));
    while(static_cast<int>(lv_obj_get_child_count(page_dots))<count)box(page_dots,0,0,sc(8),sc(8),sc(4),Line);
    const int lit=LV_MIN(context.page_no,12)-1;
    for(int i=0;i<count;++i)set_color(lv_obj_get_child(page_dots,i),LV_STYLE_BG_COLOR,i==lit?Accent:Line);
}
/* After a two-finger swipe the new profile's name shows over the keys for a second. */
void show_profile_toast(const char *name) {
    if(!profile_toast)return;
    lv_label_set_text(profile_toast_label,name);lv_obj_set_hidden(profile_toast,false);lv_obj_move_foreground(profile_toast);
    toast_until=millis()+1000;toast_shown=true;
}
void back_pressed(lv_event_t *) {go_back();}
/* The touch that is down now is spent: it must not press or hold what shows next. */
void wait_release_all() {for(auto *indev=lv_indev_get_next(nullptr);indev;indev=lv_indev_get_next(indev))lv_indev_wait_release(indev);}
/* A touch on a dimmed panel only wakes it, wherever it lands, and never
 * reaches a key: the indev ignores the rest of the touch until release. */

void touch_started(lv_event_t *event) {
    lv_point_t point;lv_indev_get_point(static_cast<lv_indev_t*>(lv_event_get_target(event)),&point);touch_x=point.x;touch_y=point.y;
}
void wake_touch(lv_event_t *event) {
    if(!deck_model_dimmed())return;
    deck_model_request_wake();
    auto *indev=static_cast<lv_indev_t*>(lv_event_get_target(event));
    lv_indev_stop_processing(indev);lv_indev_wait_release(indev);
}
/* The deck: the panel's grid of keys (6 x 3, or 7 x 4 and 8 x 4 on a board that offers them), each in the slot its id
 * names, so the panel shows what the editor shows. */
uint32_t image_generation=0;bool image_missing=false;  /* a key waits for an image the host has not sent yet */
EXT_RAM_BSS_ATTR char asked_images[DECK_MAX_BUTTONS][64]{};
uint32_t asked_layout=0,asked_at=0;
bool ask_once(const char *icon) {  /* each rebuild while images stream in would ask again and crowd out touches */
    if(asked_layout!=deck_model_buttons_version()||millis()-asked_at>60000){memset(asked_images,0,sizeof(asked_images));asked_layout=deck_model_buttons_version();asked_at=millis();}
    for(auto& asked:asked_images){if(!strncmp(asked,icon,sizeof(asked_images[0])-1))return false;if(!asked[0]){snprintf(asked,sizeof(asked_images[0]),"%s",icon);return true;}}
    return false;
}
/* The editor's Text size and Bold. There is no bold 16 px font, so bold at 16 uses bold 20. */
const lv_font_t *title_font(const deck_button_t& value) {
    const bool up=key_large||title_up;
    switch(value.title_size) {
      case 20:return fit_to(value.title_bold?&fq_font_dejavu_bold_20:&fq_font_dejavu_20,up);
      case 24:return fit_to(value.title_bold?&fq_font_dejavu_bold_24:&fq_font_dejavu_24,up);
      case 28:return fit_to(value.title_bold?&fq_font_dejavu_bold_28:&fq_font_dejavu_28,up);
      default:return fit_to(value.title_bold?&fq_font_dejavu_bold_20:&fq_font_dejavu_16,up);
    }
}
/* A title takes one line, or two when it is wider than the key and has a space to break at; a longer one ends in dots
 * on the second line. A single long word stays on one line and ends in dots, instead of breaking mid-word. */
int title_lines(const char *text,const lv_font_t *font,int width) {
    if(!strchr(text,' '))return 1;
    for(const char *word=text;*word;) {  /* a word wider than the key would break inside it: one line with dots instead */
        const char *end=strchr(word,' ');const size_t length=end?static_cast<size_t>(end-word):strlen(word);
        char one[DECK_BUTTON_LABEL_MAX+1];snprintf(one,sizeof(one),"%.*s",static_cast<int>(LV_MIN(length,sizeof(one)-1)),word);
        lv_point_t size;lv_text_get_size(&size,one,font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        if(size.x>width)return 1;
        word+=length;while(*word==' ')++word;
    }
    lv_point_t size;lv_text_get_size(&size,text,font,0,0,width,LV_TEXT_FLAG_NONE);
    return size.y>lv_font_get_line_height(font)?2:1;
}
/* Where a key's title goes for its position (bottom, top, middle) and line count, and where its icon is centred. */
struct TitleBox {int y,h,cy;};
TitleBox title_box(const deck_button_t& value,const lv_font_t *font,int lines,int KeyH) {
    const int line=lv_font_get_line_height(font),h=lines*line,edge=ks(14);
    switch(value.title_position) {
      case 1:return {edge,h,(edge+h+KeyH)/2};                       /* top: the icon in the space below */
      case 2:return {(KeyH-h)/2,h,KeyH/2};                          /* middle: over the icon */
      case 3:return {KeyH-h-edge,h,KeyH/2};                         /* hidden: the icon in the middle */
      default:return {KeyH-h-edge,h,(KeyH-h-edge)/2+ks(6)};         /* bottom */
    }
}
void set_title(lv_obj_t *name,const deck_button_t& value,int KeyW,int KeyH) {
    char mapped[DECK_BUTTON_LABEL_MAX*2+4];
    const char *shown=map_check_glyph(value.label,mapped,sizeof(mapped));
    const lv_font_t *font=lv_obj_get_style_text_font(name,LV_PART_MAIN);
    const int room=KeyW-2*ks(6),lines=value.title_position==3?1:title_lines(shown,font,room);
    const TitleBox at=title_box(value,font,lines,KeyH);
    /* LONG_DOT wraps within the label's height: one line, or two that end in dots when even they are too short. */
    if(strcmp(lv_label_get_text(name),shown))lv_label_set_text(name,shown);
    lv_obj_set_pos(name,ks(6),at.y);lv_obj_set_size(name,room,at.h);
}
/* The ring's inside is about 80 px wide: longer values ("100%", "3.8GHz", "302rpm") step down a size, measured, instead
 * of touching the ring. */
const lv_font_t *gauge_font(const char *text) {
    const int inside=ks(104)-2*ks(8)-ks(10);
    for(const lv_font_t *font:{&fq_font_dejavu_bold_28,&fq_font_dejavu_bold_24,&fq_font_dejavu_bold_20}){
        lv_point_t size;lv_text_get_size(&size,text,kfit(font),0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        if(size.x<=inside)return kfit(font);
    }
    return kfit(&fq_font_dejavu_16);
}
/* Sets a ring's value and its size, keeping the line centred where it was. */
void gauge_value(lv_obj_t *shown,const char *text) {
    const lv_font_t *font=gauge_font(text);int line=lv_font_get_line_height(font);
    int mid=lv_obj_get_style_y(shown,LV_PART_MAIN)+lv_obj_get_style_height(shown,LV_PART_MAIN)/2;
    lv_label_set_text(shown,text);lv_obj_set_style_text_font(shown,font,0);
    lv_obj_set_height(shown,line);lv_obj_set_y(shown,mid-line/2);
}
void sync_fast_key(int slot) {
    auto& fk=K->fast[slot];
    fk.glyph_obj=K->glyph_label[slot];
    fk.name_obj=K->name_label[slot];
    fk.draw_name=false;
    if(fk.glyph_obj){
        fk.icon_font=lv_obj_get_style_text_font(fk.glyph_obj,LV_PART_MAIN);
        fk.icon_color=lv_obj_get_style_text_color(fk.glyph_obj,LV_PART_MAIN);
    }
    if(fk.name_obj){
        fk.title_font=lv_obj_get_style_text_font(fk.name_obj,LV_PART_MAIN);
        fk.text_color=lv_obj_get_style_text_color(fk.name_obj,LV_PART_MAIN);
        const char *txt=lv_label_get_text(fk.name_obj);
        if(!lv_obj_is_hidden(fk.name_obj)&&txt&&txt[0]){
            const int32_t w=lv_obj_get_style_width(fk.name_obj,LV_PART_MAIN);
            const int32_t h=lv_obj_get_style_height(fk.name_obj,LV_PART_MAIN);
            lv_point_t sz;lv_text_get_size(&sz,txt,fk.title_font,0,0,w,LV_TEXT_FLAG_NONE);
            fk.draw_name=sz.x<=w&&sz.y<=h;
        }
    }
}
void fast_key_draw(lv_event_t *event) {
    auto *fk=static_cast<FastKeyDraw*>(lv_event_get_user_data(event));
    if(!fk)return;
    if(lv_event_get_code(event)==LV_EVENT_DRAW_POST_END){
        if(fk->hid_glyph&&fk->glyph_obj){fk->glyph_obj->hidden=0;fk->hid_glyph=false;}
        if(fk->hid_name&&fk->name_obj){fk->name_obj->hidden=0;fk->hid_name=false;}
        return;
    }
    lv_obj_t *tile=lv_event_get_current_target_obj(event);
    lv_layer_t *layer=lv_event_get_layer(event);
    lv_area_t clip;
    if(!layer||layer->opa<=LV_OPA_MIN||lv_obj_has_state(tile,LV_STATE_PRESSED)||
       !lv_area_intersect(&clip,&layer->_clip_area,&tile->coords))return;
    const lv_area_t saved_clip=layer->_clip_area;
    layer->_clip_area=clip;
    lv_draw_label_dsc_t dsc;lv_draw_label_dsc_init(&dsc);
    dsc.align=LV_TEXT_ALIGN_CENTER;dsc.text_local=0;
    if(fk->glyph_obj&&!fk->glyph_obj->hidden){
        if(lv_area_is_on(&clip,&fk->glyph_obj->coords)){
            dsc.color=fk->icon_color;dsc.font=fk->icon_font;dsc.text=lv_label_get_text(fk->glyph_obj);
            lv_draw_label(layer,&dsc,&fk->glyph_obj->coords);
        }
        fk->glyph_obj->hidden=1;fk->hid_glyph=true;
    }
    if(fk->draw_name&&fk->name_obj&&!fk->name_obj->hidden){
        if(lv_area_is_on(&clip,&fk->name_obj->coords)){
            dsc.color=fk->text_color;dsc.font=fk->title_font;dsc.text=lv_label_get_text(fk->name_obj);
            lv_draw_label(layer,&dsc,&fk->name_obj->coords);
        }
        fk->name_obj->hidden=1;fk->hid_name=true;
    }
    layer->_clip_area=saved_clip;
}
/* One key, built from nothing. */
uint32_t default_tile(int slot) {
    return K->built_cols==7&&K->built_rows==4&&slot>=21?RailOn:Card;
}
void create_key(int slot,const deck_button_t& value,int Cols,int KeyW,int KeyH,int Gap) {
    const int cells=value.span<2?1:(value.span>Cols-slot%Cols?Cols-slot%Cols:value.span);
    auto *tile=lv_button_create(K->area);K->keys[slot]=tile;K->ids[slot]=value.id;
    const int width=cells*KeyW+(cells-1)*Gap;
    lv_obj_set_pos(tile,(slot%Cols)*(KeyW+Gap),(slot/Cols)*(KeyH+Gap));lv_obj_set_size(tile,width,KeyH);
    K->base_bg[slot]=(value.style&DECK_STYLE_BG)?value.bg:default_tile(slot);
    flat(tile,K->base_bg[slot]);lv_obj_set_style_radius(tile,ks(20),0);
    if(value.style&DECK_STYLE_BORDER){lv_obj_set_style_border_width(tile,2,0);lv_obj_set_style_border_color(tile,lv_color_hex(value.border),0);}
    lv_obj_add_style(tile,&key_down_style,LV_STATE_PRESSED);
    /* A one-slot key: the title first, one line or two, and the icon centred in the room it leaves. */
    const lv_font_t *tfont=title_font(value);
    const TitleBox tbox=title_box(value,tfont,value.title_position==3?1:title_lines(value.label,tfont,KeyW-2*ks(6)),KeyH);
    const int cx=cells>1?ks(58):KeyW/2,cy=cells>1?KeyH/2-ks(12):tbox.cy;
    auto image=deck_image_get(value.icon);
    if(!image&&!strncmp(value.icon,"im:",3)){
        image_missing=true;
        /* The host may believe the panel still has it (the cache dropped it): ask for it again. */
        if(ask_once(value.icon)){char line[96];snprintf(line,sizeof(line),"{\"type\":\"image\",\"id\":\"%.60s\"}",value.icon);deck_model_queue_line(line);}
    }
    if(cells>1&&value.ring&&value.has_progress){
        /* A ring (a timer) on the left, the time big to its right. */
        const int ring=ks(104);
        K->ring_arc[slot]=make_ring(tile,ring,ks(10),0x0A0E10,value.color,value.progress);lv_obj_set_pos(K->ring_arc[slot],ks(14),(KeyH-ring)/2);
    } else if(value.has_gauge){
        /* A ring filled to the percentage with the value inside; the badge says what is measured. */
        const int ring=ks(104);
        K->ring_arc[slot]=make_ring(tile,ring,ks(8),0x0A0E10,value.color,value.gauge_percent);lv_obj_set_pos(K->ring_arc[slot],cx-ring/2,cy-ring/2);
        K->gauge[slot]=true;
        auto *shown=K->value_label[slot]=label(tile,value.gauge_text,cx-KeyW/2,cy-18,KeyW,fit_to(&fq_font_dejavu_bold_28,key_large),value.color);
        gauge_value(shown,value.gauge_text);
        lv_obj_set_style_text_align(shown,LV_TEXT_ALIGN_CENTER,0);
        if(value.gauge_badge[0])glyph(tile,value.gauge_badge,ks(18),ks(18),ks(20),Muted);
    } else if(image){
        auto& target=K->images[slot];target.image=image;target.widget=lv_image_create(tile);
        lv_obj_set_pos(target.widget,cx-image->width/2,cy-image->height/2);lv_obj_set_clickable(target.widget,false);
        image_frame(target);
    } else if(!(K->glyph_label[slot]=glyph(tile,value.icon,cx,cy,key_icon_px(),value.color))){
        const char *symbol=fallback_icon(value.icon);
        if(!symbol)K->glyph_label[slot]=glyph(tile,"lc:e426",cx,cy,key_icon_px(),value.color);  /* an app window: neutral, never a check mark */
        else{auto *shown=K->glyph_label[slot]=label(tile,symbol,0,cy-26,KeyW,&lv_font_montserrat_48,value.color);  /* icon size, not scaled */
            lv_obj_set_style_text_align(shown,LV_TEXT_ALIGN_CENTER,0);}
    }
    if(!image&&!K->ring_arc[slot]&&!strncmp(value.icon,"im:",3)){
        snprintf(K->image_wait[slot].icon,sizeof(K->image_wait[slot].icon),"%s",value.icon);K->image_wait[slot].cx=cx;K->image_wait[slot].cy=cy;}
    const uint32_t ink=(value.style&DECK_STYLE_TEXT)?value.text:Text;
    if(cells>1){
        /* Wide key: the title and a second line to the right of the icon, a progress bar underneath. */
        const int left=value.ring?ks(130):ks(112),room=width-left-ks(14);
        K->name_label[slot]=label(tile,value.label,left,value.ring?ks(40):ks(30),room,kfit(value.ring?&fq_font_dejavu_bold_28:&fq_font_dejavu_bold_24),ink);
        K->sub_label[slot]=label(tile,value.sub,left,value.ring?ks(82):ks(70),room,kfit(&fq_font_dejavu_20),Muted);
        if(value.has_progress&&!value.ring){
            K->bar_width[slot]=room;
            auto *track=box(tile,left,KeyH-ks(38),room,ks(6),3,Bg);
            K->bar_fill[slot]=box(track,0,0,room*value.progress/100,ks(6),3,value.color);
        }
    } else {
    /* Text size, position and bold from the editor: bottom (the default), top, middle or hidden. */
    auto *name=K->name_label[slot]=label(tile,value.label,0,0,KeyW,tfont,ink);set_title(name,value,KeyW,KeyH);
    lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_CENTER,0);lv_obj_set_hidden(name,value.title_position==3);
    if(!K->images[slot].widget&&!K->ring_arc[slot]){
        sync_fast_key(slot);
        lv_obj_add_event_cb(tile,fast_key_draw,LV_EVENT_DRAW_MAIN,&K->fast[slot]);
        lv_obj_add_event_cb(tile,fast_key_draw,LV_EVENT_DRAW_POST_END,&K->fast[slot]);
    }
    }
    /* Small marks in the corner say what else a key does: a ring for a long press, two dots for a double tap. */
    int right=width-ks(12);
    if(value.has_double)for(int dot=0;dot<2;++dot){box(tile,right-ks(8),ks(12),ks(8),ks(8),ks(4),Muted);right-=ks(13);}
    if(value.has_hold){auto *ring=box(tile,right-ks(14),ks(9),ks(14),ks(14),ks(7),Card);lv_obj_set_style_bg_opa(ring,LV_OPA_TRANSP,0);lv_obj_set_style_border_width(ring,2,0);lv_obj_set_style_border_color(ring,lv_color_hex(Muted),0);}
    if(value.confirm){for(auto code:{LV_EVENT_PRESSED,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})lv_obj_add_event_cb(tile,confirm_touch,code,slot_data(slot));return;}
    /* With a hold action, a click is a short press only; a long press reports a hold instead. */
    lv_obj_add_event_cb(tile,press,value.has_hold?LV_EVENT_SHORT_CLICKED:LV_EVENT_CLICKED,slot_data(slot));
    if(value.has_hold)lv_obj_add_event_cb(tile,press,LV_EVENT_LONG_PRESSED,slot_data(slot));
}
/* A plain key (one slot, a Lucide icon, no gauge or bar) of the same shape as the one at its slot takes the new
 * page's label, icon and colors in place: no widgets are made or deleted, which costs more than drawing them. */
bool plain_key(const deck_button_t& value) {
    char packed[5]{};
    return value.span<2&&!value.has_gauge&&!value.has_progress&&!value.ring&&strncmp(value.icon,"im:",3)&&deck_lucide_glyph(value.icon,packed);
}
bool same_shape(const deck_button_t& a,const deck_button_t& b) {
    return a.title_size==b.title_size&&a.title_position==b.title_position&&a.title_bold==b.title_bold&&a.has_hold==b.has_hold&&
           a.has_double==b.has_double&&a.confirm==b.confirm&&((a.style^b.style)&DECK_STYLE_BORDER)==0;
}
void restyle_key(int slot,const deck_button_t& value) {
    auto *tile=K->keys[slot];K->ids[slot]=value.id;
    stop_key_anims(tile);K->flash_until[slot]=0;lv_obj_set_style_bg_opa(tile,LV_OPA_COVER,0);  /* a press still pulsing or fading */
    K->base_bg[slot]=(value.style&DECK_STYLE_BG)?value.bg:default_tile(slot);set_color(tile,LV_STYLE_BG_COLOR,K->base_bg[slot]);
    if(value.style&DECK_STYLE_BORDER)set_color(tile,LV_STYLE_BORDER_COLOR,value.border);
    char packed[5]{};deck_lucide_glyph(value.icon,packed);
    if(strcmp(lv_label_get_text(K->glyph_label[slot]),packed))lv_label_set_text(K->glyph_label[slot],packed);
    set_color(K->glyph_label[slot],LV_STYLE_TEXT_COLOR,value.color);
    set_title(K->name_label[slot],value,K->built_key_w,K->built_key_h);
    const lv_font_t *font=lv_obj_get_style_text_font(K->name_label[slot],LV_PART_MAIN);
    const TitleBox at=title_box(value,font,lv_obj_get_style_height(K->name_label[slot],LV_PART_MAIN)>lv_font_get_line_height(font)?2:1,K->built_key_h);
    const int gline=lv_font_get_line_height(lv_obj_get_style_text_font(K->glyph_label[slot],LV_PART_MAIN));
    lv_obj_set_y(K->glyph_label[slot],at.cy-gline/2);  /* a title that now takes two lines lifts the icon */
    set_color(K->name_label[slot],LV_STYLE_TEXT_COLOR,(value.style&DECK_STYLE_TEXT)?value.text:Text);
    sync_fast_key(slot);
}
void drop_key(int slot) {
    if(K->keys[slot])lv_obj_delete(K->keys[slot]);  /* its animations and a confirm ring go with it */
    if(K->blank[slot])lv_obj_delete(K->blank[slot]);
    if(!building_ahead&&confirm_slot==slot){confirm_ring=nullptr;confirm_slot=-1;}
    lv_image_cache_drop(&K->images[slot].descriptor);K->images[slot]=ImageTile{};
    K->keys[slot]=K->blank[slot]=K->name_label[slot]=K->glyph_label[slot]=K->value_label[slot]=K->sub_label[slot]=K->bar_fill[slot]=K->ring_arc[slot]=nullptr;
    K->fast[slot]=FastKeyDraw{};
    K->gauge[slot]=K->shown_plain[slot]=false;K->ids[slot]=0;K->flash_until[slot]=0;K->bar_width[slot]=0;K->image_wait[slot]=ImageWait{};
}
bool key_pressed() {
    for(auto *tile:K->keys)if(tile&&lv_obj_has_state(tile,LV_STATE_PRESSED))return true;
    return false;
}
/* Builds *K from `list`: the page on the glass, or a page kept ahead (K pointed at it for the while). */
void build_page(const deck_button_t *list,int count) {
    const deck_grid_t grid=deck_model_grid();const int Cols=grid.cols,Rows=grid.rows,Slots=Cols*Rows;
    const int Gap=sc(12),KeyW=(ContentW-(Cols-1)*Gap)/Cols,KeyH=(H-2*Top-HeadH-(Rows-1)*Gap)/Rows;  /* 138 x 160 at 6 x 3 on 1024 x 600 */
    key_scale=LV_MIN(KeyW/138.f,KeyH/160.f);key_large=key_scale>1.1f;title_up=key_scale>.97f;  /* 7 x 4: 147 x 165 */
    K->built_key_w=KeyW;K->built_key_h=KeyH;
    /* Another grid, or a finger on a key: everything new. A key kept under a finger would take the release as a
     * click on the new page's key. */
    if(Cols!=K->built_cols||Rows!=K->built_rows||key_pressed()){
        lv_obj_clean(K->area);
        for(int slot=0;slot<DECK_MAX_BUTTONS;++slot){K->keys[slot]=K->blank[slot]=nullptr;drop_key(slot);}
        K->built_cols=Cols;K->built_rows=Rows;
    }
    bool covered[DECK_MAX_BUTTONS]{};
    deck_button_t next[DECK_MAX_BUTTONS]{};bool has[DECK_MAX_BUTTONS]{};
    for(int n=0;n<count;++n){const deck_button_t& value=list[n];
        if(value.id<1||value.id>Slots)continue;
        next[value.id-1]=value;has[value.id-1]=true;
        for(int extra=1;extra<value.span&&value.id-1+extra<Slots&&(value.id-1)%Cols+extra<Cols;++extra)covered[value.id-1+extra]=true;}
    /* Out with what does not stay, before anything new is made. */
    for(int slot=0;slot<DECK_MAX_BUTTONS;++slot){
        const bool keep_key=slot<Slots&&K->keys[slot]&&has[slot]&&K->shown_plain[slot]&&plain_key(next[slot])&&same_shape(K->shown_key[slot],next[slot]);
        const bool keep_blank=slot<Slots&&K->blank[slot]&&!has[slot]&&!covered[slot];
        if(!keep_key&&!keep_blank&&(K->keys[slot]||K->blank[slot]))drop_key(slot);
    }
    for(int slot=0;slot<Slots;++slot){
        if(has[slot]){
            if(K->keys[slot])restyle_key(slot,next[slot]);
            else{create_key(slot,next[slot],Cols,KeyW,KeyH,Gap);K->shown_plain[slot]=plain_key(next[slot])&&K->glyph_label[slot]&&K->name_label[slot];}
            K->shown_key[slot]=next[slot];
        } else if(!covered[slot]&&!K->blank[slot]){
            /* Empty slots stay as a faint outline, so the deck keeps its shape without looking like keys. */
            auto *empty=K->blank[slot]=box(K->area,(slot%Cols)*(KeyW+Gap),(slot/Cols)*(KeyH+Gap),KeyW,KeyH,ks(20),Bg);
            lv_obj_set_style_bg_opa(empty,LV_OPA_TRANSP,0);lv_obj_set_style_border_width(empty,2,0);
            lv_obj_set_style_border_color(empty,lv_color_hex(default_tile(slot)==RailOn?0x253947:0x121A1E),0);
        }
    }
}
void build_keys_now() {
    /* Versions read before the copy: a change that lands during it bumps them again and is drawn next tick. */
    const uint32_t buttons_now=deck_model_buttons_version(),live_now=deck_model_live_version();
    if(button_version!=buttons_now)for(int id=0;id<=DECK_MAX_BUTTONS;++id)if(awaiting[id]){stale[id]=true;awaiting[id]=false;}
    image_missing=false;image_generation=deck_image_generation();
    confirm_stop();  /* a new page ends a confirm hold */
    EXT_RAM_BSS_ATTR static deck_button_t list[DECK_MAX_BUTTONS];int count=0;  /* static: 28 keys are too big for the LVGL task's stack */
    for(int n=0;n<deck_model_button_count()&&count<DECK_MAX_BUTTONS;++n)if(deck_model_get_button(n,&list[count]))++count;
    build_page(list,count);
    button_version=buttons_now;live_version=live_now;
}
/* A new page replaces a few hundred widgets. Each one created, styled and placed would mark its area for redraw and
 * walk its parents to see whether it shows: the page is marked once instead, as a whole. */
void shown_changed_now();
void build_keys() {
    lv_display_t *display=lv_obj_get_display(keys_area);
    lv_display_enable_invalidation(display,false);
    build_keys_now();
    lv_display_enable_invalidation(display,true);
    lv_obj_invalidate(keys_area);shown_changed_now();
}
/* An image that arrives for a key on show goes into that key alone. A rebuild of the grid for it redrew every key,
 * once per image, and dropped a touch in progress. */
void fill_images() {
    image_generation=deck_image_generation();image_missing=false;
    for(int slot=0;slot<DECK_MAX_BUTTONS;++slot){
        auto& wait=K->image_wait[slot];if(!wait.icon[0]||!K->keys[slot])continue;
        auto image=deck_image_get(wait.icon);
        if(!image){image_missing=true;continue;}
        wait.icon[0]='\0';
        if(K->glyph_label[slot]){lv_obj_delete(K->glyph_label[slot]);K->glyph_label[slot]=nullptr;}
        K->fast[slot].glyph_obj=nullptr;K->fast[slot].hid_glyph=false;
        auto& target=K->images[slot];target.image=image;target.widget=lv_image_create(K->keys[slot]);
        lv_obj_move_to_index(target.widget,0);  /* under the title and marks, where build_keys puts it */
        lv_obj_set_pos(target.widget,wait.cx-image->width/2,wait.cy-image->height/2);lv_obj_set_clickable(target.widget,false);
        image_frame(target);
        shown_changed_now();
    }
}
/* ---- Swipes: the page follows the finger ------------------------------------------------------------- */
/* The host sends the pages either side of the shown one ahead (AD_CFG_BEGIN -1 / +1). Each is built off the glass, on
 * the shelf, and drawn once into a picture; so is the shown page, whenever it is quiet. A sideways swipe then slides
 * the two pictures under the finger, which costs a copy per frame, not a page of widgets. When the swipe lands the
 * built page takes the place of the shown one with nothing drawn again (its picture is the same pixels), the page left
 * is kept as the one the other way, and only then is the host told. */
/* The board turns a picture for its turned stripes (bsp/esp-bsp.h); elsewhere (the native UI tests) it stays as it is. */
extern "C" __attribute__((weak)) bool bsp_display_picture_turn(lv_draw_buf_t *) {return false;}
extern "C" __attribute__((weak)) void bsp_display_picture_forget(const lv_draw_buf_t *) {}
extern "C" __attribute__((weak)) bool bsp_display_picture_begin(lv_draw_buf_t *) {return false;}
extern "C" __attribute__((weak)) void bsp_display_picture_put(lv_draw_buf_t *,const lv_draw_buf_t *,int32_t) {}
/* The board puts a swipe's frames together from the turned pictures itself, instead of LVGL drawing the slide. */
extern "C" __attribute__((weak)) bool bsp_display_glide(lv_obj_t *,const lv_area_t *,lv_color_t,lv_draw_buf_t *const *,const int32_t *) {return false;}
/* Full redraws walk the widgets once per tile: the board lets a tile skip the children it cannot touch. */
extern "C" __attribute__((weak)) void bsp_display_cull_children(lv_obj_t *) {}
extern "C" __attribute__((weak)) bool bsp_display_show_picture(lv_obj_t *,const lv_area_t *,lv_color_t,lv_draw_buf_t *,int32_t) {return false;}
struct Ahead {KeyPage *page=nullptr;uint32_t version=UINT32_MAX;int cols=0,rows=0;lv_draw_buf_t *picture=nullptr;};
Ahead ahead[2];  /* [0] the page before (step -1), [1] the page after (+1) */
lv_draw_buf_t *shown_picture=nullptr;
bool shown_stale=true;uint32_t shown_changed=0;
lv_obj_t *slide=nullptr;  /* over the keys during a swipe: the two pages' pictures, drawn by slide_draw */
struct Drag {lv_indev_t *indev=nullptr;lv_timer_t *timer=nullptr;int32_t press_x=0,dx=0,shown_step=0;
             int32_t past_x[4]{};uint32_t past_t[4]{};int samples=0;bool on=false,landing=false,landed=false;int land_step=0;} drag;
uint32_t ahead_generation=0;
int ahead_index(int step) {return step<0?0:1;}
int32_t page_pitch() {return lv_obj_get_width(keys_area)+sc(12);}
void drop_picture(lv_draw_buf_t *&picture) {
    if(!picture)return;
    bsp_display_picture_forget(picture);lv_image_cache_drop(picture);lv_draw_buf_destroy(picture);picture=nullptr;
}
/* The page's keys on the deck's background: the pixels the glass shows there. None if they would not be (another size). */
lv_draw_buf_t *picture_of(KeyPage *page) {
    lv_display_t *display=lv_obj_get_display(keys_area);
    lv_display_enable_invalidation(display,false);
    lv_obj_set_style_bg_opa(page->area,LV_OPA_COVER,0);
    lv_draw_buf_t *picture=lv_snapshot_take(page->area,LV_COLOR_FORMAT_RGB565);
    lv_obj_set_style_bg_opa(page->area,LV_OPA_TRANSP,0);
    lv_display_enable_invalidation(display,true);
    if(picture&&(static_cast<int32_t>(picture->header.w)!=lv_obj_get_width(page->area)||static_cast<int32_t>(picture->header.h)!=lv_obj_get_height(page->area))){
        lv_draw_buf_destroy(picture);picture=nullptr;}
    if(picture)bsp_display_picture_turn(picture);  /* drawn a column at a time on the turned stripes */
    return picture;
}
/* Anything drawn again over the keys makes the shown page's picture old, except while a finger is down: a key lit
 * under it goes dark again before a swipe takes the picture. What changes under a still finger marks it itself. */
void keys_invalidated(lv_event_t *event) {
    /* Another view drawn where the keys sit is no change to them (hidden, they are never marked: whatever changes them
       then says so itself, through shown_changed_now). */
    if(drag.on||!keys_area||view!=ViewKeys||drawer_open())return;
    const auto *area=static_cast<const lv_area_t*>(lv_event_get_param(event));
    lv_area_t keys;lv_obj_get_coords(keys_area,&keys);
    if(!area||area->x2<keys.x1||area->x1>keys.x2||area->y2<keys.y1||area->y1>keys.y2)return;
    for(auto *indev=lv_indev_get_next(nullptr);indev;indev=lv_indev_get_next(indev))
        if(lv_indev_get_type(indev)==LV_INDEV_TYPE_POINTER&&lv_indev_get_state(indev)==LV_INDEV_STATE_PRESSED)return;
    shown_stale=true;shown_changed=millis();
}
void shown_changed_now() {shown_stale=true;shown_changed=millis();}
bool touch_down() {
    for(auto *indev=lv_indev_get_next(nullptr);indev;indev=lv_indev_get_next(indev))
        if(lv_indev_get_type(indev)==LV_INDEV_TYPE_POINTER&&lv_indev_get_state(indev)==LV_INDEV_STATE_PRESSED)return true;
    return false;
}
/* One page kept ahead brought up to date, or the shown page's picture, per call: each is a page of work. */
void keep_ahead(bool keys_seen) {
    if(drag.on||touch_down())return;
    const deck_grid_t grid=deck_model_grid();
    for(int i=0;i<2;++i){
        auto& side=ahead[i];const int step=i?1:-1;
        const uint32_t version=deck_model_neighbour_version(step);  /* before the copy, as in build_keys */
        if(side.version==version&&side.cols==grid.cols&&side.rows==grid.rows)continue;
        EXT_RAM_BSS_ATTR static deck_button_t list[DECK_MAX_BUTTONS];
        const int count=deck_model_neighbour(step,list,DECK_MAX_BUTTONS,nullptr,0);
        side.version=version;side.cols=grid.cols;side.rows=grid.rows;drop_picture(side.picture);
        if(count<0)continue;  /* none that way, or not sent yet */
        lv_display_t *display=lv_obj_get_display(keys_area);
        KeyPage *shown=K;K=side.page;building_ahead=true;
        const float scale=key_scale;const bool large=key_large,up=title_up;const bool missing=image_missing;
        lv_display_enable_invalidation(display,false);
        build_page(list,count);
        lv_display_enable_invalidation(display,true);
        key_scale=scale;key_large=large;title_up=up;image_missing=missing;
        K=shown;building_ahead=false;
        side.picture=picture_of(side.page);
        return;
    }
    if(keys_seen&&(shown_stale||!shown_picture)&&millis()-shown_changed>=300){
        drop_picture(shown_picture);shown_picture=picture_of(K);shown_stale=!shown_picture;
    }
}
/* A page kept ahead that waits for an image the host has sent since is built again. */
void ahead_images_arrived() {
    for(auto& side:ahead)for(const auto& wait:side.page->image_wait)if(wait.icon[0]&&deck_image_get(wait.icon)){side.version=UINT32_MAX;break;}
}
/* Where the slide shows the two pictures for drag.dx: [0] the shown page, [1] the page that way (or none). */
void slide_layout(lv_draw_buf_t *pictures[2],int32_t at[2]) {
    lv_area_t box;lv_obj_get_coords(slide,&box);
    const int step=drag.dx<0?1:drag.dx>0?-1:0;
    pictures[0]=shown_picture;pictures[1]=step?ahead[ahead_index(step)].picture:nullptr;
    at[0]=box.x1+drag.dx;at[1]=box.x1+drag.dx+step*page_pitch();
}
void place_slide() {
    lv_obj_invalidate(slide);
    lv_area_t box;lv_obj_get_coords(slide,&box);
    lv_draw_buf_t *pictures[2];int32_t at[2];slide_layout(pictures,at);
    bsp_display_glide(slide,&box,lv_color_hex(Bg),pictures,at);
}
/* The slide covers the keys whole, so nothing under it is drawn: the pictures, and the background where they leave a gap. */
void slide_cover(lv_event_t *event) {
    lv_area_t box;lv_obj_get_coords(slide,&box);
    const lv_area_t *area=lv_event_get_cover_area(event);
    /* Set, not lv_event_set_cover_res(): that can only lower the answer, and the base said "not covered" (no background). */
    if(area->x1>=box.x1&&area->x2<=box.x2&&area->y1>=box.y1&&area->y2<=box.y2)
        static_cast<lv_cover_check_info_t*>(lv_event_get_param(event))->res=LV_COVER_RES_COVER;
}
void slide_draw(lv_event_t *event) {
    lv_layer_t *layer=lv_event_get_layer(event);
    lv_area_t box;lv_obj_get_coords(slide,&box);
    const int32_t width=lv_area_get_width(&box);
    lv_draw_buf_t *pictures[2];int32_t at[2];slide_layout(pictures,at);
    int32_t open_from=box.x1;  /* the background goes where no picture is, left to right */
    auto background=[&](int32_t x1,int32_t x2){
        if(x1>x2)return;
        lv_draw_rect_dsc_t fill;lv_draw_rect_dsc_init(&fill);fill.bg_color=lv_color_hex(Bg);fill.radius=0;
        const lv_area_t part={x1,box.y1,x2,box.y2};lv_draw_rect(layer,&fill,&part);
    };
    const int first=at[1]<at[0]&&pictures[1]?1:0;
    for(int n=0;n<2;++n){
        const int i=n?1-first:first;
        if(!pictures[i])continue;
        const lv_area_t place={at[i],box.y1,at[i]+width-1,box.y1+lv_area_get_height(&box)-1};
        background(open_from,LV_MIN(place.x1-1,box.x2));
        lv_draw_image_dsc_t image;lv_draw_image_dsc_init(&image);image.src=pictures[i];
        lv_draw_image(layer,&image,&place);
        open_from=LV_MAX(open_from,place.x2+1);
    }
    background(open_from,box.x2);
}
void end_drag(bool land,int step);
void slide_to(void *,int32_t x) {drag.dx=x;place_slide();}
/* The slide is at its end. Its last position is drawn from the pictures first (drag_tick waits for that frame): swapped
 * now, the page itself would be drawn for it, at many times the cost. */
void slide_done(lv_anim_t *anim) {
    drag.land_step=static_cast<int>(reinterpret_cast<intptr_t>(lv_anim_get_user_data(anim)));drag.landed=true;
}
void drag_tick(lv_timer_t *) {
    if(drag.on&&drag.landed&&lv_obj_get_display(keys_area)->inv_p==0){end_drag(drag.land_step!=0,drag.land_step);return;}
    if(!drag.on||drag.landing)return;
    lv_point_t point;lv_indev_get_point(drag.indev,&point);
    int32_t dx=point.x-drag.press_x;
    const int step=dx<0?1:dx>0?-1:0;
    if(step&&!ahead[ahead_index(step)].picture)dx/=4;  /* nothing that way: the page gives a little and comes back */
    const int i=drag.samples%4;drag.past_x[i]=point.x;drag.past_t[i]=millis();++drag.samples;
    if(lv_indev_get_state(drag.indev)==LV_INDEV_STATE_PRESSED){
        if(dx!=drag.dx){drag.dx=dx;place_slide();}
        return;
    }
    /* Let go: on to the next page past a quarter of the way, or on a flick; else back. */
    const int oldest=drag.samples>=4?drag.samples%4:0;
    const uint32_t dt=millis()-drag.past_t[oldest];
    const float speed=dt?static_cast<float>(point.x-drag.past_x[oldest])/dt:0.f;  /* px per ms, + to the right */
    const int32_t pitch=page_pitch();
    int land=0;
    if(step&&ahead[ahead_index(step)].picture&&(LV_ABS(drag.dx)>pitch/4||(speed*-step>0.4f&&LV_ABS(drag.dx)>sc(30))))land=step;
    const int32_t to=land?-land*pitch:0;
    drag.landing=true;
    const int32_t left=LV_ABS(to-drag.dx);
    lv_anim_t anim;lv_anim_init(&anim);lv_anim_set_var(&anim,&drag);lv_anim_set_values(&anim,drag.dx,to);
    lv_anim_set_duration(&anim,LV_CLAMP(90,static_cast<int32_t>(left*260/(pitch?pitch:1)),260));
    lv_anim_set_path_cb(&anim,lv_anim_path_ease_out);lv_anim_set_exec_cb(&anim,slide_to);
    lv_anim_set_user_data(&anim,reinterpret_cast<void*>(static_cast<intptr_t>(land)));
    lv_anim_set_completed_cb(&anim,slide_done);lv_anim_start(&anim);
}
/* Each frame, just after the touch is read for it (the display's VSYNC event, sent by the board's pacer): the slide
 * follows the finger in the same frame. On its own 5 ms timer alone a move could miss a frame and skip a scan. */
void drag_vsync(lv_event_t *) {if(drag.on)drag_tick(nullptr);}
/* A sideways swipe on the keys, one finger, a page to go to that way, built and drawn: the slide starts. */
bool start_drag(lv_indev_t *indev,int step) {
    if(drag.on||!ahead[ahead_index(step)].picture||!slide)return false;
    if(deck_model_locked()||!deck_model_host_linked(HostTimeoutMs)||deck_model_dimmed())return false;
    for(int slot=0;slot<DECK_MAX_BUTTONS;++slot)  /* the key the swipe started on is not pressed */
        if(K->keys[slot]&&lv_obj_has_state(K->keys[slot],LV_STATE_PRESSED))lv_obj_send_event(K->keys[slot],LV_EVENT_PRESS_LOST,indev);
    if(shown_stale||!shown_picture){drop_picture(shown_picture);shown_picture=picture_of(K);shown_stale=!shown_picture;}
    if(!shown_picture)return false;
    lv_display_t *display=lv_obj_get_display(keys_area);
    /* The picture in the page's place shows the same pixels: nothing to draw until it moves. */
    lv_display_enable_invalidation(display,false);
    lv_obj_set_height(slide,moving_height());
    lv_obj_set_hidden(slide,false);
    lv_obj_update_layout(slide);
    lv_display_enable_invalidation(display,true);
    drag=Drag{};drag.on=true;drag.indev=indev;
    drag.press_x=touch_x;  /* the swipe is seen some way in: the page is that far along at once, under the finger */
    drag.timer=lv_timer_create(drag_tick,5,nullptr);
    drag_tick(nullptr);
    return true;
}
void end_drag(bool land,int step) {
    lv_display_t *display=lv_obj_get_display(keys_area);
    if(drag.timer)lv_timer_delete(drag.timer);
    bsp_display_glide(nullptr,nullptr,lv_color_hex(Bg),nullptr,nullptr);  /* before any picture goes */
    deck_taken_t taken{};taken.buttons_version=button_version;taken.live_version=live_version;
    const bool took=land&&deck_model_take_neighbour(step,ahead[ahead_index(step)].version,&taken);
    lv_display_enable_invalidation(display,false);
    if(took){
        /* The page kept ahead takes the shown page's place; the one left waits on the shelf as the page the other way. */
        auto& coming=ahead[ahead_index(step)];auto& behind=ahead[ahead_index(-step)];
        KeyPage *left=K,*spare=behind.page;lv_draw_buf_t *left_picture=shown_picture;
        lv_obj_set_parent(coming.page->area,keys_area);lv_obj_move_to_index(coming.page->area,0);lv_obj_set_parent(left->area,shelf);
        lv_obj_set_hidden(left->area,false);
        K=coming.page;shown_picture=coming.picture;coming.picture=nullptr;shown_stale=!shown_picture;
        drop_picture(behind.picture);
        /* Changed while the finger was down (rebuilds wait for the swipe): built again from the model, not kept. */
        behind.page=left;behind.picture=left_picture;behind.version=taken.left_current?taken.behind_version:UINT32_MAX;
        coming.page=spare;coming.version=UINT32_MAX;
        for(int id=0;id<=DECK_MAX_BUTTONS;++id)if(awaiting[id]){stale[id]=true;awaiting[id]=false;}
        button_version=taken.buttons_version;live_version=taken.live_version;
        image_missing=true;image_generation=deck_image_generation()-1;  /* an image that came while it waited */
    }
    lv_obj_set_hidden(K->area,false);
    lv_obj_set_hidden(slide,true);
    /* Placed in its new parent now: done when the screen is next drawn, the move would mark the whole page for drawing. */
    lv_obj_update_layout(keys_area);lv_obj_update_layout(shelf);
    lv_display_enable_invalidation(display,true);
    for(auto& image:K->images)if(image.widget&&image.image&&image.image->frames.size()>1)lv_obj_invalidate(image.widget);  /* moved on meanwhile */
    if(took&&moving_height()<H-2*Top-HeadH){
        /* Live values or a legacy page may have different keys below the slide. */
        lv_area_t bottom;lv_obj_get_coords(keys_area,&bottom);bottom.y1+=moving_height();
        lv_obj_invalidate_area(keys_area,&bottom);
    }
    if(!took&&land){lv_obj_invalidate(keys_area);send_nav("page",step);}  /* it changed meanwhile: the host draws it */
    else if(took)send_nav("page",step);
    drag=Drag{};
}
/* Labels, colors and gauge values change in place: a rebuild would drop a touch in progress. */
void update_live() {
    const uint32_t version=deck_model_live_version();  /* before the copy, as in build_keys */
    for(int n=0;n<deck_model_button_count();++n){deck_button_t item{};
        if(!deck_model_get_button(n,&item)||item.id<1||item.id>DECK_MAX_BUTTONS||!K->keys[item.id-1])continue;
        const int slot=item.id-1;
        if(K->value_label[slot]){
            if(strcmp(lv_label_get_text(K->value_label[slot]),item.gauge_text))gauge_value(K->value_label[slot],item.gauge_text);
            set_color(K->value_label[slot],LV_STYLE_TEXT_COLOR,item.color);
        }
        if(K->glyph_label[slot])set_color(K->glyph_label[slot],LV_STYLE_TEXT_COLOR,item.color);
        if(K->name_label[slot]&&strcmp(lv_label_get_text(K->name_label[slot]),item.label))lv_label_set_text(K->name_label[slot],item.label);
        if(K->fast[slot].glyph_obj||K->fast[slot].name_obj)sync_fast_key(slot);
        if(K->sub_label[slot]&&strcmp(lv_label_get_text(K->sub_label[slot]),item.sub))lv_label_set_text(K->sub_label[slot],item.sub);
        /* Color is not structural (deck_model same_structure), so the gauges recolor here too. */
        if(K->bar_fill[slot]){lv_obj_set_width(K->bar_fill[slot],K->bar_width[slot]*item.progress/100);set_color(K->bar_fill[slot],LV_STYLE_BG_COLOR,item.color);}
        if(K->ring_arc[slot]){lv_arc_set_value(K->ring_arc[slot],K->gauge[slot]?item.gauge_percent:item.progress);set_color(K->ring_arc[slot],LV_STYLE_ARC_COLOR,item.color,LV_PART_INDICATOR);}}
    live_version=version;shown_changed_now();
}
/* ASCII only: UTF-8 multi-byte sequences are copied untouched. */
void title_case(const char *in,char *out,size_t size) {
    bool word_start=true;size_t n=0;
    for(;*in&&n+1<size;++in,++n) {
        const char c=*in;
        out[n]=word_start&&c>='a'&&c<='z'?static_cast<char>(c-32):c;
        word_start=c==' '||c=='-'||c=='_'||c=='/';
    }
    out[n]='\0';
}
/* The chip on the right of the keys' header: the profile while the PC answers, else that the PC is not connected. */
void refresh_chip() {
    if(!profile_chip)return;
    const bool linked=link_subject&&lv_subject_get_int(link_subject)==1;
    const char *text=linked?profile_text:"PC offline";
    lv_obj_set_hidden(profile_chip,!text[0]);
    if(strcmp(lv_label_get_text(profile_label),text))lv_label_set_text(profile_label,text);
    set_color(profile_label,LV_STYLE_TEXT_COLOR,linked?Soft:Amber);set_color(profile_dot,LV_STYLE_BG_COLOR,linked?Accent:Amber);
}
void update_context() {
    const auto context=deck_model_context();
    char name[64];
    char was[sizeof(profile_text)];snprintf(was,sizeof(was),"%s",profile_text);
    const bool arrived=toast_for&&(toast_for<0||context.profile_no==toast_for);  /* -1: a host that gave no number */
    title_case(context.page,name,sizeof(name));title_case(context.profile,profile_text,sizeof(profile_text));
    if(strcmp(lv_label_get_text(page_label),name))lv_label_set_text(page_label,name);
    lv_obj_set_hidden(back_button,!context.can_go_back);
    lv_obj_set_x(page_label,Pad+(context.can_go_back?BackW+sc(12):0));  /* the title moves over for the Back button */
    refresh_chip();context_version=deck_model_context_version();
    update_dots(context);
    if(arrived&&strcmp(was,profile_text)){toast_for=0;show_profile_toast(profile_text);}
    refresh_rail();
}

/* ---- T3 Code ------------------------------------------------------------------------------------- */
/* T3 Code's threads (host/t3_link.py): one lane each, those waiting for you first. A tap opens the thread: its latest
 * message on the left, drawn once into an image that scrolls under the finger, its question or quick replies on the
 * right. The panel sends {"type":"t3","do":"open|close|answer|reply|stop","id":...}; the host does the rest. */
deck_t3_lane_t t3_shown[DECK_T3_MAX]{};  /* what each lane drew: a tap opens that thread, not whichever sits there now */
lv_obj_t *t3_name_label[DECK_T3_MAX]{},*t3_text_label[DECK_T3_MAX]{},*t3_at_label[DECK_T3_MAX]{};int t3_count=-1;
#if __has_include("bsp/label_run.h")
/* Layout changes only on the UI thread, between frames. Both draw workers can read it. */
EXT_RAM_BSS_ATTR bsp_text_row_t t3_layout[DECK_T3_MAX];
#endif
struct FastT3Label {
    lv_obj_t *obj=nullptr;
    const lv_font_t *font=nullptr;
    lv_color_t color{};
    lv_text_align_t align=LV_TEXT_ALIGN_LEFT;
    bool draw=false,hid=false;
    char fitted[200]{};  /* the text, cut to one line with an ellipsis when it is wider than the label */
};
struct FastT3Lane {FastT3Label item[6]{};};  /* name, line, state word, time, Settle and Snooze icons */
FastT3Lane t3_fast[DECK_T3_MAX]{};
/* Text as drawn on one line `w` wide: wider than that, it is cut here, once, to whole characters and an ellipsis;
 * the fast draw then covers long titles too, instead of LVGL's dot mode laying the label out on every frame. False when it
 * does not fit even so. */
bool fit_text(const char *txt,int32_t w,const lv_font_t *font,char *fitted,size_t size,const char *dots) {
    const int32_t h=lv_font_get_line_height(font);
    const size_t all=strlen(txt);
    lv_point_t sz;lv_text_get_size(&sz,txt,font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    if(sz.x<=w&&all<size-4){snprintf(fitted,size,"%s",txt);return sz.y<=h;}
    auto cut=[&](size_t keep){
        while(keep>0&&(static_cast<uint8_t>(txt[keep])&0xC0)==0x80)--keep;  /* never half a character */
        while(keep>0&&txt[keep-1]==' ')--keep;
        snprintf(fitted,size,"%.*s%s",static_cast<int>(keep),txt,dots);
        lv_text_get_size(&sz,fitted,font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        return sz.x<=w;
    };
    size_t fits=0,over=LV_MIN(all,size-4)+1;  /* halved: measuring the text once a letter took too long for a frame */
    while(over-fits>1){const size_t middle=(fits+over)/2;if(cut(middle))fits=middle;else over=middle;}
    cut(fits);
    return sz.x<=w&&sz.y<=h;
}
void sync_fast_t3_item(int row,int slot,lv_obj_t *obj,lv_text_align_t align) {
    auto& fl=t3_fast[row].item[slot];
    fl.obj=obj;fl.align=align;fl.draw=false;fl.hid=false;
    if(!obj)return;
    fl.font=lv_obj_get_style_text_font(obj,LV_PART_MAIN);
    fl.color=lv_obj_get_style_text_color(obj,LV_PART_MAIN);
    const char *txt=lv_label_get_text(obj);
    if(!lv_obj_is_hidden(obj)&&txt&&txt[0]){
        fl.draw=fit_text(txt,lv_obj_get_style_width(obj,LV_PART_MAIN),fl.font,fl.fitted,sizeof(fl.fitted),"\xE2\x80\xA6");
#if __has_include("bsp/label_run.h")
        if(fl.draw){
            lv_draw_label_dsc_t dsc;lv_draw_label_dsc_init(&dsc);
            dsc.align=fl.align;dsc.color=fl.color;dsc.font=fl.font;dsc.text=fl.fitted;
            bsp_prepare_label_run(&t3_layout[row].labels[slot],&dsc,lv_obj_get_style_width(obj,LV_PART_MAIN),lv_obj_get_style_height(obj,LV_PART_MAIN));
        }
#endif
    }
}
void fast_t3_draw(lv_event_t *event) {
    auto *lane=static_cast<FastT3Lane*>(lv_event_get_user_data(event));
    if(!lane)return;
    if(lv_event_get_code(event)==LV_EVENT_DRAW_POST_END){
        for(auto& fl:lane->item)if(fl.hid&&fl.obj){fl.obj->hidden=0;fl.hid=false;}
        return;
    }
    lv_obj_t *button=lv_event_get_current_target_obj(event);
    lv_layer_t *layer=lv_event_get_layer(event);
    lv_area_t clip;
    if(!layer||layer->opa<=LV_OPA_MIN||!lv_area_intersect(&clip,&layer->_clip_area,&button->coords))return;
    const lv_area_t saved_clip=layer->_clip_area;
    layer->_clip_area=clip;
    lv_draw_label_dsc_t dsc;lv_draw_label_dsc_init(&dsc);dsc.text_local=0;
    for(auto& fl:lane->item){
        if(!fl.draw||!fl.obj||fl.obj->hidden)continue;
        if(lv_area_is_on(&clip,&fl.obj->coords)){
            dsc.align=fl.align;dsc.color=fl.color;dsc.font=fl.font;dsc.text=fl.fitted;
            lv_draw_label(layer,&dsc,&fl.obj->coords);
        }
        fl.obj->hidden=1;fl.hid=true;
    }
    layer->_clip_area=saved_clip;
}
char t3_problem_shown[96]="";bool t3_auth_shown=false;
void set_text(lv_obj_t *shown,const char *text) {if(shown&&strcmp(lv_label_get_text(shown),text))lv_label_set_text(shown,text);}
uint32_t t3_color(uint8_t state) {
    switch(state){case DECK_T3_WAITING:return Amber;case DECK_T3_WORKING:return Cyan;case DECK_T3_DONE:return Accent;case DECK_T3_FAILED:return Red;default:return Muted;}
}
const char *t3_word(uint8_t state) {
    switch(state){case DECK_T3_WAITING:return "Waiting for you";case DECK_T3_WORKING:return "Working";case DECK_T3_DONE:return "Done";
        case DECK_T3_FAILED:return "Failed";case DECK_T3_STOPPED:return "Stopped";default:return "Idle";}
}
/* The lane's second line: the project, then what the thread is doing (or its state when the host sent no words). */
void t3_lane_line(const deck_t3_lane_t& lane,char *out,size_t size) {
    const char *words=lane.text[0]?lane.text:lane.state==DECK_T3_WORKING?"Working":lane.state==DECK_T3_WAITING?"Has a question for you":"";
    snprintf(out,size,"%s%s%s",lane.project,lane.project[0]&&words[0]?"  \xC2\xB7  ":"",words);
}
void update_rail_dot() {
    deck_t3_lane_t list[DECK_T3_MAX];bool waiting=false;
    const int count=deck_model_t3(list,DECK_T3_MAX);
    for(int i=0;i<count;++i)waiting=waiting||list[i].state==DECK_T3_WAITING;
    if(rail_dot)lv_obj_set_hidden(rail_dot,unread_t3||!waiting||view==ViewT3||rail_t3<0);
}
/* The same lanes with new words (a working thread's line changes every few seconds): only those labels change.
 * A rebuild would redraw the whole list each time and drop a tap in progress. */
bool update_t3(const deck_t3_lane_t *list,int count,const char *problem,bool auth) {
    if(t3_dirty||count!=t3_count||strcmp(problem,t3_problem_shown)||auth!=t3_auth_shown)return false;
    for(int i=0;i<count;++i)if(strcmp(t3_shown[i].id,list[i].id)||t3_shown[i].state!=list[i].state)return false;
    for(int i=0;i<count;++i){
        auto& old=t3_shown[i];
        auto update_line=[i](int slot,lv_obj_t *label,const char *text){
            set_text(label,text);
            sync_fast_t3_item(i,slot,label,t3_fast[i].item[slot].align);
        };
        if(strcmp(old.name,list[i].name))update_line(0,t3_name_label[i],list[i].name);
        if(strcmp(old.project,list[i].project)||strcmp(old.text,list[i].text)){
            char line[sizeof(list[i].project)+sizeof(list[i].text)+8];t3_lane_line(list[i],line,sizeof(line));
            update_line(1,t3_text_label[i],line);
        }
        if(strcmp(old.at,list[i].at))update_line(3,t3_at_label[i],list[i].at);
        old=list[i];
    }
    return true;
}
void open_t3(const deck_t3_lane_t& lane);
/* Settle and Snooze on each row, as in T3 Code's sidebar. The host passes them to T3 (t3_thread_organize); the
 * thread then leaves the list at the next update. Snooze first asks how long, in a small card over the list. */
constexpr int T3RowSettle=1,T3RowSnooze=2;
lv_obj_t *t3_snooze_card=nullptr;int t3_snooze_lane=-1;
const char *const T3SnoozeKeys[3]={"1h","3h","morning"};
const char *const T3SnoozeWords[3]={"1 hour","3 hours","Tomorrow, 9:00"};
lv_obj_t *t3_row_object(int index);
void t3_row_line(const char *what,const char *id,const char *rest) {
    char line[112];snprintf(line,sizeof(line),"{\"type\":\"t3\",\"do\":\"%s\",\"id\":\"%s\"%s}",what,id,rest);deck_model_queue_line(line);
}
void t3_close_snooze() {if(t3_snooze_card){lv_obj_delete(t3_snooze_card);t3_snooze_card=nullptr;}t3_snooze_lane=-1;}
void t3_put_away(int index,const char *what,const char *rest) {
    /* The row fades until the host's next list drops it; a host that refuses brings it back with a notice. */
    t3_row_line(what,t3_shown[index].id,rest);
    if(auto *row=t3_row_object(index)){lv_obj_set_style_opa(row,LV_OPA_40,0);lv_obj_remove_flag(row,LV_OBJ_FLAG_CLICKABLE);}
}
void t3_snooze_pressed(lv_event_t *event) {
    const int choice=static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const int index=t3_snooze_lane;t3_close_snooze();
    if(choice<0||choice>=3||index<0||index>=t3_count||deck_model_locked()||!deck_model_host_linked(HostTimeoutMs))return;
    char rest[24];snprintf(rest,sizeof(rest),",\"for\":\"%s\"",T3SnoozeKeys[choice]);t3_put_away(index,"snooze",rest);
}
void t3_open_snooze(int index) {
    t3_close_snooze();t3_snooze_lane=index;
    const int W=sc(330),ButtonH=sc(58),Gap=sc(10),H=sc(56)+4*(ButtonH+Gap)+sc(8);
    auto *card=t3_snooze_card=box(t3_area,ContentW-W-sc(12),LV_CLAMP(0,index*(LaneH+sc(10))+LaneH/2-H/2,lv_obj_get_height(t3_area)-H),W,H,sc(18),RailBg);
    lv_obj_set_style_border_width(card,2,0);lv_obj_set_style_border_color(card,lv_color_hex(Line),0);
    lv_obj_add_flag(card,LV_OBJ_FLAG_CLICKABLE);  /* a tap on the card's edge is not a tap on the row under it */
    label(card,"Snooze until",sc(18),sc(16),W-sc(36),fit(&fq_font_dejavu_bold_20),Muted);
    for(int i=0;i<4;++i){
        auto *button=lv_button_create(card);flat(button,i<3?Card:RailBg);
        lv_obj_set_pos(button,sc(14),sc(56)+i*(ButtonH+Gap));lv_obj_set_size(button,W-sc(28),ButtonH);lv_obj_set_style_radius(button,sc(14),0);
        lv_obj_set_style_border_width(button,i<3?2:0,0);lv_obj_set_style_border_color(button,lv_color_hex(Line),0);
        lv_obj_set_style_bg_color(button,lv_color_hex(RailOn),LV_STATE_PRESSED);
        auto *caption=label(button,i<3?T3SnoozeWords[i]:"Cancel",0,0,W-sc(28),fit(&fq_font_dejavu_bold_20),i<3?Text:Muted);
        lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(caption);lv_obj_set_clickable(caption,false);
        lv_obj_add_event_cb(button,t3_snooze_pressed,LV_EVENT_CLICKED,reinterpret_cast<void*>(static_cast<intptr_t>(i<3?i:-1)));
    }
}
void t3_row_action(int index,int action) {
    if(index<0||index>=t3_count||deck_model_locked()||!deck_model_host_linked(HostTimeoutMs))return;
    if(action==T3RowSettle){t3_close_snooze();t3_put_away(index,"settle","");}
    else if(action==T3RowSnooze){if(t3_snooze_lane==index)t3_close_snooze();else t3_open_snooze(index);}
}
lv_obj_t *t3_rows[DECK_T3_MAX]{};
constexpr int T3ActW=72;
int t3_action_x(int a) {return ContentW-sc(16)-(2-a)*sc(T3ActW)-(1-a)*sc(12);}  /* a row's Settle (0) and Snooze (1) */
lv_obj_t *t3_row_object(int index) {return index>=0&&index<DECK_T3_MAX?t3_rows[index]:nullptr;}
void t3_lane_pressed(lv_event_t *event) {
    const int index=slot_of(event);
    if(index<0||index>=t3_count||deck_model_locked())return;
    lv_point_t point{};if(lv_indev_t *indev=lv_indev_active())lv_indev_get_point(indev,&point);
    lv_area_t row;lv_obj_get_coords(t3_rows[index],&row);
    const int local=point.x-row.x1;  /* Settle and Snooze take a little more than their icons' width */
    for(int a=0;a<2;++a)if(local>=t3_action_x(a)-sc(6)&&local<t3_action_x(a)+sc(T3ActW)+sc(6)){t3_row_action(index,a==0?T3RowSettle:T3RowSnooze);return;}
    t3_close_snooze();
    open_t3(t3_shown[index]);
}
bool t3_history=false;
void t3_history_control(const char *title,int x,int y,int width,int action) {
    auto *button=lv_button_create(t3_area);flat(button,RailOn);
    lv_obj_set_pos(button,x,y);lv_obj_set_size(button,width,sc(48));
    lv_obj_set_style_radius(button,sc(12),0);
    auto *caption=label(button,title,0,0,width,fit(&fq_font_dejavu_bold_20),Text);
    lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_center(caption);lv_obj_set_clickable(caption,false);
    lv_obj_add_event_cb(button,[](lv_event_t *e){
        if(deck_model_locked())return;
        const int action=slot_of(e);
        if(action<DECK_T3_MAX){
            if(action>=0&&action<t3_count)t3_row_line("restore",t3_shown[action].id,"");
            return;
        }
        if(action==10||action==11){t3_history=action==10;t3_dirty=true;}
        if(action!=11)t3_row_line(action==10?"settled":action==12?"newer":"older","","");
    },LV_EVENT_CLICKED,slot_data(action));
}
void build_history() {
    bool prev=false,more=false;
    t3_count=deck_model_t3_history(t3_shown,&prev,&more);
    t3_close_snooze();lv_obj_clean(t3_area);memset(t3_rows,0,sizeof(t3_rows));
    memset(t3_name_label,0,sizeof(t3_name_label));memset(t3_text_label,0,sizeof(t3_text_label));memset(t3_at_label,0,sizeof(t3_at_label));
    for(auto& f:t3_fast)for(auto& item:f.item){item.obj=nullptr;item.draw=item.hid=false;}
    const int w=sc(160);
    for(int i=0;i<t3_count;++i){
        const int y=i*(LaneH+sc(10));
        const auto& lane=t3_shown[i];
        label(t3_area,lane.name,0,y,ContentW-w-sc(12),fit(&fq_font_dejavu_bold_24),Text);
        label(t3_area,lane.project,0,y+sc(29),ContentW-w-sc(12),fit(&fq_font_dejavu_20),Muted);
        t3_history_control("Restore",ContentW-w,y,w,i);
    }
    const int bottom=H-Top-HeadH-sc(50);
    t3_history_control("Back",0,bottom,w,11);
    if(prev)t3_history_control("Newer",ContentW-2*w-sc(10),bottom,w,12);
    if(more)t3_history_control("Older",ContentW-w,bottom,w,13);
    set_text(t3_summary,t3_count?"Settled threads":"No settled threads");
    set_color(t3_summary,LV_STYLE_TEXT_COLOR,Muted);
}
#if __has_include("bsp/label_run.h")
/* Tiles can span several rows. Only replace the widget walk if every visible row can
 * be drawn directly, leaving the widgets in place for input and non-standard states. */
struct FastRows {
    lv_obj_t *area;           /* holds the rows, `pitch` apart from its top */
    int count,pitch,bottom;   /* `bottom`: from here on (screen y) something else is drawn */
    bsp_text_row_t *layout;
    lv_obj_t *(*row)(int i);  /* its widget, up to date in `layout`; none when it must be drawn by LVGL */
    lv_obj_t *(*ring)(int i); /* the widget whose border goes over the row, or none */
};
bool fast_rows_skipped(lv_event_t *event,lv_obj_t *area,bool &skipped) {
    if(lv_event_get_code(event)!=LV_EVENT_DRAW_POST_END)return false;
    if(skipped){area->hidden=0;skipped=false;}
    return true;
}
void draw_fast_rows(lv_event_t *event,const FastRows &list,bool &skipped) {
    const int top=list.area->coords.y1;
    if(lv_event_get_code(event)==LV_EVENT_COVER_CHECK){
        if(lv_event_get_cover_area(event)->y1>=top)
            static_cast<lv_cover_check_info_t*>(lv_event_get_param(event))->res=LV_COVER_RES_COVER;
        return;
    }
    auto *layer=lv_event_get_layer(event);
    const lv_area_t clip=layer->_clip_area;
    if(clip.y1<top)return;
    const int first=(clip.y1-top)/list.pitch,last=LV_MIN(list.count-1,(clip.y2-top)/list.pitch);
    bool ready=first<=last&&clip.y2<list.bottom&&!list.area->hidden&&
               lv_obj_get_style_opa(list.area,LV_PART_MAIN)==LV_OPA_COVER;
    for(int i=first;ready&&i<=last;++i){
        const lv_obj_t *row=list.row(i);
        ready=row&&!row->hidden&&lv_obj_get_state(row)==LV_STATE_DEFAULT&&lv_obj_get_style_opa(row,LV_PART_MAIN)==LV_OPA_COVER;
    }
    if(ready){
        for(int i=first;i<=last;++i){
            layer->_clip_area.y1=LV_MAX(clip.y1,top+i*list.pitch);
            layer->_clip_area.y2=i==last?clip.y2:top+(i+1)*list.pitch-1;
            if(!bsp_draw_text_row(layer,&list.layout[i],lv_color_hex(Bg))){ready=false;break;}
            if(const lv_obj_t *ring=list.ring(i);ring&&lv_area_is_on(&layer->_clip_area,&ring->coords)){
                lv_draw_border_dsc_t line;lv_draw_border_dsc_init(&line);
                line.color=lv_obj_get_style_border_color(ring,LV_PART_MAIN);line.width=lv_obj_get_style_border_width(ring,LV_PART_MAIN);
                line.radius=lv_obj_get_style_radius(ring,LV_PART_MAIN);
                lv_draw_border(layer,&line,&ring->coords);
            }
        }
        layer->_clip_area=clip;
        if(ready){list.area->hidden=1;skipped=true;return;}
    }
    /* We claimed coverage, so supply the normal background before LVGL visits the children. */
    lv_draw_fill_dsc_t fill;lv_draw_fill_dsc_init(&fill);fill.color=lv_color_hex(Bg);
    lv_draw_fill(layer,&fill,&clip);
}
lv_obj_t *t3_fast_row(int i) {
    auto *button=t3_rows[i];auto& row=t3_layout[i];
    if(!button)return nullptr;
    for(int j=0;j<6;++j)if(!t3_fast[i].item[j].draw||!t3_fast[i].item[j].obj||row.labels[j].count<0)return nullptr;
    /* Layout is stable for the whole refresh, including all tiles of this row. LVGL draws a bordered card's fill a
     * pixel smaller, under the border. */
    lv_area_t card=button->coords;
    if(t3_shown[i].state==DECK_T3_WAITING)lv_area_increase(&card,-1,-1);
    if(!lv_area_is_equal(&row.card,&card)){
        row.card=card;
        row.dot=lv_obj_get_child(button,0)->coords;
        for(int j=0;j<6;++j)row.labels[j].box=t3_fast[i].item[j].obj->coords;
    }
    return button;
}
lv_obj_t *t3_fast_ring(int i) {return t3_shown[i].state==DECK_T3_WAITING?t3_rows[i]:nullptr;}
bool t3_area_skipped=false;
void t3_draw_list(lv_event_t *event) {
    if(fast_rows_skipped(event,t3_area,t3_area_skipped)||t3_count<=0||t3_history||t3_dirty||t3_snooze_card)return;
    draw_fast_rows(event,{t3_area,t3_count,LaneH+sc(10),t3_area->coords.y1+H-Top-HeadH-sc(50),t3_layout,t3_fast_row,t3_fast_ring},t3_area_skipped);
}
#endif
void build_t3() {
    if(t3_history){
        t3_version=deck_model_t3_version();
        build_history();t3_dirty=false;
        return;
    }
    const uint32_t version=deck_model_t3_version();  /* before the copy, as in build_keys */
    deck_t3_lane_t list[DECK_T3_MAX];const int count=deck_model_t3(list,DECK_T3_MAX);
    char problem[sizeof(t3_problem_shown)];bool auth=false;deck_model_t3_problem(problem,sizeof(problem),&auth);
    int waiting=0;for(int i=0;i<count;++i)waiting+=list[i].state==DECK_T3_WAITING;
    bool rebuilt=false;
    if(!update_t3(list,count,problem,auth)){
        marks_off(t3_area);  /* marked once, as a page of keys */
        t3_snooze_card=nullptr;t3_snooze_lane=-1;memset(t3_rows,0,sizeof(t3_rows));  /* lv_obj_clean deletes them */
        lv_obj_clean(t3_area);t3_count=count;snprintf(t3_problem_shown,sizeof(t3_problem_shown),"%s",problem);t3_auth_shown=auth;
        memset(t3_name_label,0,sizeof(t3_name_label));memset(t3_text_label,0,sizeof(t3_text_label));memset(t3_at_label,0,sizeof(t3_at_label));
        for(auto& f:t3_fast)f=FastT3Lane{};
        const int Gap=sc(10),RightW=sc(190),TextX=sc(48),ActW=sc(T3ActW),ActsW=2*ActW+sc(12)+sc(16),TextW=ContentW-TextX-RightW-ActsW-sc(20);
        for(int i=0;i<count;++i){
            const auto& lane=t3_shown[i]=list[i];const uint32_t color=t3_color(lane.state);
            auto *button=t3_rows[i]=lv_button_create(t3_area);flat(button,Card);lv_obj_set_pos(button,0,i*(LaneH+Gap));lv_obj_set_size(button,ContentW,LaneH);
            bsp_display_cull_children(button);
            lv_obj_set_style_radius(button,sc(18),0);lv_obj_set_style_bg_color(button,lv_color_hex(RailOn),LV_STATE_PRESSED);
            if(lane.state==DECK_T3_WAITING){lv_obj_set_style_border_width(button,2,0);lv_obj_set_style_border_color(button,lv_color_hex(Amber),0);}
            lv_obj_add_event_cb(button,t3_lane_pressed,LV_EVENT_CLICKED,slot_data(i));
            const lv_font_t *name_font=fit(&fq_font_dejavu_bold_24),*line_font=fit(&fq_font_dejavu_20);
            const int name_h=lv_font_get_line_height(name_font),line_h=lv_font_get_line_height(line_font),top=(LaneH-name_h-sc(6)-line_h)/2;
            box(button,sc(20),top+name_h/2-sc(7),sc(14),sc(14),sc(7),color);  /* the state's dot, on the name's line */
            t3_name_label[i]=label(button,lane.name,TextX,top,TextW,name_font,lane.state==DECK_T3_IDLE||lane.state==DECK_T3_STOPPED?Soft:Text);
            char line[sizeof(lane.project)+sizeof(lane.text)+8];t3_lane_line(lane,line,sizeof(line));
            t3_text_label[i]=label(button,line,TextX,top+name_h+sc(6),TextW,line_font,Muted);
            auto *word=label(button,t3_word(lane.state),ContentW-RightW-ActsW-sc(20),top,RightW,fit(&fq_font_dejavu_bold_20),color);
            lv_obj_set_style_text_align(word,LV_TEXT_ALIGN_RIGHT,0);lv_obj_set_y(word,top+ascent(t3_name_label[i])-ascent(word));
            t3_at_label[i]=label(button,lane.at,ContentW-RightW-ActsW-sc(20),top+name_h+sc(6),RightW,line_font,Dim);
            /* Settle (a tick) and Snooze (a clock) at the row's right end, each a finger wide. They are icons drawn
             * with the row, not buttons of their own: t3_lane_pressed tells them apart by where the finger lifted. */
            lv_obj_t *icons[2];
            for(int a=0;a<2;++a)icons[a]=glyph(button,a==0?"lc:e06c":"lc:e087",t3_action_x(a)+ActW/2,LaneH/2,sc(30),Soft);
            for(auto *child:{t3_name_label[i],t3_text_label[i],word,t3_at_label[i]})lv_obj_set_clickable(child,false);
#if __has_include("bsp/label_run.h")
            auto& row=t3_layout[i];
            row.card={};
            row.card_color=lv_color_hex(Card);row.dot_color=lv_color_hex(color);
            row.radius=sc(18)-(lane.state==DECK_T3_WAITING);row.dot_radius=sc(7);
#endif
            sync_fast_t3_item(i,4,icons[0],LV_TEXT_ALIGN_CENTER);
            sync_fast_t3_item(i,5,icons[1],LV_TEXT_ALIGN_CENTER);
            sync_fast_t3_item(i,0,t3_name_label[i],LV_TEXT_ALIGN_LEFT);
            sync_fast_t3_item(i,1,t3_text_label[i],LV_TEXT_ALIGN_LEFT);
            sync_fast_t3_item(i,2,word,LV_TEXT_ALIGN_RIGHT);
            sync_fast_t3_item(i,3,t3_at_label[i],LV_TEXT_ALIGN_RIGHT);
            lv_obj_add_event_cb(button,fast_t3_draw,LV_EVENT_DRAW_MAIN,&t3_fast[i]);
            lv_obj_add_event_cb(button,fast_t3_draw,LV_EVENT_DRAW_POST_END,&t3_fast[i]);
        }
        t3_history_control("Settled threads",0,H-Top-HeadH-sc(50),sc(220),10);
        if(!count){
            glyph(t3_area,ViewIcons[ViewT3],ContentW/2,sc(150),sc(72),problem[0]?Amber:Line);
            const char *title=auth?"Sign in to T3 Code":problem[0]?"T3 Code is not answering":"No active threads";
            const char *hint=auth?"Approve Tessera in T3 Code from the Tessera app on the PC":problem[0]?problem
                                 :"Threads that work, wait for you or finished in the last few hours show here";
            auto *empty=label(t3_area,title,0,sc(210),ContentW,fit(&fq_font_dejavu_bold_24),problem[0]?Amber:Muted);lv_obj_set_style_text_align(empty,LV_TEXT_ALIGN_CENTER,0);
            auto *more=label(t3_area,hint,0,sc(252),ContentW,fit(&fq_font_dejavu_20),Dim);lv_obj_set_style_text_align(more,LV_TEXT_ALIGN_CENTER,0);
        }
        rebuilt=true;  /* marked below, with the summary */
    }
    char summary[48];
    if(problem[0])snprintf(summary,sizeof(summary),"%s",auth?"Sign-in needed":"T3 Code not answering");
    else if(waiting>1)snprintf(summary,sizeof(summary),"%d need you",waiting);
    else snprintf(summary,sizeof(summary),"%s",waiting?"One needs you":count?"Nobody is waiting":"");
    set_text(t3_summary,summary);set_color(t3_summary,LV_STYLE_TEXT_COLOR,waiting||problem[0]?Amber:Muted);
    if(rebuilt){
        lv_obj_update_layout(t3_list);
        marks_on(t3_list);draw_in_strips(t3_list);
    }
    t3_version=t3_dot=version;t3_dirty=false;update_rail_dot();
}

/* The opened thread. Its message is drawn once, at full length, into a picture in PSRAM; scrolling then only moves the
 * picture, so a frame copies pixels instead of laying out and drawing text (spec: .local/SPEC_T3_SCREEN.md). */
constexpr int T3TextMaxH=4800;  /* about 170 lines; the host already cuts a message at 6000 characters */
char t3_open_id[9]="";deck_t3_lane_t t3_open_lane{};
EXT_RAM_BSS_ATTR deck_t3_detail_t t3_info{};
bool t3_has_info=false;
uint32_t t3_info_seen=0,t3_text_seen=0,t3_text_hash=0;
int t3_question=0;uint8_t t3_picks[DECK_T3_QUESTIONS_MAX]{};
char t3_sent_text[80]="";const char *t3_sent=nullptr;  /* what the panel just sent (t3_sent_text), until the thread moves on */
void t3_mark_sent(const char *what) {snprintf(t3_sent_text,sizeof(t3_sent_text),"%s",what);t3_sent=t3_sent_text;}
lv_obj_t *t3_back=nullptr,*t3_title=nullptr,*t3_chip=nullptr,*t3_scroll=nullptr,*t3_image=nullptr,*t3_side=nullptr,*t3_note=nullptr;
lv_draw_buf_t *t3_picture=nullptr;char *t3_text=nullptr,*t3_clean=nullptr;
int T3TextW=600,T3SideW=400,T3BodyH=600,T3ScrollH=560;  /* set by ui_init */
void t3_line(const char *what,const char *rest) {
    char line[96];snprintf(line,sizeof(line),"{\"type\":\"t3\",\"do\":\"%s\",\"id\":\"%s\"%s}",what,t3_open_id,rest);deck_model_queue_line(line);
}
/* The message's next picture is made a few milliseconds at a time, in scans with nothing to draw (idle_work): made in one
 * go, the longest held the screen still for a third of a second. The old picture stays on the glass until it is done. */
constexpr int T3LinesMax=400,T3BandLines=3,T3BandRows=48;
struct T3Job {
    bool on=false,ready=false;  /* ready: drawn, to be shown at the start of the next free scan */
    uint8_t *runs=nullptr,*run=nullptr;int left=0;uint16_t color=0;  /* the host's picture, run-length coded; else text */
    int lines=0,at=0,height=0,y=0;bool measured=false,cut=false;     /* text: `at` is the byte read up to, then the line drawn */
    uint32_t hash=0;
    lv_draw_buf_t *picture=nullptr,*band=nullptr;bool turned=false;
    lv_obj_t *sheet=nullptr,*page=nullptr,*words=nullptr;
} t3_job;
EXT_RAM_BSS_ATTR uint16_t t3_line_at[T3LinesMax+1];
void t3_free(lv_draw_buf_t *&picture) {
    if(!picture)return;
    bsp_display_picture_forget(picture);lv_image_cache_drop(picture);lv_draw_buf_destroy(picture);picture=nullptr;
}
void t3_job_end() {
    if(t3_job.runs)heap_caps_free(t3_job.runs);
    t3_free(t3_job.picture);
    if(t3_job.band)lv_draw_buf_destroy(t3_job.band);
    if(t3_job.sheet)lv_obj_delete(t3_job.sheet);
    t3_job=T3Job{};
}
void t3_drop_picture() {
    t3_job_end();
    if(t3_image)lv_image_set_src(t3_image,nullptr);
    t3_free(t3_picture);
    t3_text_hash=0;
}
void t3_show_note(const char *text) {set_text(t3_note,text);lv_obj_set_hidden(t3_note,false);lv_obj_set_hidden(t3_image,true);}
/* Plain text from the agent's Markdown: no emphasis marks, heading hashes or code fences; line breaks stay. */
size_t t3_plain(const char *in,char *out,size_t size) {
    size_t n=0;bool line_start=true;
    while(*in&&n+1<size){
        if(line_start&&!strncmp(in,"```",3)){while(*in&&*in!='\n')++in;if(*in)++in;continue;}  /* a fence line goes whole */
        if(line_start&&*in=='#'){while(*in=='#')++in;while(*in==' ')++in;line_start=false;continue;}
        if(!strncmp(in,"**",2)||!strncmp(in,"__",2)){in+=2;continue;}
        if(*in=='`'){++in;continue;}
        line_start=*in=='\n';out[n++]=*in++;
    }
    while(n&&(out[n-1]=='\n'||out[n-1]==' '))--n;
    out[n]='\0';return n;
}
void t3_draw_text(const char *text);
/* A picture as wide as the message, kept turned (bsp_display_picture_begin) so scrolling it is a memcpy per column. */
bool t3_job_picture(int height,int band) {
    auto &job=t3_job;
    job.height=height;
    auto make=[&]{return lv_draw_buf_create(T3TextW,height,LV_COLOR_FORMAT_RGB565,LV_STRIDE_AUTO);};
    job.picture=make();
    if(!job.picture){drop_view_pictures();job.picture=make();}
    if(!job.picture){  /* the two longest together are 12 MB: then the old one goes first */
        lv_image_set_src(t3_image,nullptr);t3_free(t3_picture);t3_text_hash=0;job.picture=make();
    }
    if(job.picture)job.band=lv_draw_buf_create(T3TextW,band,LV_COLOR_FORMAT_RGB565,LV_STRIDE_AUTO);
    if(!job.band)return false;
    job.turned=bsp_display_picture_begin(job.picture);
    return true;
}
/* Rows y.. of the picture from the band. */
void t3_job_put(int rows) {
    auto &job=t3_job;
    if(job.turned){
        const uint32_t h=job.band->header.h;
        job.band->header.h=rows;bsp_display_picture_put(job.picture,job.band,job.y);job.band->header.h=h;
    } else for(int r=0;r<rows;++r)
        memcpy(job.picture->data+(job.y+r)*job.picture->header.stride,job.band->data+r*job.band->header.stride,T3TextW*2);
    job.y+=rows;
}
void t3_job_show() {
    auto &job=t3_job;
    const int keep=lv_obj_get_scroll_y(t3_scroll);
    auto *old=t3_picture;
    t3_picture=job.picture;job.picture=nullptr;t3_text_hash=job.hash;
    const int height=job.height;
    lv_image_set_src(t3_image,t3_picture);
    t3_free(old);t3_job_end();
    lv_obj_set_hidden(t3_image,false);lv_obj_set_hidden(t3_note,true);
    lv_obj_update_layout(t3_scroll);
    const int most=LV_MAX(0,height-T3ScrollH);
    if(keep>most)lv_obj_scroll_to_y(t3_scroll,most,LV_ANIM_OFF);
}
void t3_no_memory() {t3_drop_picture();t3_show_note("Not enough memory to show the message");}
/* One step: a few milliseconds of work. */
void t3_job_step() {
    auto &job=t3_job;
    if(!job.on)return;
    if(job.ready){t3_job_show();return;}
    if(job.runs){
        if(!job.picture&&!t3_job_picture(job.height,T3BandRows)){
            /* The words still fit where the picture did not. */
            const uint32_t hash=job.hash;t3_drop_picture();
            if(t3_text&&hash){t3_draw_text(t3_text);t3_job.hash=hash;}
            else t3_no_memory();
            return;
        }
        const int rows=LV_MIN(T3BandRows,job.height-job.y);
        for(int r=0;r<rows;++r){
            auto *row=reinterpret_cast<uint16_t*>(job.band->data+r*job.band->header.stride);
            for(int x=0;x<T3TextW;){
                if(!job.left){job.left=job.run[0];job.color=(job.run[1]<<8)|job.run[2];job.run+=3;}
                const int n=LV_MIN(job.left,T3TextW-x);
                std::fill_n(row+x,n,job.color);x+=n;job.left-=n;
            }
        }
        t3_job_put(rows);
        if(job.y>=job.height)job.ready=true;
        return;
    }
    const lv_font_t *font=fit(&fq_font_dejavu_20);
    const int line_h=lv_font_get_line_height(font),pitch=line_h+sc(5);
    if(!job.measured){  /* where the lines break, as LVGL's label breaks them */
        lv_text_attributes_t look{};look.line_space=sc(5);look.max_width=T3TextW;
        const int most=LV_MIN(T3LinesMax,(T3TextMaxH+sc(5))/pitch);
        for(int n=0;n<4;++n){
            t3_line_at[job.lines]=static_cast<uint16_t>(job.at);
            if(!t3_clean[job.at]){job.measured=true;break;}
            if(job.lines==most){job.cut=job.measured=true;break;}
            job.at+=lv_text_get_next_line(t3_clean+job.at,LV_TEXT_LEN_MAX,font,nullptr,&look);
            ++job.lines;
        }
        if(!job.measured)return;
        if(job.cut){  /* the last line ends in dots */
            size_t end=t3_line_at[job.lines];
            for(int n=0;n<4&&end>t3_line_at[job.lines-1];++n){do --end;while(end>t3_line_at[job.lines-1]&&(t3_clean[end]&0xC0)==0x80);}
            snprintf(t3_clean+end,DECK_T3_TEXT_MAX-end,"...");
            t3_line_at[job.lines]=static_cast<uint16_t>(end+3);
        }
        if(!t3_job_picture(job.lines*pitch-sc(5),T3BandLines*pitch)){t3_no_memory();return;}
        /* Drawn on a screen that never shows. The picture is of a plain box around the label: a label's own picture has
         * a margin for glyphs that reach past it, left black. */
        job.sheet=lv_obj_create(nullptr);flat(job.sheet,Card);
        job.page=lv_obj_create(job.sheet);flat(job.page,Card);lv_obj_set_pos(job.page,0,0);lv_obj_set_size(job.page,T3TextW,T3BandLines*pitch);
        job.words=lv_label_create(job.page);lv_obj_set_width(job.words,T3TextW);lv_label_set_long_mode(job.words,LV_LABEL_LONG_WRAP);
        lv_obj_add_style(job.words,&flat_style,0);lv_obj_set_style_bg_color(job.words,lv_color_hex(Card),0);
        lv_obj_set_style_text_font(job.words,font,0);lv_obj_set_style_text_color(job.words,lv_color_hex(Soft),0);
        lv_obj_set_style_text_line_space(job.words,sc(5),0);
        job.at=0;
        return;
    }
    const int last=LV_MIN(job.lines,job.at+T3BandLines);
    const int rows=LV_MIN(T3BandLines*pitch,job.height-job.y);
    char *stop=t3_clean+t3_line_at[last];const char kept=*stop;
    *stop='\0';lv_label_set_text_static(job.words,t3_clean+t3_line_at[job.at]);
    lv_obj_update_layout(job.page);
    const bool drawn=lv_snapshot_take_to_draw_buf(job.page,LV_COLOR_FORMAT_RGB565,job.band)==LV_RESULT_OK;
    lv_label_set_text_static(job.words,"");*stop=kept;
    if(!drawn){t3_no_memory();return;}
    t3_job_put(rows);job.at=last;
    if(job.at>=job.lines)job.ready=true;
}
/* Without the panel's scans (the native UI tests) there are no idle ones to work in: all of it now. */
void t3_job_start() {t3_job.on=true;while(t3_job.on&&!idle_running())t3_job_step();}
void t3_draw_text(const char *text) {
    t3_job_end();
    if(!t3_clean)t3_clean=static_cast<char*>(malloc(DECK_T3_TEXT_MAX));
    if(!t3_clean){t3_show_note("Not enough memory to show the message");return;}
    if(!t3_plain(text,t3_clean,DECK_T3_TEXT_MAX)){t3_drop_picture();t3_show_note("No message yet");return;}
    t3_job_start();
}
void t3_side_pressed(int data);
void t3_side_event(lv_event_t *event) {t3_side_pressed(slot_of(event));}
/* kind: 0 the expected answer (filled), 1 neutral, 2 refusing, 3 picked (one of several) */
lv_obj_t *t3_button(lv_obj_t *parent,const char *text,int y,int h,int kind,int data) {
    auto *button=lv_button_create(parent);flat(button,kind==0?Accent:kind==3?PressedBg:Card);
    lv_obj_set_pos(button,0,y);lv_obj_set_size(button,T3SideW,h);lv_obj_set_style_radius(button,sc(16),0);
    lv_obj_set_style_border_width(button,2,0);lv_obj_set_style_border_color(button,lv_color_hex(kind==0||kind==3?Accent:kind==2?0x7A3A42:Line),0);
    lv_obj_set_style_bg_color(button,lv_color_hex(kind==0?0x3FB87C:RailOn),LV_STATE_PRESSED);
    const lv_font_t *font=fit(&fq_font_dejavu_bold_20);
    auto *caption=label(button,text,sc(16),0,T3SideW-sc(32),font,kind==0?0x06130C:kind==2?0xFF8A8A:Text);
    /* One line, or two when it needs them; a longer one ends in dots on the second line. */
    lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);lv_obj_set_style_text_line_space(caption,-sc(2),0);
    lv_point_t size;lv_text_get_size(&size,text,font,0,-sc(2),T3SideW-sc(32),LV_TEXT_FLAG_NONE);
    lv_obj_set_height(caption,LV_MIN(static_cast<int>(size.y),2*lv_font_get_line_height(font)-sc(2)));lv_obj_center(caption);lv_obj_set_clickable(caption,false);
    lv_obj_add_event_cb(button,t3_side_event,LV_EVENT_CLICKED,slot_data(data));
    return button;
}
enum {T3Option=1,T3Next,T3Reply,T3Stop};
void build_t3_side() {
    marks_off(t3_side);
    lv_obj_clean(t3_side);
    const uint8_t state=t3_has_info?t3_info.state:t3_open_lane.state;
    const int ButtonH=sc(62),Gap=sc(12);  /* two lines of type fit */
    int y=sc(16);  /* level with the message's first line, clear of the header */
    auto heading=[&](const char *text,uint32_t color){auto *shown=label(t3_side,text,0,y,T3SideW,fit(&fq_font_dejavu_bold_20),color);y+=lv_font_get_line_height(fit(&fq_font_dejavu_bold_20))+sc(10);return shown;};
    auto words=[&](const char *text,uint32_t color,int lines){
        auto *shown=label(t3_side,text,0,y,T3SideW,fit(&fq_font_dejavu_20),color);
        lv_label_set_long_mode(shown,LV_LABEL_LONG_WRAP);lv_obj_set_height(shown,LV_SIZE_CONTENT);lv_obj_update_layout(shown);
        const int most=lines*lv_font_get_line_height(fit(&fq_font_dejavu_20));
        if(lv_obj_get_height(shown)>most){lv_label_set_long_mode(shown,LV_LABEL_LONG_DOT);lv_obj_set_height(shown,most);}
        y+=LV_MIN(lv_obj_get_height(shown),most)+sc(18);};
    if(t3_sent){
        heading("Sent",Accent);words(t3_sent,Soft,3);words("This changes when the thread moves on.",Dim,2);
    } else if(!t3_has_info){
        words("Loading\xE2\x80\xA6",Muted,1);
    } else if(state==DECK_T3_WAITING&&t3_info.question_count){
        const auto& question=t3_info.questions[t3_question];
        char title[96];
        if(t3_info.question_count>1)snprintf(title,sizeof(title),"Question %d of %d%s%s",t3_question+1,t3_info.question_count,question.header[0]?"  \xC2\xB7  ":"",question.header);
        else snprintf(title,sizeof(title),"%s",question.header[0]?question.header:"Question");
        heading(title,Amber);words(question.text,Text,5);
        for(int i=0;i<question.option_count;++i){
            const bool picked=question.multi&&(t3_picks[t3_question]>>i&1);
            t3_button(t3_side,question.options[i],y,ButtonH,picked?3:1,T3Option<<8|i);y+=ButtonH+Gap;
        }
        if(question.multi){
            auto *next=t3_button(t3_side,t3_question+1<t3_info.question_count?"Next":"Send answer",y+sc(6),ButtonH,0,T3Next<<8);
            if(!t3_picks[t3_question]){lv_obj_add_state(next,LV_STATE_DISABLED);lv_obj_set_style_opa(next,LV_OPA_40,LV_STATE_DISABLED);}
            y+=sc(6)+ButtonH+Gap;
        }
    } else if(t3_info.reply_count){
        /* T3's own suggested next message (its "Suggest next prompt"): read it, tap Send. Nothing else is offered. */
        heading("Suggested next message",Muted);words(t3_info.replies[0],Text,5);
        t3_button(t3_side,"Send",y,ButtonH,0,T3Reply<<8);y+=ButtonH+Gap;
    }
    /* Stop sits at the bottom, when the column leaves room for it. */
    if(!t3_sent&&t3_has_info&&(state==DECK_T3_WORKING||state==DECK_T3_WAITING)&&y<=T3BodyH-ButtonH)t3_button(t3_side,"Stop the thread",T3BodyH-ButtonH,ButtonH,2,T3Stop<<8);
    lv_obj_update_layout(t3_side);marks_on(t3_side);draw_in_strips(t3_side);
}
void t3_side_pressed(int data) {
    /* Locked: nothing is answered from the panel. No host: nobody would receive it. */
    if(deck_model_locked()||!deck_model_host_linked(HostTimeoutMs)||!t3_open_id[0]||!t3_has_info||t3_sent)return;
    const int action=data>>8,index=data&0xFF;
    if(action==T3Stop){t3_line("stop","");t3_mark_sent("Stop");build_t3_side();return;}
    if(action==T3Reply){
        if(index>=t3_info.reply_count)return;
        char rest[32];snprintf(rest,sizeof(rest),",\"k\":\"%s\",\"r\":%d",t3_info.request_key,index);t3_line("reply",rest);t3_mark_sent(t3_info.replies[index]);build_t3_side();return;
    }
    if(t3_question>=t3_info.question_count)return;
    const auto& question=t3_info.questions[t3_question];
    if(action==T3Option){
        if(index>=question.option_count)return;
        if(question.multi){t3_picks[t3_question]^=static_cast<uint8_t>(1<<index);build_t3_side();return;}
        t3_picks[t3_question]=static_cast<uint8_t>(1<<index);
    } else if(action!=T3Next||!t3_picks[t3_question])return;
    if(t3_question+1<t3_info.question_count){++t3_question;build_t3_side();return;}
    /* Every question has its pick: [2,[0,3]] names the options by number; the host looks the question up again. */
    char rest[52];size_t n=snprintf(rest,sizeof(rest),",\"k\":\"%s\",\"a\":[",t3_info.request_key);
    for(int q=0;q<t3_info.question_count;++q){
        const bool multi=t3_info.questions[q].multi;
        n+=snprintf(rest+n,sizeof(rest)-n,"%s%s",q?",":"",multi?"[":"");
        for(int i=0,first=1;i<DECK_T3_OPTIONS_MAX;++i)if(t3_picks[q]>>i&1){n+=snprintf(rest+n,sizeof(rest)-n,"%s%d",first?"":",",i);first=0;if(!multi)break;}
        n+=snprintf(rest+n,sizeof(rest)-n,"%s",multi?"]":"");
        if(n>=sizeof(rest))return;  /* cannot happen at 3 questions of 4 options (51 bytes with the key); never send half */
    }
    snprintf(rest+n,sizeof(rest)-n,"]");
    t3_line("answer",rest);
    t3_mark_sent(t3_info.question_count==1&&!question.multi?question.options[index]:"Your answers");
    build_t3_side();
}
void t3_header() {
    const char *name=t3_has_info&&t3_info.name[0]?t3_info.name:t3_open_lane.name;
    const uint8_t state=t3_has_info?t3_info.state:t3_open_lane.state;
    const char *project=t3_has_info&&t3_info.project[0]?t3_info.project:t3_open_lane.project;
    set_text(t3_title,name);
    char chip[96];snprintf(chip,sizeof(chip),"%s%s%s",project,project[0]?"  \xC2\xB7  ":"",t3_word(state));
    set_text(t3_chip,chip);set_color(t3_chip,LV_STYLE_TEXT_COLOR,t3_color(state));
    /* The title takes what the project and state leave, up to half the width for them. */
    lv_point_t size;lv_text_get_size(&size,chip,lv_obj_get_style_text_font(t3_chip,LV_PART_MAIN),0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    const int chip_w=LV_MIN(static_cast<int>(size.x)+sc(4),ContentW/2);
    lv_obj_set_x(t3_chip,Pad+ContentW-chip_w);lv_obj_set_width(t3_chip,chip_w);
    lv_obj_set_width(t3_title,ContentW-BackW-sc(12)-chip_w-sc(24));
}
void t3_receive_picture() {
    int height=0;
    auto *runs=deck_model_t3_take_picture(t3_open_id,T3TextW,&height);
    if(!runs)return;
    const uint32_t hash=t3_job.on?t3_job.hash:t3_text_hash;  /* the words it shows: the same again change nothing */
    t3_job_end();
    t3_job.runs=t3_job.run=runs;t3_job.height=height;t3_job.hash=hash;
    t3_job_start();
}
void t3_request_open() {
    char rest[24];snprintf(rest,sizeof(rest),",\"w\":%d",T3TextW);
    t3_line("open",rest);
}
void open_t3(const deck_t3_lane_t& lane) {
    if(strcmp(resume.thread,lane.id))cancel_resume();
    snprintf(t3_open_id,sizeof(t3_open_id),"%s",lane.id);t3_open_lane=lane;
    deck_model_t3_detail_clear();  /* another thread's question must not show under this one's name */
    t3_info_seen=deck_model_t3_detail_version();uint32_t text_version=0;deck_model_t3_text(nullptr,nullptr,0,&text_version);t3_text_seen=text_version;
    t3_has_info=false;t3_question=0;memset(t3_picks,0,sizeof(t3_picks));t3_sent=nullptr;
    t3_drop_picture();t3_show_note("Loading the latest message\xE2\x80\xA6");lv_obj_scroll_to_y(t3_scroll,0,LV_ANIM_OFF);
    t3_header();build_t3_side();
    lv_obj_set_hidden(t3_list,true);lv_obj_set_hidden(t3_detail,false);
    t3_request_open();
}
void close_t3() {
    cancel_resume();
    if(!t3_open_id[0])return;
    t3_line("close","");
    t3_open_id[0]='\0';deck_model_t3_detail_clear();
    if(t3_version!=deck_model_t3_version())build_t3();  /* lanes that changed while the thread was open */
    const bool ready=picture_ready(ViewT3);
    pictures_hold();
    if(!ready)marks_off(t3_area);
    t3_drop_picture();
    lv_obj_set_hidden(t3_detail,true);lv_obj_set_hidden(t3_list,false);
    lv_obj_update_layout(t3_list);
    if(!ready)marks_on(t3_area);
    update_tile_cuts();
    if(ready)pictures_open();else draw_in_strips(views[ViewT3]);
}
/* A new question, state or message for the opened thread. */
void sync_t3_open() {
    if(!t3_open_id[0])return;
    if(t3_info_seen!=deck_model_t3_detail_version()){
        t3_info_seen=deck_model_t3_detail_version();
        EXT_RAM_BSS_ATTR static deck_t3_detail_t next;  /* 2.5 KB: off the LVGL task's stack */
        if(deck_model_t3_detail(&next)&&!strcmp(next.id,t3_open_id)){
            const bool same=t3_has_info&&next.state==t3_info.state&&next.question_count==t3_info.question_count&&
                            !strcmp(next.request_key,t3_info.request_key)&&!memcmp(next.questions,t3_info.questions,sizeof(next.questions));
            const bool shown_same=same&&next.reply_count==t3_info.reply_count&&!memcmp(next.replies,t3_info.replies,sizeof(next.replies));
            t3_info=next;t3_has_info=true;
            if(!same){t3_question=0;memset(t3_picks,0,sizeof(t3_picks));t3_sent=nullptr;}  /* the thread moved on */
            t3_header();
            /* The host sends the detail again on every change of the thread: an unchanged column stays, so a finger on
             * one of its buttons keeps it and nothing is redrawn. */
            if(!shown_same)build_t3_side();
        }
    }
    uint32_t version=0;deck_model_t3_text(nullptr,nullptr,0,&version);
    if(version==t3_text_seen)return;
    if(!t3_text)t3_text=static_cast<char*>(malloc(DECK_T3_TEXT_MAX));
    if(!t3_text)return;
    /* Pieces still missing, or a late message for a thread closed since: look again next tick. */
    if(deck_model_t3_text(t3_open_id,t3_text,DECK_T3_TEXT_MAX,&version)<0)return;
    t3_text_seen=version;
    uint32_t hash=2166136261u;for(const char *c=t3_text;*c;++c)hash=(hash^static_cast<uint8_t>(*c))*16777619u;
    if(t3_job.on?hash==t3_job.hash:hash==t3_text_hash&&t3_picture)return;  /* the same words again: the picture stays, and so does the scroll */
    t3_draw_text(t3_text);
    if(t3_job.on)t3_job.hash=hash;else if(t3_picture)t3_text_hash=hash;
}

/* ---- Mixer --------------------------------------------------------------------------------------- */
uint32_t readout_at[DECK_FADERS_MAX]{};
void draw_fader(int i,bool dragging=false) {
    const auto& fader=faders[i];
    const int fill=TrackH*fader.level/100,knob=sc(44);
    lv_obj_set_y(fader_fill[i],TrackH-fill);lv_obj_set_height(fader_fill[i],fill);
    lv_obj_set_hidden(fader_fill[i],fill<4);
    /* Muted keeps its level, dimmed: a full grey bar read as 100 %. */
    set_color(fader_fill[i],LV_STYLE_BG_COLOR,fader.muted?mix(Card,fader.color,.3f):fader.color);
    lv_obj_set_y(fader_knob[i],LV_CLAMP(0,TrackH-fill-knob/2,TrackH-knob));
    // Only the digits are rate limited. The knob, fill and audio retain their normal cadence.
    if(dragging&&millis()-readout_at[i]<125)return;
    readout_at[i]=millis();
    char text[12];
    if(fader.muted)snprintf(text,sizeof(text),"Muted");else snprintf(text,sizeof(text),"%d %%",fader.level);
    if(strcmp(lv_label_get_text(fader_value[i]),text))lv_label_set_text(fader_value[i],text);
    set_color(fader_value[i],LV_STYLE_TEXT_COLOR,fader.muted?0xFF8A8A:mix(fader.color,Text,.35f));
    set_color(fader_mute[i],LV_STYLE_BG_COLOR,fader.muted?0x3A1D24:Card);
    set_color(fader_mute[i],LV_STYLE_BORDER_COLOR,fader.muted?Red:Line);
    if(fader_icon[i]) {  /* muted: the crossed-out speaker or microphone */
        set_color(fader_icon[i],LV_STYLE_TEXT_COLOR,fader.muted?0xFF8A8A:Muted);
        char packed[5]{};
        if(deck_lucide_glyph(fader.mic?(fader.muted?"lc:e119":"lc:e118"):(fader.muted?"lc:e1ac":"lc:e1ab"),packed)&&strcmp(lv_label_get_text(fader_icon[i]),packed))
            lv_label_set_text(fader_icon[i],packed);
    }
}
void fader_touch(lv_event_t *event) {
    const int i=slot_of(event);
    auto *indev=lv_indev_active();
    if(i<0||i>=fader_count||!indev||deck_model_locked())return;
    lv_point_t point;lv_area_t area;
    lv_indev_get_point(indev,&point);lv_obj_get_coords(fader_zone[i],&area);
    int level=(area.y2-point.y)*100/(area.y2-area.y1);
    level=level<0?0:level>100?100:level;
    const bool released=lv_event_get_code(event)==LV_EVENT_RELEASED;
    fader_hold[i]=millis()+1500;faders_version=0;  /* the host's reading must not pull the knob back under the finger;
                                                   version 0: look again when the hold ends */
    if(level==faders[i].level&&!released){
        if(millis()-readout_at[i]>=125)draw_fader(i);
        return;
    }
    faders[i].level=static_cast<uint8_t>(level);draw_fader(i,!released);
    if(!released&&millis()-fader_sent[i]<120)return;
    fader_sent[i]=millis();
    char line[96];
    snprintf(line,sizeof(line),"{\"type\":\"fader\",\"id\":\"%s\",\"level\":%d}",faders[i].id,level);
    deck_model_queue_line(line);
}
void mute_pressed(lv_event_t *event) {
    const int i=slot_of(event);
    if(i<0||i>=fader_count||deck_model_locked())return;
    faders[i].muted=!faders[i].muted;fader_hold[i]=millis()+1500;faders_version=0;draw_fader(i);
    char line[96];
    snprintf(line,sizeof(line),"{\"type\":\"mute\",\"id\":\"%s\"}",faders[i].id);
    deck_model_queue_line(line);
}
void build_faders() {
    lv_obj_clean(mixer_area);memset(fader_hold,0,sizeof(fader_hold));
    /* As wide as seven need, at most a comfortable strip; fewer faders sit together in the middle. */
    FaderW=LV_MIN(sc(176),(ContentW-(DECK_FADERS_MAX-1)*FaderGap)/DECK_FADERS_MAX);
    if(fader_count&&fader_count<DECK_FADERS_MAX)FaderW=LV_MIN(sc(200),(ContentW-(fader_count-1)*FaderGap)/fader_count);
    TrackW=LV_MIN(sc(110),FaderW-sc(16));
    for(int i=0;i<fader_count;++i) {
        auto *card=box(mixer_area,0,0,FaderW,H-2*Top,sc(20),Card);  /* mixer_area's flex row places it */
        /* A drag or touch on a fader column must never bubble up as a back-swipe on the mixer screen. */
        lv_obj_set_clickable(card,true);lv_obj_set_gesture_bubble(card,false);
        fader_value[i]=label(card,"",0,sc(18),FaderW,fit(&fq_font_dejavu_bold_24),Text);lv_obj_set_style_text_align(fader_value[i],LV_TEXT_ALIGN_CENTER,0);
        const int bar=sc(22),knob=LV_MIN(sc(76),TrackW-sc(8)),name_y=sc(64)+TrackH+sc(20),mute_y=name_y+sc(36),disc=sc(68);
        auto *zone=fader_zone[i]=clear_box(card,(FaderW-TrackW)/2,sc(64),TrackW,TrackH);lv_obj_set_clickable(zone,true);lv_obj_set_gesture_bubble(zone,false);
        box(zone,(TrackW-bar)/2,0,bar,TrackH,bar/2,Bg);
        fader_fill[i]=box(zone,(TrackW-bar)/2,0,bar,TrackH,bar/2,faders[i].color);
        fader_knob[i]=box(zone,(TrackW-knob)/2,0,knob,sc(44),sc(12),Text);
        for(auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED})lv_obj_add_event_cb(zone,fader_touch,code,slot_data(i));
        const lv_font_t *name_font=fit(&fq_font_dejavu_20);
        auto *name=label(card,faders[i].name,sc(4),name_y,FaderW-2*sc(4),name_font,Soft);lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_CENTER,0);
        lv_label_set_long_mode(name,LV_LABEL_LONG_DOT);lv_obj_set_height(name,lv_font_get_line_height(name_font));  /* one line, dots */
        /* Mute: a pill as wide as the strip allows, easier to hit than a disc. */
        const int pill_w=FaderW-2*sc(14);
        auto *mute=fader_mute[i]=lv_button_create(card);flat(mute,Card);lv_obj_set_gesture_bubble(mute,false);
        lv_obj_set_pos(mute,sc(14),mute_y);lv_obj_set_size(mute,pill_w,disc);lv_obj_set_style_radius(mute,disc/2,0);
        lv_obj_set_style_border_width(mute,2,0);
        fader_icon[i]=glyph(mute,faders[i].mic?"lc:e118":"lc:e1ab",pill_w/2-2,disc/2-2,sc(32),Muted);
        lv_obj_add_event_cb(mute,mute_pressed,LV_EVENT_CLICKED,slot_data(i));
        draw_fader(i);
    }
    if(!fader_count){auto *empty=label(mixer_area,"The PC has not sent its sound yet",0,sc(240),ContentW,fit(&fq_font_dejavu_20),Dim);lv_obj_set_style_text_align(empty,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_set_ignore_layout(empty,true);}
}
void sync_faders() {
    deck_fader_t latest[DECK_FADERS_MAX]{};
    const int count=deck_model_faders(latest,DECK_FADERS_MAX);
    bool same=count==fader_count&&mixer_area&&lv_obj_get_child_count(mixer_area)>0;
    for(int i=0;same&&i<count;++i)same=!strcmp(latest[i].id,faders[i].id)&&!strcmp(latest[i].name,faders[i].name)&&latest[i].mic==faders[i].mic;
    const uint32_t now=millis();
    if(!same){
        memcpy(faders,latest,sizeof(faders));fader_count=count;
        marks_off(mixer_area);
        build_faders();lv_obj_update_layout(mixer_area);
        marks_on(mixer_area);draw_in_strips(mixer_area);
    }
    bool held=false;
    if(same)for(int i=0;i<count;++i){
        if(fader_hold[i]&&static_cast<int32_t>(now-fader_hold[i])<0){held=true;continue;}
        fader_hold[i]=0;
        if(latest[i].level==faders[i].level&&latest[i].muted==faders[i].muted&&latest[i].color==faders[i].color)continue;
        /* Marked as two areas each, not part by part: seven faders moving at once came to more areas than LVGL keeps, and
         * it then drew the entire screen. */
        const bool look=latest[i].muted!=faders[i].muted||latest[i].color!=faders[i].color;
        faders[i]=latest[i];
        marks_off(mixer_area);
        draw_fader(i);lv_obj_update_layout(mixer_area);
        marks_on(mixer_area);
        if(look)lv_obj_invalidate(lv_obj_get_parent(fader_zone[i]));
        else{lv_obj_invalidate(fader_zone[i]);lv_obj_invalidate(fader_value[i]);}
    }
    faders_version=held?0:deck_model_faders_version();  /* 0: look again next tick, until the finger is gone */
}

/* ---- Status -------------------------------------------------------------------------------------- */
void spark_draw(lv_event_t *event) {
    const int i=slot_of(event);if(i<0||i>=DECK_STATS_MAX)return;
    const auto& history=stat_history[i];
    lv_layer_t *layer=lv_event_get_layer(event);lv_area_t area;lv_obj_get_coords(lv_event_get_current_target_obj(event),&area);
    const int w=lv_area_get_width(&area),h=lv_area_get_height(&area),gap=sc(2),bar=(w-(StatSamples-1)*gap)/StatSamples;
    const int left=area.x1+(w-(StatSamples*bar+(StatSamples-1)*gap));  /* flush right, as the newest bar is */
    lv_draw_rect_dsc_t dsc;lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color=lv_color_hex(0x152024);const lv_area_t base={area.x1,area.y2-1,area.x2,area.y2};lv_draw_rect(layer,&dsc,&base);  /* the floor */
    dsc.radius=bar/2;
    for(int k=0;k<StatSamples;++k) {
        const int age=StatSamples-1-k;  /* 0: newest */
        const bool have=age<history.count;
        const int level=have?history.level[(history.count-1-age)%StatSamples]:0;
        const int top=h-LV_MAX(bar,h*level/100);
        if(!have)continue;  /* the history fills in from the right */
        dsc.bg_color=lv_color_hex(mix(Bg,history.color,.35f+.65f*(StatSamples-age)/StatSamples));
        const lv_area_t at={left+k*(bar+gap),area.y1+top,left+k*(bar+gap)+bar-1,area.y2};
        lv_draw_rect(layer,&dsc,&at);
    }
}
/* Every StatSampleMs: the level each card shows now joins its history (a ring of StatSamples). */
void sample_stats() {
    if(millis()-stat_sampled<StatSampleMs)return;
    stat_sampled=millis();
    for(int i=0;i<stat_count&&i<DECK_STATS_MAX;++i){
        auto& history=stat_history[i];if(!history.known)continue;
        history.level[history.count%StatSamples]=stat_now[i];++history.count;
        if(history.count>=2*StatSamples)history.count-=StatSamples;  /* keep the ring index small, the order the same */
        if(view==ViewStatus&&stat_spark[i])lv_obj_invalidate(stat_spark[i]);
    }
}
void draw_stat(int i,const deck_stat_t& stat) {
    if(strcmp(lv_label_get_text(stat_name[i]),stat.name))lv_label_set_text(stat_name[i],stat.name);
    auto& history=stat_history[i];
    if(strcmp(history.name,stat.name)){memcpy(history.name,stat.name,sizeof(history.name));history.name[sizeof(history.name)-1]=0;history.count=0;lv_obj_invalidate(stat_spark[i]);}
    history.known=strcmp(stat.value,"--")!=0;history.color=stat.color;stat_now[i]=static_cast<uint8_t>(LV_CLAMP(0,stat.percent,100));
    bool resized=false;
    if(strcmp(lv_label_get_text(stat_value[i]),stat.value)){lv_label_set_text(stat_value[i],stat.value);resized=true;}
    if(strcmp(lv_label_get_text(stat_unit[i]),stat.unit)){lv_label_set_text(stat_unit[i],stat.unit);resized=true;}
    /* "123.4M /s" or "12d 23h" is wider than the card in the big font: step down until value, gap and unit fit. */
    /* Measured as text, not as label widths: a label's width is only right after a layout pass. */
    if(resized) {
        lv_point_t unit;lv_text_get_size(&unit,stat.unit,lv_obj_get_style_text_font(stat_unit[i],LV_PART_MAIN),0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
        for(const lv_font_t *font:{fit(&lv_font_montserrat_48),fit(&lv_font_montserrat_32),fit(&lv_font_montserrat_24)}) {
            lv_point_t value;lv_text_get_size(&value,stat.value,font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
            lv_obj_set_style_text_font(stat_value[i],font,0);
            if(value.x+sc(6)+unit.x<=StatW-2*StatInset)break;  /* the flex row keeps the gap even for no unit */
        }
    }
    set_color(stat_value[i],LV_STYLE_TEXT_COLOR,stat.color);
    set_color(stat_unit[i],LV_STYLE_TEXT_COLOR,mix(stat.color,Soft,.5f));
    if(!history.count&&history.known){history.level[0]=stat_now[i];history.count=1;lv_obj_invalidate(stat_spark[i]);}  /* a bar at once */
    set_color(stat_card[i],LV_STYLE_BG_COLOR,stat.warn?WarnBg:Card);
}
void sync_stats() {
    deck_stat_t list[DECK_STATS_MAX]{};
    const int count=deck_model_stats(list,DECK_STATS_MAX);
    if(count!=stat_count) {
        lv_obj_clean(stats_area);stat_count=count;memset(stat_spark,0,sizeof(stat_spark));
        for(int i=0;i<count;++i) {
            const int inset=StatInset,inner=StatW-2*inset;
            auto *card=stat_card[i]=box(stats_area,0,0,StatW,StatH,sc(20),Card);  /* stats_area's flex wraps four to a row */
            stat_name[i]=label(card,"",inset,sc(18),inner,fit(&fq_font_dejavu_20),Muted);
            auto *row=clear_box(card,inset,sc(44),inner,sc(62));
            lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);lv_obj_set_flex_align(row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_column(row,sc(6),0);
            stat_value[i]=lv_label_create(row);lv_label_set_text(stat_value[i],"");lv_obj_set_style_text_font(stat_value[i],fit(&lv_font_montserrat_48),0);
            stat_unit[i]=lv_label_create(row);lv_label_set_text(stat_unit[i],"");lv_obj_set_style_text_font(stat_unit[i],fit(&fq_font_dejavu_20),0);
            lv_obj_set_style_pad_bottom(stat_unit[i],sc(9),0);
            /* The history: from under the value to the card's foot. */
            const int spark_y=sc(44)+sc(62)+sc(16);
            auto *spark=stat_spark[i]=clear_box(card,inset,spark_y,inner,StatH-spark_y-sc(18));
            lv_obj_add_event_cb(spark,spark_draw,LV_EVENT_DRAW_MAIN,slot_data(i));
        }
        if(!count){auto *empty=label(stats_area,"The PC has not sent its readings yet",0,sc(120),ContentW,fit(&fq_font_dejavu_20),Dim);lv_obj_set_style_text_align(empty,LV_TEXT_ALIGN_CENTER,0);
            lv_obj_set_ignore_layout(empty,true);}
    }
    const char *warned=nullptr;
    for(int i=0;i<count;++i){draw_stat(i,list[i]);if(list[i].warn&&!warned)warned=list[i].name;}
    for(int i=count;i<DECK_STATS_MAX;++i)stat_history[i]=StatHistory{};
    char summary[40];
    if(warned)snprintf(summary,sizeof(summary),"%.15s is high",warned);else snprintf(summary,sizeof(summary),"%s",count?"All good":"");
    lv_label_set_text(stats_summary,summary);
    lv_obj_set_style_text_color(stats_summary,lv_color_hex(warned?Amber:Muted),0);
    stats_version=deck_model_stats_version();
}

/* ---- To-do -------------------------------------------------------------------------------------- */
/* Days since 1970-01-01 of a yyyymmdd day (H. Hinnant's days_from_civil). */
int days_of(int32_t ymd) {
    int y=ymd/10000;const int m=ymd/100%100,d=ymd%100;y-=m<=2;
    const int era=(y>=0?y:y-399)/400,yoe=y-era*400,doy=(153*(m+(m>2?-3:9))+2)/5+d-1,doe=yoe*365+yoe/4-yoe/100+doy;
    return era*146097+doe-719468;
}
const char *const MonthNames[12]={"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
const char *const DayNames[7]={"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
/* When it is due, in words, and its colour: late red, today amber. Without a clock only the date. */
uint32_t todo_due_text(int32_t due,int32_t today,char *out,size_t size) {
    out[0]=0;if(!due)return Muted;
    const int month=static_cast<int>(due/100%100),day=static_cast<int>(due%100),year=static_cast<int>(due/10000);
    char date[24];
    if(today&&due/10000!=today/10000)snprintf(date,sizeof(date),"%d %s %d",day,MonthNames[month-1],year);
    else snprintf(date,sizeof(date),"%d %s",day,MonthNames[month-1]);
    if(!today){snprintf(out,size,"%s",date);return Muted;}
    const int diff=days_of(due)-days_of(today);
    if(diff<-1){snprintf(out,size,"Late · %s",date);return Red;}
    if(diff==-1){snprintf(out,size,"Yesterday");return Red;}
    if(diff==0){snprintf(out,size,"Today");return Amber;}
    if(diff==1){snprintf(out,size,"Tomorrow");return Soft;}
    if(diff<7){snprintf(out,size,"%s",DayNames[((days_of(due)%7)+11)%7]);return Muted;}  /* 1970-01-01 was a Thursday */
    snprintf(out,size,"%s",date);return Muted;
}
/* Open ones first: important, then by the day they are due (none last), then Google's order. Done ones at the foot. */
void todo_sort() {
    for(int i=0;i<todo_count;++i)todo_order[i]=i;
    std::stable_sort(todo_order,todo_order+todo_count,[](int a,int b){
        const auto &x=todo_list[a],&y=todo_list[b];
        if(x.done!=y.done)return !x.done;
        if(x.done)return false;
        if(x.important!=y.important)return x.important;
        const int32_t dx=x.due?x.due:99999999,dy=y.due?y.due:99999999;
        return dx<dy;
    });
}
/* A tick crosses the item out where it is; it moves to the foot a moment later, so the row does not jump from under
   the finger. */
constexpr uint32_t TodoSettleMs=1200;
uint32_t todo_settle_at=0;bool todo_settling=false;
char todo_order_ids[DECK_TODO_MAX][9]{};
bool todo_keep_order() {
    int kept[DECK_TODO_MAX]{};
    for(int k=0;k<todo_count;++k){
        int found=-1;
        for(int i=0;i<todo_count&&found<0;++i)if(!strcmp(todo_list[i].id,todo_order_ids[k]))found=i;
        if(found<0)return false;  /* the list changed under it: sort afresh */
        kept[k]=found;
    }
    memcpy(todo_order,kept,sizeof(int)*static_cast<size_t>(todo_count));
    return true;
}
/* An open task's row drawn in one go, as the T3 list's rows (draw_fast_rows): its title, day, star and ring. */
#if __has_include("bsp/label_run.h")
EXT_RAM_BSS_ATTR bsp_text_row_t todo_layout[TodoRows];
bool todo_fast[TodoRows]{};
lv_obj_t *todo_label_at(int r,int j) {return j==0?todo_text[r]:j==1?todo_due[r]:todo_star[r];}
/* Where a title is cut to fit, remembered: measured ahead for the other pages (todo_measure_ahead). */
struct TodoFit {uint32_t hash=0;uint8_t length=0;bool dots=false,fits=false;};
EXT_RAM_BSS_ATTR TodoFit todo_fits[64];
void todo_fit(const char *title,int32_t w,const lv_font_t *font,char *out,size_t size,bool &fits) {
    uint32_t hash=((2166136261u^static_cast<uint32_t>(w))*16777619u^static_cast<uint32_t>(reinterpret_cast<uintptr_t>(font)))*16777619u;
    for(const char *c=title;*c;++c)hash=(hash^static_cast<uint8_t>(*c))*16777619u;
    auto &known=todo_fits[hash%64];
    if(known.hash==hash){snprintf(out,size,"%.*s%s",known.length,title,known.dots?"...":"");fits=known.fits;return;}
    fits=fit_text(title,w,font,out,size,"...");
    const size_t n=strlen(out);
    known={hash,0,strcmp(out,title)!=0,fits};known.length=static_cast<uint8_t>(LV_MIN(known.dots?n-3:n,255));
}
int32_t todo_title_width(bool important) {return ContentW-sc(84)-(important?sc(40):0)-sc(250);}
void todo_measure_ahead() {
    static uint32_t version=0;static int next=0;
    if(version!=todo_version){version=todo_version;next=0;}
    if(next>=todo_count)return;
    const auto &item=todo_list[next++];char out[200];bool fits;
    if(!item.done)todo_fit(item.title,todo_title_width(item.important),lv_obj_get_style_text_font(todo_text[0],LV_PART_MAIN),out,sizeof(out),fits);
}
/* A one-line label's glyphs, for draw_fast_rows; a hidden or empty one has none. False: LVGL must draw it. */
bool label_run(lv_obj_t *obj,bsp_label_run_t &run,bool may_be_long) {
    run.count=0;
    if(!obj||lv_obj_is_hidden(obj)||!lv_label_get_text(obj)[0])return true;
    const int32_t w=lv_obj_get_style_width(obj,LV_PART_MAIN),h=lv_obj_get_style_height(obj,LV_PART_MAIN);
    char fitted[200];
    lv_draw_label_dsc_t dsc;lv_draw_label_dsc_init(&dsc);
    dsc.font=lv_obj_get_style_text_font(obj,LV_PART_MAIN);dsc.color=lv_obj_get_style_text_color(obj,LV_PART_MAIN);
    dsc.align=lv_obj_get_style_text_align(obj,LV_PART_MAIN);dsc.text=lv_label_get_text(obj);
    if(may_be_long){bool fits;todo_fit(dsc.text,w,dsc.font,fitted,sizeof(fitted),fits);if(!fits)return false;dsc.text=fitted;}
    bsp_prepare_label_run(&run,&dsc,w,h);
    return run.count>=0;
}
void todo_prepare_row(int r,bool open) {
    auto &row=todo_layout[r];
    todo_fast[r]=false;row.card={};
    for(auto &run:row.labels)run.count=0;
    if(!open)return;
    row.card_color=lv_color_hex(Card);row.radius=sc(16);row.dot_radius=0;
    /* Only a title can be too long; the day and the star always fit. */
    for(int j=0;j<3;++j)if(!label_run(todo_label_at(r,j),row.labels[j],j==0))return;
    todo_fast[r]=true;
}
lv_obj_t *todo_fast_row(int r) {
    if(!todo_fast[r])return nullptr;
    auto &row=todo_layout[r];
    if(!lv_area_is_equal(&row.card,&todo_row[r]->coords)){
        row.card=todo_row[r]->coords;
        for(int j=0;j<3;++j)if(row.labels[j].count)row.labels[j].box=todo_label_at(r,j)->coords;
    }
    return todo_row[r];
}
lv_obj_t *todo_fast_ring(int r) {return todo_ring[r];}
bool todo_area_skipped=false;
void todo_draw_list(lv_event_t *event) {
    if(fast_rows_skipped(event,todo_area,todo_area_skipped))return;
    const int shown=LV_MIN(TodoRows,todo_count-todo_page*TodoRows);
    if(shown<=0)return;
    draw_fast_rows(event,{todo_area,shown,TodoRowH+TodoGap,H,todo_layout,todo_fast_row,todo_fast_ring},todo_area_skipped);
}
#else
void todo_prepare_row(int,bool) {}
void todo_measure_ahead() {}
#endif
/* Rows that say the same are left alone. Those that change are marked for drawing once, whole: each of their parts marking
 * itself came to more areas than LVGL keeps on a turned page, and it then drew the entire screen, rail and all. */
void todo_set_row(int r,const deck_todo_t *item);
/* Filling eight rows takes most of a scan and so does drawing them. So they are marked at the scans after (idle_work),
 * two a scan, from the top: a page is whole within 70 ms, and a frame still fits when the PC sends something meanwhile. */
uint32_t todo_changed=0;bool todo_filled_now=false;  /* filled by the touch this very scan was read for */
void todo_draw_changed(int most=TodoRows) {
    for(int r=0;r<TodoRows&&most;++r)if(todo_changed>>r&1){
        --most;todo_changed&=~(1u<<r);
        lv_area_t area;lv_obj_get_coords(todo_row[r],&area);lv_obj_invalidate_area(todo_area,&area);}
}
void todo_fill_rows() {
    static uint32_t seen[TodoRows]{};
    uint32_t changed=0;
    marks_off(todo_area);
    for(int r=0;r<TodoRows;++r){
        const int k=todo_page*TodoRows+r;
        const deck_todo_t *item=k<todo_count?&todo_list[todo_order[k]]:nullptr;
        uint32_t hash=2166136261u;
        auto add=[&](uint32_t v){hash=(hash^v)*16777619u;};
        add(item!=nullptr);
        if(item){
            add(item->done);add(item->waiting);add(item->important);add(static_cast<uint32_t>(item->due));add(static_cast<uint32_t>(todo_today));
            for(const char *c=item->title;*c;++c)add(static_cast<uint8_t>(*c));
        }
        if(hash==seen[r])continue;
        seen[r]=hash;changed|=1u<<r;todo_set_row(r,item);
    }
    if(changed)lv_obj_update_layout(todo_area);
    marks_on(todo_area);
    todo_changed|=changed;todo_filled_now=changed!=0;
    if(!idle_running())todo_draw_changed();
}
void todo_set_row(int r,const deck_todo_t *item) {
    lv_obj_set_hidden(todo_row[r],!item);
    if(!item){todo_prepare_row(r,false);return;}
    set_color(todo_ring[r],LV_STYLE_BG_COLOR,item->done?Accent:Card);
    set_color(todo_ring[r],LV_STYLE_BORDER_COLOR,item->waiting?Amber:item->done?Accent:Line);  /* amber: not in Google yet */
    lv_obj_set_hidden(todo_tick[r],!item->done);
    lv_obj_set_hidden(todo_star[r],!item->important);
    const int x=sc(84)+(item->important?sc(40):0);
    if(lv_obj_get_x_aligned(todo_text[r])!=x){lv_obj_set_x(todo_text[r],x);lv_obj_set_width(todo_text[r],ContentW-x-sc(250));}
    set_text(todo_text[r],item->title);
    set_color(todo_text[r],LV_STYLE_TEXT_COLOR,item->done?Muted:Text);
    const lv_text_decor_t decor=item->done?LV_TEXT_DECOR_STRIKETHROUGH:LV_TEXT_DECOR_NONE;
    if(lv_obj_get_style_text_decor(todo_text[r],LV_PART_MAIN)!=decor)lv_obj_set_style_text_decor(todo_text[r],decor,0);
    char due[32];const uint32_t color=todo_due_text(item->done?0:item->due,todo_today>0?todo_today:0,due,sizeof(due));
    set_text(todo_due[r],due);set_color(todo_due[r],LV_STYLE_TEXT_COLOR,color);
    set_color(todo_star[r],LV_STYLE_TEXT_COLOR,item->done?Muted:Amber);
    todo_prepare_row(r,!item->done);
}
/* An arrow with nothing further that way fades into the row colour (not LVGL's disabled state: the theme greys it
   lighter). A tap on it still shakes the list. */
void todo_arrow_look(lv_obj_t *arrow,bool live) {
    set_color(arrow,LV_STYLE_BG_COLOR,live?RailOn:Card);
    set_color(lv_obj_get_child(arrow,0),LV_STYLE_TEXT_COLOR,live?Soft:Line);
}
void sync_todo() {
    todo_version=deck_model_todo_version();todo_dirty=false;
    const int today=time_service_today();todo_today=today;
    todo_count=deck_model_todo(todo_list,DECK_TODO_MAX);
    const bool hold=todo_settling&&static_cast<int32_t>(millis()-todo_settle_at)<0;
    if(!hold||!todo_keep_order())todo_sort();
    if(!hold)todo_settling=false;
    for(int k=0;k<todo_count;++k)memcpy(todo_order_ids[k],todo_list[todo_order[k]].id,sizeof(todo_order_ids[k]));
    const int pages=LV_MAX(1,(todo_count+TodoRows-1)/TodoRows);
    todo_page=LV_CLAMP(0,todo_page,pages-1);
    todo_fill_rows();
    /* The header: how many are left and late, and what has not reached Google yet. */
    char problem[96],synced[8];bool auth=false;deck_model_todo_status(problem,sizeof(problem),&auth,synced,sizeof(synced));
    int open=0,late=0,done=0;
    for(int i=0;i<todo_count;++i){
        if(todo_list[i].done){++done;continue;}
        ++open;if(today>0&&todo_list[i].due&&todo_list[i].due<today)++late;
    }
    const int waiting=deck_model_todo_waiting();
    const bool linked=todo_linked=deck_model_host_linked(HostTimeoutMs);
    char summary[96];int used=0;
    if(todo_count)used=snprintf(summary,sizeof(summary),open?"%d left":"All done",open);else summary[0]=0;
    if(late&&used>=0&&used<static_cast<int>(sizeof(summary)))used+=snprintf(summary+used,sizeof(summary)-used," · %d late",late);
    uint32_t tone=late?Red:Muted;
    if(auth||problem[0]){snprintf(summary,sizeof(summary),"%s",auth?"Sign-in needed on the PC":"Google Tasks not answering");tone=Amber;}
    else if(waiting&&!linked){snprintf(summary,sizeof(summary),"%d %s saved until the PC is back",waiting,waiting==1?"change":"changes");tone=Amber;}
    set_text(todo_summary,summary);set_color(todo_summary,LV_STYLE_TEXT_COLOR,tone);
    lv_obj_set_hidden(todo_clear,!done);
    const int clear_x=pages>1?TodoUpX-sc(36)-TodoClearW:Pad+ContentW-TodoClearW;  /* left of the arrows when they show */
    if(lv_obj_get_x_aligned(todo_clear)!=clear_x)lv_obj_set_x(todo_clear,clear_x);
    lv_obj_set_hidden(todo_up,pages<2);lv_obj_set_hidden(todo_down,pages<2);lv_obj_set_hidden(todo_page_label,pages<2);
    if(pages>1){
        char page[16];snprintf(page,sizeof(page),"%d / %d",todo_page+1,pages);set_text(todo_page_label,page);
        todo_arrow_look(todo_up,todo_page>0);todo_arrow_look(todo_down,todo_page<pages-1);
    }
    /* An empty list says why. */
    lv_obj_set_hidden(todo_empty,todo_count>0);
    if(!todo_count){
        const bool trouble=auth||problem[0];
        const char *title=auth?"Sign in to Google Tasks":problem[0]?"Google Tasks is not answering":synced[0]?"Nothing to do":"No list yet";
        const char *hint=auth?"In the Tessera app on the PC, open Settings and choose Sign in under To-do":problem[0]?problem
                             :synced[0]?"Tasks you add in Google Tasks show up here":"The list comes from Google Tasks through the Tessera app on the PC";
        set_text(todo_empty_title,title);set_text(todo_empty_hint,hint);
        set_color(todo_empty_title,LV_STYLE_TEXT_COLOR,trouble?Amber:Muted);set_color(todo_empty_icon,LV_STYLE_TEXT_COLOR,trouble?Amber:Line);
    }
}
void todo_row_pressed(lv_event_t *event) {
    const int k=todo_page*TodoRows+slot_of(event);
    if(k<0||k>=todo_count||deck_model_locked())return;
    if(!deck_model_todo_toggle(todo_list[todo_order[k]].id)){shake(todo_row[slot_of(event)],1);return;}  /* too many waiting */
    todo_settling=true;todo_settle_at=millis()+TodoSettleMs;
    sync_todo();
}
void todo_turn(int step) {
    const int pages=LV_MAX(1,(todo_count+TodoRows-1)/TodoRows);
    if(todo_page+step<0||todo_page+step>=pages){shake(todo_area,step);return;}
    todo_page+=step;todo_settling=false;sync_todo();
}
void set_view(int next);
void subscreen_back_swipe(lv_event_t *) {
    auto *indev=lv_indev_active();if(!indev)return;
    if(lv_indev_get_gesture_dir(indev)!=LV_DIR_RIGHT)return;
    if(finger_peak&&finger_peak()>=2)return;
    lv_indev_wait_release(indev);
    if(!deck_model_locked())set_view(ViewKeys);
}
void t3_detail_swipe(lv_event_t *) {
    auto *indev=lv_indev_active();if(!indev)return;
    if(lv_indev_get_gesture_dir(indev)!=LV_DIR_RIGHT)return;
    if(finger_peak&&finger_peak()>=2)return;
    lv_indev_wait_release(indev);
    if(!deck_model_locked())close_t3();
}
void todo_swipe(lv_event_t *) {
    auto *indev=lv_indev_active();if(!indev)return;
    const lv_dir_t dir=lv_indev_get_gesture_dir(indev);
    if(dir==LV_DIR_RIGHT){
        if(finger_peak&&finger_peak()>=2)return;
        lv_indev_wait_release(indev);
        if(!deck_model_locked())set_view(ViewKeys);
        return;
    }
    if(dir!=LV_DIR_TOP&&dir!=LV_DIR_BOTTOM)return;
    lv_indev_wait_release(indev);  /* no tick for the row the swipe began on */
    if(!deck_model_locked())todo_turn(dir==LV_DIR_TOP?1:-1);
}
lv_obj_t *todo_pill(lv_obj_t *parent,int w,int h,const char *icon,const char *text) {
    auto *button=lv_button_create(parent);flat(button,RailOn);lv_obj_set_size(button,w,h);lv_obj_set_style_radius(button,h/2,0);
    lv_obj_set_style_bg_color(button,lv_color_hex(Line),LV_STATE_PRESSED);lv_obj_set_ext_click_area(button,sc(16));  /* about 80 px for a finger */lv_obj_set_style_opa(button,LV_OPA_40,LV_STATE_DISABLED);
    if(text){
        auto *words=label(button,text,0,0,LV_SIZE_CONTENT,fit(&fq_font_dejavu_20),Soft);lv_obj_center(words);lv_obj_set_clickable(words,false);
    }else glyph(button,icon,w/2,h/2,sc(26),Soft);
    return button;
}
void build_todo(lv_obj_t *view) {
    const int bh=sc(38),by=Top+(HeadH-bh)/2-sc(2);
    const lv_font_t *title_font=fit(&fq_font_dejavu_bold_28);
    const int title_y=by+bh/2-lv_font_get_line_height(title_font)/2;
    todo_title=label(view,"To-do",Pad,title_y,LV_SIZE_CONTENT,title_font,Text);
    lv_point_t size;lv_text_get_size(&size,"To-do",title_font,0,0,LV_COORD_MAX,LV_TEXT_FLAG_NONE);
    todo_summary=label(view,"",Pad+size.x+sc(20),0,ContentW/2,fit(&fq_font_dejavu_20),Muted);
    lv_obj_set_y(todo_summary,title_y+ascent(todo_title)-ascent(todo_summary));  /* on the title's baseline */
    /* Right to left: page down, the page, page up, Clear done. */
    const int ArrowW=sc(64),PageW=sc(84),ClearW=sc(170);
    int x=Pad+ContentW-ArrowW;
    todo_down=todo_pill(view,ArrowW,bh,"lc:e06d",nullptr);lv_obj_set_pos(todo_down,x,by);
    x-=PageW;todo_page_label=label(view,"",x,0,PageW,fit(&fq_font_dejavu_20),Muted);lv_obj_set_style_text_align(todo_page_label,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_set_y(todo_page_label,by+(bh-lv_font_get_line_height(fit(&fq_font_dejavu_20)))/2);
    x-=ArrowW;todo_up=todo_pill(view,ArrowW,bh,"lc:e070",nullptr);lv_obj_set_pos(todo_up,x,by);TodoUpX=x;TodoClearW=ClearW;
    lv_obj_add_event_cb(todo_up,[](lv_event_t *){if(!deck_model_locked())todo_turn(-1);},LV_EVENT_CLICKED,nullptr);
    lv_obj_add_event_cb(todo_down,[](lv_event_t *){if(!deck_model_locked())todo_turn(1);},LV_EVENT_CLICKED,nullptr);
    todo_clear=todo_pill(view,ClearW,bh,nullptr,"Clear done");lv_obj_set_pos(todo_clear,Pad+ContentW-ClearW,by);  /* left of the arrows when they show */
    lv_obj_add_event_cb(todo_clear,[](lv_event_t *){
        if(deck_model_locked())return;
        if(!deck_model_todo_clear_done()){shake(todo_clear,1);return;}  /* too many waiting */
        todo_settling=false;sync_todo();},LV_EVENT_CLICKED,nullptr);
    /* The rows: the whole row is the tick's target. */
    const int AreaH=H-Top-HeadH-Top;
    TodoGap=sc(8);TodoRowH=(AreaH-(TodoRows-1)*TodoGap)/TodoRows;
    todo_area=clear_box(view,Pad,Top+HeadH,ContentW,AreaH);lv_obj_set_clickable(todo_area,true);
    lv_obj_set_gesture_bubble(todo_area,false);lv_obj_add_event_cb(todo_area,todo_swipe,LV_EVENT_GESTURE,nullptr);
    const lv_font_t *text_font=fit(&fq_font_dejavu_24),*due_font=fit(&fq_font_dejavu_20);
    const int ring=sc(36),mid=TodoRowH/2;
    for(int r=0;r<TodoRows;++r){
        auto *row=todo_row[r]=lv_button_create(todo_area);flat(row,Card);lv_obj_set_pos(row,0,r*(TodoRowH+TodoGap));lv_obj_set_size(row,ContentW,TodoRowH);
        lv_obj_set_style_radius(row,sc(16),0);lv_obj_set_style_bg_color(row,lv_color_hex(RailOn),LV_STATE_PRESSED);
        lv_obj_add_event_cb(row,todo_row_pressed,LV_EVENT_CLICKED,slot_data(r));
        auto *circle=todo_ring[r]=box(row,sc(28),mid-ring/2,ring,ring,ring/2,Card);lv_obj_set_style_border_width(circle,3,0);
        lv_obj_set_style_border_color(circle,lv_color_hex(Line),0);lv_obj_set_clickable(circle,false);
        todo_tick[r]=glyph(circle,"lc:e06c",ring/2-3,ring/2-3,sc(24),Bg);
        todo_star[r]=glyph(row,"lc:e176",sc(84)+sc(14),mid,sc(26),Amber);
        const int text_y=mid-lv_font_get_line_height(text_font)/2;
        todo_text[r]=label(row,"",sc(84),text_y,ContentW-sc(84)-sc(250),text_font,Text);
        lv_label_set_long_mode(todo_text[r],LV_LABEL_LONG_DOT);lv_obj_set_height(todo_text[r],lv_font_get_line_height(text_font));
        todo_due[r]=label(row,"",ContentW-sc(28)-sc(200),0,sc(200),due_font,Muted);lv_obj_set_style_text_align(todo_due[r],LV_TEXT_ALIGN_RIGHT,0);
        lv_obj_set_y(todo_due[r],text_y+ascent(todo_text[r])-ascent(todo_due[r]));  /* on the title's baseline */
        for(auto *child:{todo_text[r],todo_due[r]})lv_obj_set_clickable(child,false);
        lv_obj_set_hidden(row,true);
        bsp_display_cull_children(row);
    }
#if __has_include("bsp/label_run.h")
    for(auto code:{LV_EVENT_COVER_CHECK,LV_EVENT_DRAW_MAIN,LV_EVENT_DRAW_POST_END})lv_obj_add_event_cb(view,todo_draw_list,code,nullptr);
#endif
    todo_empty=clear_box(todo_area,0,0,ContentW,AreaH);lv_obj_set_clickable(todo_empty,false);
    todo_empty_icon=glyph(todo_empty,ViewIcons[ViewTodo],ContentW/2,sc(150),sc(72),Line);
    todo_empty_title=label(todo_empty,"",0,sc(210),ContentW,fit(&fq_font_dejavu_bold_24),Muted);lv_obj_set_style_text_align(todo_empty_title,LV_TEXT_ALIGN_CENTER,0);
    todo_empty_hint=label(todo_empty,"",sc(60),sc(252),ContentW-sc(120),fit(&fq_font_dejavu_20),Dim);lv_obj_set_style_text_align(todo_empty_hint,LV_TEXT_ALIGN_CENTER,0);
}

/* ---- Rail and frame ------------------------------------------------------------------------------ */
/* The rail: one button per entry the host chose (screens and shortcuts to a page), at most seven. */
/* Local styles set only when they differ: each set marks the widget for redraw, even with the same value, and a view
   change then drew the whole rail again for the two buttons that change. */
void set_bg_opa(lv_obj_t *object,lv_opa_t opa) {
    lv_style_value_t now;
    if(lv_obj_get_local_style_prop(object,LV_STYLE_BG_OPA,&now,0)==LV_STYLE_RES_FOUND&&now.num==opa)return;
    lv_obj_set_style_bg_opa(object,opa,0);
}
void set_text_color(lv_obj_t *object,uint32_t color) {
    lv_style_value_t now;
    if(lv_obj_get_local_style_prop(object,LV_STYLE_TEXT_COLOR,&now,0)==LV_STYLE_RES_FOUND&&lv_color_eq(now.color,lv_color_hex(color)))return;
    lv_obj_set_style_text_color(object,lv_color_hex(color),0);
}
void refresh_rail() {
    if(!rail_items)return;
    const auto context=deck_model_context();
    int active=-1;
    for(int i=0;i<rail_count&&active<0;++i)
        if(rail_list[i].kind==4&&view==ViewKeys&&!strcmp(rail_list[i].profile,context.profile)&&!strcmp(rail_list[i].page,context.page))active=i;
    for(int i=0;i<rail_count&&active<0;++i)if(view_of(rail_list[i].kind)==view)active=i;
    for(int i=0;i<rail_count;++i) {
        set_bg_opa(rail_btn[i],i==active?LV_OPA_COVER:LV_OPA_TRANSP);
        if(rail_gl[i])set_text_color(rail_gl[i],i==active?Text:Dim);
        if(lv_obj_t *caption=lv_obj_get_child(rail_btn[i],1))set_text_color(caption,i==active?Soft:Dim);
    }
    if(rail_marker){lv_obj_set_hidden(rail_marker,active<0);if(active>=0)lv_obj_set_y(rail_marker,RailTop+active*rail_pitch+(rail_button_h-sc(36))/2);}
    update_rail_dot();
}
void update_tile_cuts();
void set_view(int next) {
    if(next<0||next>=ViewCount)return;
    confirm_stop();  /* a hold on a confirm key does not outlive the screen it was made on */
    if(next!=view)wait_release_all();  /* nor does any other touch: a hidden key would still get its click */
    pictures_hold();
    const int before=view;view=next;
    /* Hiding or showing the keys marks their area for redraw, which is not a change to the keys: their picture stays. */
    const bool fresh=shown_picture&&!shown_stale;
    /* Opened before its picture is made (just left, or just changed), a full screen is drawn in strips instead. */
    const bool in_strips=before!=view&&!drawer_open()&&idle_running()&&lv_screen_active()==screen&&(view==ViewKeys?!fresh:view_needs_strips());
    if(in_strips)marks_off(screen);
    for(int i=0;i<ViewCount;++i)lv_obj_set_hidden(views[i],i!=view||drawer_open());
    shown_stale=!fresh;
    /* The keys come back as the picture of the shown page (kept for swipes) when nothing on it changed since: one DMA2D
       copy in place of drawing every key, so the frame fits a scan. LVGL draws the rest of the screen as usual. */
    if(view==ViewKeys&&before!=ViewKeys&&!drag.on&&fresh){
        lv_area_t box;lv_obj_get_coords(keys_area,&box);bsp_display_show_picture(K->area,&box,lv_color_hex(Bg),shown_picture,box.x1);}
    if(view==ViewT3&&!t3_open_id[0]&&(t3_dirty||t3_version!=deck_model_t3_version()))build_t3();
    if(view==ViewTodo&&before!=ViewTodo){todo_settling=false;sync_todo();}
    if(in_strips){lv_obj_update_layout(views[view]);marks_on(screen);}
    refresh_rail();
    lv_obj_update_layout(views[view]);
    update_tile_cuts();
    if(before!=view)pictures_open();
    if(in_strips)draw_in_strips(views[view]);
}
/* A short light on a rail button that ran something, so the tap is seen. */
void flash_rail(int index) {
    auto *button=rail_btn[index];if(!button)return;
    lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);lv_obj_set_style_bg_color(button,lv_color_hex(OkBg),0);
    lv_timer_t *back=lv_timer_create([](lv_timer_t *timer){auto *target=static_cast<lv_obj_t*>(lv_timer_get_user_data(timer));
        if(lv_obj_is_valid(target)){lv_obj_set_style_bg_color(target,lv_color_hex(RailOn),0);refresh_rail();}lv_timer_delete(timer);},400,button);
    lv_timer_set_repeat_count(back,1);
}
void rail_pressed(lv_event_t *event) {
    const int index=slot_of(event);
    if(index<0||index>=rail_count||deck_model_locked())return;
    if(!t3_open_id[0])cancel_resume();
    const int screen_of=view_of(rail_list[index].kind);
    if(screen_of<0&&!deck_model_host_linked(HostTimeoutMs))return;  /* nobody on the PC would act on it */
    char line[40];
    snprintf(line,sizeof(line),"{\"type\":\"rail\",\"i\":%d}",index);
    if(screen_of>=0) {
        /* Which screen shows: the host reads the mixer often only for its screen, and counts the tap as activity. */
        char shown[32];snprintf(shown,sizeof(shown),"{\"type\":\"view\",\"v\":%d}",screen_of);deck_model_queue_line(shown);
        /* Keys while the keys already show: back to the page before a shortcut (or the first page). Without
           this the tap changed nothing after a shortcut, and the keys button seemed dead. */
        if(screen_of==ViewKeys&&view==ViewKeys)deck_model_queue_line(line);
        set_view(screen_of);return;
    }
    deck_model_queue_line(line);
    if(rail_list[index].kind==5){flash_rail(index);return;}  /* runs steps on the PC: the screen stays */
    set_view(ViewKeys);
}
lv_obj_t *counter(lv_obj_t *parent,int x,int y);
void counts();
void build_rail() {
    deck_rail_item_t latest[DECK_RAIL_MAX]{};
    int count=deck_model_rail(latest,DECK_RAIL_MAX);
    rail_version=deck_model_rail_version();
    if(count==0)for(int k=0;k<4;++k)latest[count++].kind=static_cast<uint8_t>(k);  /* an older host: the four screens */
    bool has_keys=false;for(int i=0;i<count;++i)has_keys=has_keys||latest[i].kind==0;
    if(!has_keys&&count<DECK_RAIL_MAX){memmove(&latest[1],&latest[0],sizeof(latest[0])*static_cast<size_t>(count));latest[0]=deck_rail_item_t{};++count;}
    memcpy(rail_list,latest,sizeof(rail_list));rail_count=count;rail_t3=-1;
    lv_obj_clean(rail_items);memset(rail_btn,0,sizeof(rail_btn));memset(rail_gl,0,sizeof(rail_gl));
    /* The buttons share the rail's height down to the clock, at most RailPitch apart; each has its name under the icon. */
    rail_pitch=LV_MIN(RailPitch,(H-122-RailTop)/LV_MAX(count,1));rail_button_h=rail_pitch-sc(8);
    const bool captions=rail_button_h>=sc(56);
    rail_marker=box(rail_items,0,RailTop+(rail_button_h-sc(36))/2,sc(4),sc(36),sc(2),Accent);
    const int x=sc(8),width=Rail-2*x,icon_y=captions?rail_button_h/2-sc(9):rail_button_h/2;
    for(int i=0;i<count;++i) {
        auto *button=rail_btn[i]=lv_button_create(rail_items);flat(button,RailOn);
        lv_obj_set_pos(button,x,RailTop+i*rail_pitch);lv_obj_set_size(button,width,rail_button_h);lv_obj_set_style_radius(button,sc(16),0);
        const int screen_of=view_of(rail_list[i].kind);
        const char *icon=screen_of>=0?ViewIcons[screen_of]:rail_list[i].icon;
        rail_gl[i]=glyph(button,icon,width/2,icon_y,sc(28),Dim);
        if(!rail_gl[i])rail_gl[i]=glyph(button,ViewIcons[0],width/2,icon_y,sc(28),Dim);
        if(captions){
            char caption[40];
            if(screen_of>=0)snprintf(caption,sizeof(caption),"%s",ViewCaptions[screen_of]);
            else if(rail_list[i].kind==4)title_case(rail_list[i].page,caption,sizeof(caption));
            else snprintf(caption,sizeof(caption),"Run");
            auto *name=label(button,caption,sc(2),icon_y+sc(20),width-sc(4),&fq_font_dejavu_16,Dim);
            lv_obj_set_style_text_align(name,LV_TEXT_ALIGN_CENTER,0);lv_obj_set_clickable(name,false);
        }
        lv_obj_add_event_cb(button,rail_pressed,LV_EVENT_CLICKED,slot_data(i));
        if(rail_list[i].kind==ViewT3)rail_t3=i;
    }
    t3_badge=rail_t3>=0?counter(rail_items,Rail-39,RailTop+rail_t3*rail_pitch+2):nullptr;
    rail_dot=rail_t3>=0?box(rail_items,x+width-sc(20),RailTop+rail_t3*rail_pitch+sc(6),sc(13),sc(13),sc(7),Amber):nullptr;
    refresh_rail();counts();
}
void hide_when_linked(lv_obj_t *object,int32_t linked) {lv_obj_set_hidden(object,linked==1);}
void dim_when_unlinked(lv_obj_t *area,int32_t linked) {lv_obj_set_style_opa(area,linked==1?LV_OPA_COVER:LV_OPA_40,0);}
/* A card over a cockpit screen, and the screen dimmed, while the PC does not answer. */
void add_offline_card(lv_obj_t *area) {
    const int width=sc(600);
    auto *card=box(lv_obj_get_parent(area),Pad+(ContentW-width)/2,H/2-sc(80),width,sc(150),sc(22),WarnBg);
    lv_obj_set_style_border_width(card,2,0);lv_obj_set_style_border_color(card,lv_color_hex(Amber),0);
    auto *title=label(card,"PC not connected",0,sc(34),width,fit(&fq_font_dejavu_bold_28),Amber);lv_obj_set_style_text_align(title,LV_TEXT_ALIGN_CENTER,0);
    auto *hint=label(card,"Start Tessera on the PC, or check the USB cable",0,sc(86),width,fit(&fq_font_dejavu_20),Soft);lv_obj_set_style_text_align(hint,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_bind_int(card,link_subject,hide_when_linked);lv_obj_bind_int(area,link_subject,dim_when_unlinked);
}
/* ---- About sheet: a long press on the logo shows the firmware, the PC link and a brightness slider. ---- */
lv_obj_t *about=nullptr;
void close_about() {if(about)lv_obj_delete(about);about=nullptr;}
void show_link(lv_obj_t *line,int32_t linked) {
    lv_label_set_text(line,linked==1?"PC connected":"PC not connected");set_color(line,LV_STYLE_TEXT_COLOR,linked==1?Accent:Amber);
}
void about_tapped(lv_event_t *event) {if(lv_event_get_target(event)==about)close_about();}  /* outside the card */
/* The Wi-Fi line (link_commands.c); the native UI tests have no Wi-Fi, and this empty one hides the line there. */
extern "C" __attribute__((weak)) int link_wifi_line(char *out,size_t size) {if(size)out[0]='\0';return -1;}
void show_wifi(lv_timer_t *timer) {
    auto *line=static_cast<lv_obj_t*>(lv_timer_get_user_data(timer));
    char text[96];
    const int state=link_wifi_line(text,sizeof(text));  /* 2 connected, 3 failed (wifi_service.h) */
    if(!strcmp(lv_label_get_text(line),text))return;  /* unchanged: no restyle, no redraw */
    lv_label_set_text(line,text);
    set_color(line,LV_STYLE_TEXT_COLOR,state==2?Accent:state==3?Amber:Soft);
}
void wifi_line_gone(lv_event_t *event) {lv_timer_delete(static_cast<lv_timer_t*>(lv_event_get_user_data(event)));}
void brightness_moved(lv_event_t *event) {
    auto *slider=static_cast<lv_obj_t*>(lv_event_get_target(event));
    /* Every step lights the panel; the level is saved (and the host told) once, when the finger lifts. */
    deck_model_request_brightness(lv_slider_get_value(slider),lv_event_get_code(event)==LV_EVENT_RELEASED);
}
void open_about(lv_event_t *) {
    if(about||deck_model_locked())return;
    about=lv_obj_create(screen);flat(about,Bg);lv_obj_set_style_bg_opa(about,LV_OPA_70,0);lv_obj_set_pos(about,0,0);lv_obj_set_size(about,W,H);
    lv_obj_add_event_cb(about,about_tapped,LV_EVENT_CLICKED,nullptr);
    const int CardW=sc(560),left=sc(32);
    auto *card=box(about,Rail+(W-Rail-CardW)/2,(H-sc(330))/2,CardW,sc(330),sc(22),Card);lv_obj_set_clickable(card,true);
    lv_obj_set_style_border_width(card,2,0);lv_obj_set_style_border_color(card,lv_color_hex(Line),0);
    label(card,"Tessera",left,sc(24),CardW-2*left,fit(&fq_font_dejavu_bold_28),Text);
    char version[48];snprintf(version,sizeof(version),"Firmware %s",firmware_version);
    label(card,version,left,sc(70),CardW-2*left,fit(&fq_font_dejavu_20),Soft);
    lv_obj_bind_int(label(card,"",left,sc(102),CardW-2*left,fit(&fq_font_dejavu_20),Accent),link_subject,show_link);
    auto *wifi=label(card,"",left,sc(134),CardW-2*left,fit(&fq_font_dejavu_20),Soft);  /* refreshed every second */
    auto *wifi_timer=lv_timer_create(show_wifi,1000,wifi);show_wifi(wifi_timer);
    lv_obj_add_event_cb(wifi,wifi_line_gone,LV_EVENT_DELETE,wifi_timer);
    /* The slider and the percentage share one subject: a drag updates the number with no code of ours. */
    lv_subject_set_int(brightness_subject,deck_model_brightness());
    label(card,"Brightness",left,sc(196),CardW-sc(160),fit(&fq_font_dejavu_20),Soft);
    auto *level=label(card,"",CardW-sc(128),sc(196),sc(100),fit(&fq_font_dejavu_20),Text);lv_obj_set_style_text_align(level,LV_TEXT_ALIGN_RIGHT,0);
    lv_label_bind_text(level,brightness_subject,"%d %%");
    auto *slider=lv_slider_create(card);lv_obj_set_pos(slider,sc(40),sc(254));lv_obj_set_size(slider,CardW-sc(80),sc(20));
    lv_slider_set_range(slider,1,100);lv_slider_bind_value(slider,brightness_subject);
    lv_obj_set_style_bg_color(slider,lv_color_hex(Line),LV_PART_MAIN);lv_obj_set_style_bg_color(slider,lv_color_hex(Accent),LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider,lv_color_hex(Text),LV_PART_KNOB);lv_obj_set_style_pad_all(slider,sc(10),LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider,sc(20));  /* a fingertip, not a 20 px bar */
    for(auto code:{LV_EVENT_VALUE_CHANGED,LV_EVENT_RELEASED})lv_obj_add_event_cb(slider,brightness_moved,code,nullptr);
}

/* ---- Panel lock: the logo turns into a lock badge; holding it LockHoldMs unlocks and tells the host. ---- */
lv_obj_t *logo=nullptr,*lock_badge=nullptr,*lock_ring=nullptr;
uint32_t lock_pressed_at=0;
void lock_touched(lv_event_t *) {lock_pressed_at=millis();}
void update_lock() {
    const int locked=deck_model_locked()?1:0;
    if(locked&&lv_subject_get_int(lock_subject)!=1)close_about();
    lv_subject_set_int(lock_subject,locked);  /* the logo and the lock badge follow */
    const bool holding=locked&&lv_obj_has_state(lock_badge,LV_STATE_PRESSED);
    const uint32_t held=holding?millis()-lock_pressed_at:0;
    lv_arc_set_value(lock_ring,static_cast<int32_t>(held>=LockHoldMs?100:held*100/LockHoldMs));
    if(held<LockHoldMs)return;
    deck_model_set_locked(false);deck_model_queue_line("{\"type\":\"unlocked\"}");
    wait_release_all();  /* the same touch must not tap what shows next */
}

/* The keys fade while the panel is locked (a pill says how to unlock) and, less, while no PC answers. */
lv_obj_t *lock_pill=nullptr,*keys_veil=nullptr;
/* Locked or without the PC, a veil in the background colour dims the keys: one rectangle blended over them, where an
 * opacity on keys_area would draw the whole key area into a layer on every redraw. The veil takes no touches. */
void dim_keys() {
    if(!keys_veil)return;
    const bool locked=lock_subject&&lv_subject_get_int(lock_subject)==1,linked=link_subject&&lv_subject_get_int(link_subject)==1;
    const lv_opa_t veil=locked?LV_OPA_70:linked?LV_OPA_TRANSP:LV_OPA_40;
    lv_obj_set_hidden(keys_veil,veil==LV_OPA_TRANSP);
    if(lv_obj_get_style_bg_opa(keys_veil,LV_PART_MAIN)!=veil&&veil!=LV_OPA_TRANSP)lv_obj_set_style_bg_opa(keys_veil,veil,0);
    if(lock_pill)lv_obj_set_hidden(lock_pill,!locked);
}
void update_link() {
    const int linked=deck_model_host_linked(HostTimeoutMs)?1:0;
    if(linked==lv_subject_get_int(link_subject))return;
    lv_subject_set_int(link_subject,linked);  /* the rail's NO PC, the About line, the offline cards and the dimming follow */
    if(linked){
        t3_dirty=true;sync_stats();
        if(t3_open_id[0])t3_request_open();  /* a host that starts again has forgotten which thread is open */
        return;
    }
    for(auto *summary:{t3_summary,stats_summary}){lv_label_set_text(summary,"PC not connected");lv_obj_set_style_text_color(summary,lv_color_hex(Amber),0);}
}
/* Title on the left, a one-line summary on the right. */
lv_obj_t *head(lv_obj_t *parent,const char *title,lv_obj_t **summary) {
    auto *name=label(parent,title,Pad,Top-sc(2),ContentW/2,fit(&fq_font_dejavu_bold_28),Text);
    *summary=label(parent,"",Pad+ContentW/2,0,ContentW/2,fit(&fq_font_dejavu_20),Muted);
    lv_obj_set_y(*summary,Top-sc(2)+ascent(name)-ascent(*summary));  /* on the title's baseline */
    lv_obj_set_style_text_align(*summary,LV_TEXT_ALIGN_RIGHT,0);
    return name;
}
/* Discord voice. Keep faders alive across speaker changes, pin user ID during drags, and store state in PSRAM. */
EXT_RAM_BSS_ATTR deck_discord_t voice{};
EXT_RAM_BSS_ATTR deck_discord_t voice_next{};
lv_obj_t *voice_area=nullptr,*voice_cards=nullptr,*voice_title=nullptr,*voice_action[7]{},*voice_caption[7]{};
lv_obj_t *voice_card[DECK_DISCORD_MAX]{},*voice_name[DECK_DISCORD_MAX]{},*voice_level[DECK_DISCORD_MAX]{};
lv_obj_t *voice_zone[DECK_DISCORD_MAX]{},*voice_fill[DECK_DISCORD_MAX]{},*voice_knob[DECK_DISCORD_MAX]{};
int voice_track_h=0;
uint32_t voice_sent[DECK_DISCORD_MAX]{},voice_hold[DECK_DISCORD_MAX]{},voice_readout_at[DECK_DISCORD_MAX]{},discord_version=0;
bool voice_dragging[DECK_DISCORD_MAX]{},voice_synced=false;
char voice_drag_id[DECK_DISCORD_MAX][21]{};

void draw_voice_slot(int i,bool dragging=false) {
    const auto &user=voice.users[i];
    const int fill=voice_track_h*user.level/200,knob_h=sc(40);
    lv_obj_set_y(voice_fill[i],voice_track_h-fill);lv_obj_set_height(voice_fill[i],fill);
    lv_obj_set_hidden(voice_fill[i],fill<4);
    set_color(voice_fill[i],LV_STYLE_BG_COLOR,user.speaking?Accent:Cyan);
    lv_obj_set_y(voice_knob[i],LV_CLAMP(0,voice_track_h-fill-knob_h/2,voice_track_h-knob_h));
    if(dragging&&millis()-voice_readout_at[i]<125)return;
    voice_readout_at[i]=millis();
    char text[12];
    snprintf(text,sizeof(text),"%d %%",user.level);
    if(strcmp(lv_label_get_text(voice_level[i]),text))lv_label_set_text(voice_level[i],text);
    set_color(voice_level[i],LV_STYLE_TEXT_COLOR,user.speaking?Accent:Text);
}
void voice_pressed(lv_event_t *event) {
    const int i=slot_of(event);
    if(i<0||i>=7||deck_model_locked()||!deck_model_host_linked(HostTimeoutMs)||!voice.ready)return;
    const char *actions[]={"mute","deaf","leave","next","join","join","join"};
    char line[96];
    if(i>=4)snprintf(line,sizeof(line),"{\"type\":\"discord\",\"do\":\"join\",\"level\":%d}",i-4);
    else snprintf(line,sizeof(line),"{\"type\":\"discord\",\"do\":\"%s\"}",actions[i]);
    deck_model_queue_line(line);
}
void voice_touch(lv_event_t *event) {
    const int i=slot_of(event);
    const auto code=lv_event_get_code(event);
    if(code==LV_EVENT_PRESS_LOST){
        if(i>=0&&i<DECK_DISCORD_MAX){voice_dragging[i]=false;voice_drag_id[i][0]='\0';}
        return;
    }
    auto *indev=lv_indev_active();
    if(i<0||i>=voice.count||!indev||deck_model_locked()||!deck_model_host_linked(HostTimeoutMs)||!voice.ready)return;
    const bool released=code==LV_EVENT_RELEASED;
    if(code==LV_EVENT_PRESSED){
        voice_dragging[i]=true;
        memcpy(voice_drag_id[i],voice.users[i].id,sizeof(voice_drag_id[i]));
    } else if(released) {
        voice_dragging[i]=false;
    }
    lv_point_t point;lv_area_t area;
    lv_indev_get_point(indev,&point);lv_obj_get_coords(voice_zone[i],&area);
    const int span=area.y2-area.y1;
    if(span<=0)return;
    int level=(area.y2-point.y)*200/span;
    level=level<0?0:level>200?200:level;
    voice_hold[i]=millis()+1500;
    const char *uid=voice_drag_id[i][0]?voice_drag_id[i]:voice.users[i].id;
    if(released)voice_drag_id[i][0]='\0';
    if(level==voice.users[i].level&&!released){
        if(millis()-voice_readout_at[i]>=125)draw_voice_slot(i);
        return;
    }
    voice.users[i].level=level;draw_voice_slot(i,!released);
    if(!released&&millis()-voice_sent[i]<60)return;
    voice_sent[i]=millis();
    char line[100];
    snprintf(line,sizeof(line),"{\"type\":\"discord\",\"do\":\"volume\",\"id\":\"%s\",\"level\":%d}",uid,level);
    deck_model_queue_line(line);
}
void build_discord(lv_obj_t *parent) {
    head(parent,"Discord",&voice_title);
    const int gap=sc(12),row=sc(58),area_h=H-Top-HeadH;
    voice_area=clear_box(parent,Pad,Top+HeadH,ContentW,area_h);
    const lv_font_t *btn_font=fit(&fq_font_dejavu_20);
    for(int i=0;i<7;++i){
        const int n=i<4?4:3,w=(ContentW-(n-1)*gap)/n;
        auto *b=voice_action[i]=lv_button_create(voice_area);flat(b,i==2?AlertBg:Card);
        lv_obj_set_pos(b,(i%4)*(w+gap),i<4?0:area_h-Top-row);
        lv_obj_set_size(b,w,row);lv_obj_set_style_radius(b,sc(14),0);
        lv_obj_set_style_bg_color(b,lv_color_hex(RailOn),LV_STATE_PRESSED);
        auto *caption=voice_caption[i]=label(b,"",0,0,w-sc(12),btn_font,Text);
        lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
        lv_label_set_long_mode(caption,LV_LABEL_LONG_DOT);lv_obj_set_height(caption,lv_font_get_line_height(btn_font));
        lv_obj_center(caption);
        lv_obj_add_event_cb(b,voice_pressed,LV_EVENT_CLICKED,slot_data(i));
        lv_obj_set_hidden(b,true);
    }
    const int card_w=(ContentW-5*gap)/6,cards_y=row+gap,card_h=area_h-Top-row-gap-cards_y;
    const int zone_w=LV_MIN(sc(110),card_w-sc(12)),zone_y=sc(56),bar=sc(22),knob_w=LV_MIN(sc(76),zone_w-sc(8)),knob_h=sc(40);
    voice_track_h=card_h-sc(114);
    voice_cards=clear_box(voice_area,0,cards_y,ContentW,card_h);
    const lv_font_t *name_font=fit(&fq_font_dejavu_20);
    for(int i=0;i<DECK_DISCORD_MAX;++i){
        auto *card=voice_card[i]=box(voice_cards,i*(card_w+gap),0,card_w,card_h,sc(16),Card);
        voice_level[i]=label(card,"",0,sc(14),card_w,fit(&fq_font_dejavu_bold_24),Text);
        lv_obj_set_style_text_align(voice_level[i],LV_TEXT_ALIGN_CENTER,0);
        auto *zone=voice_zone[i]=clear_box(card,(card_w-zone_w)/2,zone_y,zone_w,voice_track_h);
        lv_obj_set_clickable(zone,true);
        box(zone,(zone_w-bar)/2,0,bar,voice_track_h,bar/2,Bg);
        voice_fill[i]=box(zone,(zone_w-bar)/2,0,bar,voice_track_h,bar/2,Cyan);
        voice_knob[i]=box(zone,(zone_w-knob_w)/2,0,knob_w,knob_h,sc(12),Text);
        for(auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED,LV_EVENT_PRESS_LOST})
            lv_obj_add_event_cb(zone,voice_touch,code,slot_data(i));
        voice_name[i]=label(card,"",sc(6),card_h-sc(44),card_w-sc(12),name_font,Soft);
        lv_obj_set_style_text_align(voice_name[i],LV_TEXT_ALIGN_CENTER,0);
        lv_label_set_long_mode(voice_name[i],LV_LABEL_LONG_DOT);
        lv_obj_set_height(voice_name[i],lv_font_get_line_height(name_font));
        lv_obj_set_hidden(card,true);
    }
}
void sync_discord() {
    deck_model_discord(&voice_next);
    const uint32_t now=millis();
    const bool first=!voice_synced;
    const char *title=voice_next.title[0]?voice_next.title:"Waiting for the host";
    if(first||strcmp(lv_label_get_text(voice_title),title))lv_label_set_text(voice_title,title);

    char page[40];snprintf(page,sizeof(page),"Next  %d/%d",voice_next.page,voice_next.pages);
    const char *captions[]={voice_next.mute?"Unmute":"Mute",voice_next.deaf?"Undeafen":"Deafen","Leave",page,
                            voice_next.channels[0],voice_next.channels[1],voice_next.channels[2]};
    for(int i=0;i<7;++i){
        const bool hide=!voice_next.ready||!captions[i][0]||(i==3&&voice_next.pages<2);
        if(first||lv_obj_is_hidden(voice_action[i])!=hide)lv_obj_set_hidden(voice_action[i],hide);
        if(!hide&&strcmp(lv_label_get_text(voice_caption[i]),captions[i]))lv_label_set_text(voice_caption[i],captions[i]);
    }
    if(first||voice.mute!=voice_next.mute)set_color(voice_action[0],LV_STYLE_BG_COLOR,voice_next.mute?AlertBg:Card);
    if(first||voice.deaf!=voice_next.deaf)set_color(voice_action[1],LV_STYLE_BG_COLOR,voice_next.deaf?AlertBg:Card);
    if(first||voice.self_speaking!=voice_next.self_speaking)set_color(voice_caption[0],LV_STYLE_TEXT_COLOR,voice_next.self_speaking?Accent:Text);

    for(int i=0;i<DECK_DISCORD_MAX;++i){
        const bool hide=i>=voice_next.count;
        const bool was_hidden=lv_obj_is_hidden(voice_card[i]);
        if(first||was_hidden!=hide)lv_obj_set_hidden(voice_card[i],hide);
        if(hide){
            voice_hold[i]=0;voice_dragging[i]=false;voice_drag_id[i][0]='\0';
            continue;
        }
        const auto &user=voice_next.users[i];
        const bool same_user=!first&&i<voice.count&&!strcmp(voice.users[i].id,user.id);
        if(!same_user){voice_hold[i]=0;voice_dragging[i]=false;}
        if(voice_hold[i]&&static_cast<int32_t>(now-voice_hold[i])>=0)voice_hold[i]=0;
        const bool held=voice_dragging[i]||voice_hold[i]!=0;
        if(first||was_hidden||!same_user||strcmp(lv_label_get_text(voice_name[i]),user.name))
            lv_label_set_text(voice_name[i],user.name);
        if(first||was_hidden||!same_user||voice.users[i].speaking!=user.speaking)
            set_color(voice_name[i],LV_STYLE_TEXT_COLOR,user.speaking?Accent:Soft);
        const int keep_level=held?voice.users[i].level:user.level;
        const bool need_draw=first||was_hidden||!same_user||voice.users[i].speaking!=user.speaking||voice.users[i].level!=keep_level;
        voice.users[i]=user;
        voice.users[i].level=keep_level;
        if(need_draw)draw_voice_slot(i,voice_dragging[i]);
    }
    memcpy(voice.title,voice_next.title,sizeof(voice.title));
    memcpy(voice.channels,voice_next.channels,sizeof(voice.channels));
    voice.ready=voice_next.ready;voice.mute=voice_next.mute;voice.deaf=voice_next.deaf;
    voice.self_speaking=voice_next.self_speaking;voice.page=voice_next.page;voice.pages=voice_next.pages;
    voice.count=voice_next.count;
    voice_synced=true;
    discord_version=deck_model_discord_version();
}

#include "spotify.inc"

uint32_t mix(uint32_t from,uint32_t to,float t) {
    auto channel=[&](int shift){return static_cast<uint32_t>(((from>>shift)&0xFF)+(static_cast<int>((to>>shift)&0xFF)-static_cast<int>((from>>shift)&0xFF))*t+.5f)&0xFF;};
    return channel(16)<<16|channel(8)<<8|channel(0);
}
/* The clock's tiles: the same hue, pushed away from grey so it reads deeper without going dark. */
uint32_t vivid(uint32_t c) {
    const float r=(c>>16)&0xFF,g=(c>>8)&0xFF,b=c&0xFF,grey=.3f*r+.59f*g+.11f*b;
    auto push=[&](float v){v=grey+(v-grey)*1.6f;return static_cast<uint32_t>(v<0?0:v>255?255:v+.5f);};
    return push(r)<<16|push(g)<<8|push(b);
}
/* The brand gradient: mint -> cyan -> purple, t in 0..1. */
uint32_t sweep(float t) {return t<.5f?mix(Accent,Cyan,t*2):mix(Cyan,Purple,(t-.5f)*2);}

/* The Tessera mark: a 3x3 mosaic on the brand gradient; the top-right tile has broken loose. */
void make_logo(lv_obj_t *parent,int x,int y) {
    const int Tile=sc(13),Space=sc(3);
    for(int row=0;row<3;++row)for(int col=0;col<3;++col) {
        if(row==0&&col==2)continue;
        box(parent,x+col*(Tile+Space),y+sc(4)+row*(Tile+Space),Tile,Tile,sc(4),sweep((row+col)/4.f));
    }
    box(parent,x+sc(34),y,sc(12),sc(12),sc(4),Amber);
}

/* ---- Ambient clock: a big clock built from brand-gradient tiles, the date and a host-supplied line. ---- */
lv_obj_t *ambient,*ambient_clock,*ambient_date,*ambient_line,*ambient_icon;
int ambient_clock_y=0;
const char *weather_shown="";  /* the icon on the clock now, for the tests */
/* The host sends words ("12 C, Light rain - Oslo"), not a code: the first word that matches picks the icon.
 * Precipitation goes before cloud, so "Rain showers" is rain and "Snow showers" is snow; the host adds "night"
 * after sunset at the place, so a clear night shows the moon. */
void show_weather_icon(const char *line) {
    static const struct {const char *word,*icon;uint32_t color;} Icons[]={{"thunder","lc:e08c",Purple},{"hail","lc:e08b",Text},
        {"snow","lc:e090",Text},{"drizzle","lc:e08a",Cyan},{"rain","lc:e08e",Cyan},{"shower","lc:e08e",Cyan},
        {"fog","lc:e214",Soft},{"overcast","lc:e088",Soft},{"cloudy night","lc:e215",Text},{"night","lc:e11e",Text},{"cloud","lc:e216",Amber},{"clear","lc:e178",Amber}};
    char lower[DECK_AMBIENT_MAX+1];size_t n=0;
    for(;n<DECK_AMBIENT_MAX&&line[n];++n)lower[n]=static_cast<char>(tolower(static_cast<unsigned char>(line[n])));
    lower[n]='\0';
    if(char *city=strstr(lower," - "))*city='\0';  /* "12 C, Light rain - Oslo": the place is not the weather */
    char packed[5]{};weather_shown="";
    for(const auto& item:Icons)if(strstr(lower,item.word)&&deck_lucide_glyph(item.icon,packed)){set_color(ambient_icon,LV_STYLE_TEXT_COLOR,item.color);weather_shown=item.icon;break;}
    lv_label_set_text(ambient_icon,packed);
    lv_obj_set_hidden(ambient_icon,!packed[0]);
}
char ambient_time[12]="";uint32_t ambient_seen=0;lv_obj_t *ambient_meridiem=nullptr;
const char *const DigitGlyphs[11][7]={
    {"01110","10001","10011","10101","11001","10001","01110"},{"00100","01100","00100","00100","00100","00100","01110"},
    {"01110","10001","00001","00010","00100","01000","11111"},{"11110","00001","00001","01110","00001","00001","11110"},
    {"00010","00110","01010","10010","11111","00010","00010"},{"11111","10000","11110","00001","00001","10001","01110"},
    {"00110","01000","10000","11110","10001","10001","01110"},{"11111","00001","00010","00100","01000","01000","01000"},
    {"01110","10001","10001","01110","10001","10001","01110"},{"01110","10001","10001","01111","00001","00010","01100"},
    {"0","0","1","0","1","0","0"}};
void draw_big_clock(const char *text,const char *meridiem) {
    const bool twelve=meridiem[0]!='\0';
    const int Dot=twelve?34:38,Pitch=twelve?39:44,Space=twelve?26:30,Gap=sc(20);  /* Gap: digits to AM/PM; about 1030 px wide */
    lv_obj_clean(ambient_clock);
    lv_label_set_text(ambient_meridiem,meridiem);lv_obj_update_layout(ambient_meridiem);
    const int suffix=twelve?Gap+lv_obj_get_width(ambient_meridiem):0;
    int glyphs=0;for(const char *c=text;*c;++c)++glyphs;
    /* Two passes: measure the tiles that are lit (a "1" leaves its outer columns empty), then draw them centred. */
    int left=W,right=0;
    auto tiles=[&](int x0,bool draw) {
        int x=x0,index=0;
        for(const char *c=text;*c;++c,++index) {
            const int digit=*c==':'?10:(*c>='0'&&*c<='9'?*c-'0':-1);
            const int columns=*c==':'?1:5;
            if(digit>=0)for(int row=0;row<7;++row)for(int col=0;col<columns;++col) {
                if(DigitGlyphs[digit][row][col]!='1')continue;
                const int at=x+col*Pitch;
                if(draw)box(ambient_clock,at,row*Pitch,Dot,Dot,sc(7),vivid(sweep((index+col/5.f)/(glyphs>0?glyphs:1))));
                else{if(at<left)left=at;if(at+Dot>right)right=at+Dot;}
            }
            x+=columns*Pitch-(Pitch-Dot)+Space;
        }
    };
    tiles(0,false);
    /* The clock stays on for hours: it drifts a few pixels each minute so no tile burns in at one place. */
    const char *shown=time_service_time_text();const size_t length=strlen(shown);
    const int minute=length&&isdigit(static_cast<unsigned char>(shown[length-1]))?shown[length-1]-'0':0,drift_x=(minute%5)*3-6,drift_y=((minute/5)%2)*4-2;
    lv_obj_set_y(ambient_clock,ambient_clock_y+drift_y);
    const int shift=(W-(right-left)-suffix)/2-left+drift_x;
    tiles(shift,true);
    lv_obj_set_pos(ambient_meridiem,right+shift+Gap,ambient_clock_y+drift_y+7*Pitch-(Pitch-Dot)-ascent(ambient_meridiem)-sc(9));  /* on the digits' baseline */
}
lv_obj_t *boot=nullptr;  /* the boot screen, while it plays */
void show_ambient(bool on) {
    if(!ambient||on==(deck_model_screen()==DECK_SCREEN_AMBIENT))return;
    confirm_stop();wait_release_all();  /* a touch that is down now, on the clock or on a key, presses nothing on the next screen */
    deck_model_set_screen(on?DECK_SCREEN_AMBIENT:DECK_SCREEN_DECK);
    if(on){ambient_time[0]='\0';ambient_seen=0;}
    if(boot)return;  /* the boot screen loads the one asked for when it ends */
    /* Back on the deck, its screen comes from its picture as when the rail opens it. */
    const bool fresh=shown_picture&&!shown_stale;
    pictures_hold();
    lv_screen_load(on?ambient:screen);
    if(on)return;
    shown_stale=!fresh;
    update_tile_cuts();pictures_open();
    if(view==ViewKeys&&fresh&&!drawer_open()&&!drag.on){
        lv_area_t area;lv_obj_get_coords(keys_area,&area);
        bsp_display_show_picture(K->area,&area,lv_color_hex(Bg),shown_picture,area.x1);
    }
}
void ambient_touched(lv_event_t *) {
    if(deck_model_screen()!=DECK_SCREEN_AMBIENT)return;
    show_ambient(false);deck_model_note_touch_return();deck_model_request_wake();  /* the waking touch only wakes */
}
void build_ambient() {
    ambient=lv_obj_create(nullptr);flat(ambient,Bg);
    /* Clock (7 rows of 44 px), date and weather as one group, centred on the screen. */
    const int clock_h=7*44-6,date_h=lv_font_get_line_height(&fq_font_dejavu_34),group=clock_h+40+date_h+24+75;
    ambient_clock_y=(H-group)/2;
    ambient_clock=box(ambient,0,ambient_clock_y,W,clock_h,0,Bg);
    ambient_meridiem=label(ambient,"",0,0,LV_SIZE_CONTENT,fit(&fq_font_dejavu_bold_40),Soft);
    ambient_date=label(ambient,"",0,ambient_clock_y+clock_h+40,W,&fq_font_dejavu_34,Soft);lv_obj_set_style_text_align(ambient_date,LV_TEXT_ALIGN_CENTER,0);
    /* The weather: an icon and the host's line side by side, centred together. */
    auto *row=clear_box(ambient,0,ambient_clock_y+clock_h+40+date_h+24,W,LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);lv_obj_set_flex_align(row,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row,sc(16),0);
    const int grown=sc(60);
    ambient_icon=label(row,"",0,0,grown+4,lucide(grown),Soft);lv_obj_set_style_text_align(ambient_icon,LV_TEXT_ALIGN_CENTER,0);lv_obj_set_hidden(ambient_icon,true);
    ambient_line=label(row,"",0,0,LV_SIZE_CONTENT,fit(&fq_font_dejavu_28),Soft);lv_obj_set_style_max_width(ambient_line,W-sc(200),0);
    lv_label_set_long_mode(ambient_line,LV_LABEL_LONG_WRAP);  /* a long weather line wraps */
    lv_obj_add_event_cb(ambient,ambient_touched,LV_EVENT_PRESSED,nullptr);
}
void fill_ambient();
void update_ambient() {
    const int request=deck_model_take_screen_request();
    /* The clock comes up with its time, date and weather set, in strips: it has many tiles. */
    const bool coming=request==DECK_SCREEN_AMBIENT&&ambient&&lv_screen_active()!=ambient&&!boot;
    if(coming)marks_off(ambient);
    if(request==DECK_SCREEN_AMBIENT)show_ambient(true);else if(request==DECK_SCREEN_DECK)show_ambient(false);
    if(deck_model_screen()==DECK_SCREEN_AMBIENT)fill_ambient();
    if(coming){lv_obj_update_layout(ambient);marks_on(ambient);draw_in_strips(ambient);}
}
void fill_ambient() {
    const char *now=time_service_time_text();
    char shown[sizeof(ambient_time)];snprintf(shown,sizeof(shown),"%s%s",now,time_service_meridiem());  /* "12:00" AM and PM differ */
    if(strcmp(shown,ambient_time)){snprintf(ambient_time,sizeof(ambient_time),"%s",shown);draw_big_clock(now,time_service_meridiem());lv_label_set_text(ambient_date,time_service_date_text());}
    /* One version read before the copy: a line that lands after it bumps the version again and is drawn next tick. */
    const uint32_t version=deck_model_ambient_version();
    if(ambient_seen!=version){char line[DECK_AMBIENT_MAX+1];deck_model_ambient(line,sizeof(line));lv_label_set_text(ambient_line,line);show_weather_icon(line);ambient_seen=version;}
}

/* ---- Boot: the mark builds itself and its amber tile breaks loose, the wordmark switches on column by column, then
 * the logo fades out and the keys replace it. One object draws the logo, so each frame redraws only that strip. ---- */
const char *const WordGlyphs[7][7]={  /* TESSERA on the clock's 5 x 7 grid, as in docs/images/logo.svg */
    {"11111","00100","00100","00100","00100","00100","00100"},{"11111","10000","10000","11110","10000","10000","11111"},
    {"01111","10000","10000","01110","00001","00001","11110"},{"01111","10000","10000","01110","00001","00001","11110"},
    {"11111","10000","10000","11110","10000","10000","11111"},{"11110","10001","10001","11110","10100","10010","10001"},
    {"01110","10001","10001","11111","10001","10001","10001"}};
constexpr int32_t BootWordMs=700,BootOutMs=1250,BootEndMs=1400;
constexpr int BootMargin=6;  /* around the logo's box, for the tiles' overshoot */
constexpr uint32_t BootFoot=0x465258;  /* the version line: there if you look, quieter than any real text */
lv_obj_t *boot_version=nullptr;int32_t boot_ms=0;
float progress(int32_t t,int32_t from,int32_t to) {return t<=from?0:t>=to?1:static_cast<float>(t-from)/(to-from);}
float ease_out(float t) {return 1-(1-t)*(1-t)*(1-t);}
float ease_in_out(float t) {return t<.5f?4*t*t*t:1-std::pow(2-2*t,3.f)/2;}
float back_out(float t) {t-=1;return 1+2.6f*t*t*t+1.6f*t*t;}  /* overshoots by about 9% before it settles */
void boot_draw(lv_event_t *event) {
    const int32_t t=boot_ms;const float shown=1-ease_in_out(progress(t,BootOutMs,BootEndMs));  /* fades to the background */
    if(shown<=0)return;
    lv_layer_t *layer=lv_event_get_layer(event);lv_area_t area;lv_obj_get_coords(lv_event_get_current_target_obj(event),&area);
    /* The logo's 308 x 60 box at two pixels a unit, laid on whole pixels like the clock: every dot the same size and gap. */
    const float u=2*scale;const int left=area.x1+sc(BootMargin),top=area.y1+sc(BootMargin);
    auto px=[&](float units){return static_cast<int>(std::lround(units*u));};
    lv_draw_rect_dsc_t dsc;lv_draw_rect_dsc_init(&dsc);
    auto square=[&](float cx,float cy,float size,float radius,uint32_t color) {  /* `size` pixels wide, centred on (cx, cy) */
        if(size<1)return;
        const auto x1=static_cast<int32_t>(std::lround(cx-size/2)),y1=static_cast<int32_t>(std::lround(cy-size/2)),side=static_cast<int32_t>(std::lround(size));
        const lv_area_t at={x1,y1,x1+side-1,y1+side-1};
        dsc.bg_color=lv_color_hex(mix(Bg,color,shown));dsc.radius=static_cast<int32_t>(std::lround(LV_MIN(radius,size/2)));
        lv_draw_rect(layer,&dsc,&at);
    };
    /* The mark: eight tiles pop in one after another, then the amber one pops into the grid and breaks loose. */
    const int pitch=px(16),tile=pitch-px(3);
    for(int i=0;i<8;++i) {
        const int cell=i<2?i:i+1,row=cell/3,col=cell%3;const float k=back_out(progress(t,50+i*40,350+i*40));
        square(left+px(4)+col*pitch+tile/2.f,top+px(8)+row*pitch+tile/2.f,tile*k,px(4)*k,sweep((row+col)/4.f));
    }
    const float k=back_out(progress(t,370,670)),loose=ease_out(progress(t,720,870)),amber=px(12);
    square(left+px(36+2*loose)+amber/2,top+px(8-4*loose)+amber/2,amber*k,px(4)*k,Amber);
    /* The wordmark: its columns switch on left to right while the amber tile settles. */
    const int step=px(6),dot=step-px(1),letter_step=5*step+px(2);
    for(int letter=0;letter<7;++letter)for(int col=0;col<5;++col) {
        const float along=(32*letter+6*col)/216.f;
        if(t<BootWordMs+static_cast<int32_t>(along*350))continue;
        const float x=left+px(82)+letter*letter_step+col*step+dot/2.f;
        for(int row=0;row<7;++row)if(WordGlyphs[letter][row][col]=='1')square(x,top+px(9)+row*step+dot/2.f,dot,px(2),sweep(along));
    }
}
void boot_frame(void *logo,int32_t ms) {
    boot_ms=ms;lv_obj_invalidate(static_cast<lv_obj_t*>(logo));
    if(boot_version)set_color(boot_version,LV_STYLE_TEXT_COLOR,mix(Bg,BootFoot,progress(ms,BootWordMs,BootWordMs+200)*(1-ease_in_out(progress(ms,BootOutMs,BootEndMs)))));
}
void boot_done(lv_anim_t *) {
    /* The logo has faded to the background, so the keys simply replace it: a fade would redraw the whole screen twice a
     * step, four or five visible jumps on the panel. The ambient clock wins if the host asked for it meanwhile. */
    lv_obj_t *old=boot;boot=boot_version=nullptr;
    lv_screen_load(deck_model_screen()==DECK_SCREEN_AMBIENT?ambient:screen);lv_obj_delete_async(old);
}

/* ---- Notice: a short message from the host (AD_NOTIFY) on the top layer, over whichever screen shows. Only the banner
 * takes touches, and a tap on it closes it. A new message replaces the one on show; one that arrives while the boot
 * screen plays waits for it to end. ---- */
constexpr uint32_t NoticeColors[]={Cyan,Accent,Amber,Red};  /* info, ok, warn, error */
lv_obj_t *notice=nullptr;uint32_t notice_until=0;
void close_notice() {if(notice)lv_obj_delete(notice);notice=nullptr;}
void notice_tapped(lv_event_t *) {if(notice)lv_obj_delete_async(notice);notice=nullptr;}  /* not inside its own event */
void show_notice(const char *text,int level,int seconds) {
    close_notice();
    /* inset: above and below the text, so one line stays over the header and leaves the keys clear */
    const int width=W-Rail-2*Pad,inset=sc(14),side=sc(18),border=2,mark=sc(6),text_x=side+mark+sc(16),text_w=width-2*border-text_x-side;
    const lv_font_t *font=fit(&fq_font_dejavu_24);const int line=lv_font_get_line_height(font);
    notice=box(lv_layer_top(),Rail+Pad,0,width,line,sc(16),Card);  /* over the whole header: back, title and chip */lv_obj_set_clickable(notice,true);
    lv_obj_set_style_border_width(notice,border,0);lv_obj_set_style_border_color(notice,lv_color_hex(Line),0);
    /* The text is the host's: set as it is, never formatted. One or two lines; a longer one ends in dots. */
    auto *words=label(notice,text,text_x,inset,text_w,font,Text);
    lv_label_set_long_mode(words,LV_LABEL_LONG_WRAP);lv_obj_set_height(words,LV_SIZE_CONTENT);lv_obj_update_layout(words);
    const int text_h=LV_MIN(lv_obj_get_height(words),2*line);
    if(lv_obj_get_height(words)>text_h){lv_label_set_long_mode(words,LV_LABEL_LONG_DOT);lv_obj_set_height(words,text_h);}
    lv_obj_set_height(notice,text_h+2*inset+2*border);
    /* Over the header: one line leaves every key clear (the bottom row holds Home and Back). */
    lv_obj_set_y(notice,LV_MAX(sc(4),(Top+HeadH-(text_h+2*inset+2*border))/2));
    lv_obj_set_style_shadow_width(notice,sc(24),0);lv_obj_set_style_shadow_color(notice,lv_color_hex(0x000000),0);lv_obj_set_style_shadow_opa(notice,LV_OPA_60,0);
    box(notice,side,inset,mark,text_h,mark/2,NoticeColors[level>=0&&level<4?level:0]);  /* the level's colored edge */
    lv_obj_add_event_cb(notice,notice_tapped,LV_EVENT_CLICKED,nullptr);
    notice_until=millis()+static_cast<uint32_t>(seconds)*1000;
}
#include "quick_settings.inc"
#include "view_pictures.inc"
void update_notice() {
    if(notice&&static_cast<int32_t>(millis()-notice_until)>=0)close_notice();
    char text[DECK_NOTICE_MAX+1];int level=0,seconds=0;
    if(!boot&&deck_model_take_notice(text,sizeof(text),&level,&seconds)){
        record_event(text);
        if(!quiet&&(!drawer||lv_obj_is_hidden(drawer)))show_notice(text,level,seconds);
    }
}

/* ---- Tiles: where the board may cut the screen for drawing ------------------------------------------- */
/* The board draws the screen in tiles (bsp_display_set_tile_cuts): cut along the lines between the cards of the screen
 * shown (the keys, faders or stat cards), each card is drawn whole once a frame, not in slices. Speed only: any cuts
 * give the same pixels. */
extern "C" __attribute__((weak)) void bsp_display_set_tile_cuts(const int16_t *,int,const int16_t *,int) {}
void update_tile_cuts() {
    constexpr int Most=24;
    static int16_t last_x[Most],last_y[Most];static int last_nx=-1,last_ny=-1;
    int16_t xs[Most],ys[Most];int nx=0,ny=0;
    auto add=[](int16_t *list,int& n,int32_t v){
        if(v<=0||n>=Most)return;
        int at=0;while(at<n&&list[at]<v)++at;
        if(at<n&&list[at]==v)return;
        memmove(list+at+1,list+at,sizeof(int16_t)*(n-at));list[at]=static_cast<int16_t>(v);++n;
    };
    lv_obj_t *cards=nullptr;
    bool t3_lanes_mode=false,fast_list=false;
    if(lv_screen_active()==screen){
        if(drawer_open()){cards=drawer;t3_lanes_mode=true;}
        else if(view==ViewT3&&!t3_open_id[0]&&t3_area&&!lv_obj_is_hidden(t3_list)&&lv_obj_get_child_count(t3_area)>0){
            cards=t3_area;t3_lanes_mode=fast_list=true;
        } else {
            cards=view==ViewKeys?(drag.on?nullptr:K->area):view==ViewMixer?mixer_area:view==ViewStatus?stats_area:view==ViewDiscord?voice_cards:nullptr;
            if(view==ViewTodo){cards=todo_area;t3_lanes_mode=fast_list=true;}
            if(view==ViewSpotify){cards=music_area;t3_lanes_mode=fast_list=true;add(ys,ny,MusicBarY);}
        }
        add(xs,nx,Rail);
    }
    if(cards&&!lv_obj_is_hidden(cards)){
        const uint32_t count=lv_obj_get_child_count(cards);
        /* Lists drawn a tile at a time (draw_fast_rows) need no cut at each row: that made more tiles than LVGL keeps,
         * and the header, joined to the first row, was then drawn with it the slow way. As tall as a draw buffer holds. */
        if(fast_list){
            lv_area_t at;lv_obj_get_coords(cards,&at);
            for(int32_t y=at.y1;y<LV_MIN(H,at.y2);y+=138)add(ys,ny,y);
        }
        for(uint32_t i=0;i<count;++i){
            lv_obj_t *card=lv_obj_get_child(cards,i);
            if(lv_obj_is_hidden(card)||(fast_list&&(cards!=t3_area||static_cast<int>(i)<t3_count)))continue;
            lv_area_t at;lv_obj_get_coords(card,&at);
            if(!t3_lanes_mode)add(xs,nx,at.x1);
            add(ys,ny,at.y1);
        }
        if(t3_lanes_mode){
            /* Full-width T3 lanes (~1120 x 118 px): 4 equal columns (~290 x 118 = 34K px <= 40K draw buf) avoid
             * chopping every lane into 8 narrow slices. */
            for(int k=1;k<4;++k)add(xs,nx,Rail+k*(W-Rail)/4);
        }
    } else for(int32_t x=160;x<W;x+=160)add(xs,nx,x);  /* no cards: columns about a key wide */
    if(nx==last_nx&&ny==last_ny&&!memcmp(xs,last_x,sizeof(int16_t)*nx)&&!memcmp(ys,last_y,sizeof(int16_t)*ny))return;
    memcpy(last_x,xs,sizeof(xs));memcpy(last_y,ys,sizeof(ys));last_nx=nx;last_ny=ny;
    bsp_display_set_tile_cuts(xs,nx,ys,ny);
}
void update(lv_timer_t*) {
    update_tile_cuts();
    if(drag.on){}  /* the keys under a swipe change when it lands */
    else if(button_version!=deck_model_buttons_version())build_keys();
    else {
        /* Compare the insert generation, not the count: a full cache evicts one image per insert. */
        if(deck_image_generation()!=ahead_generation){ahead_generation=deck_image_generation();ahead_images_arrived();}
        if(image_missing&&deck_image_generation()!=image_generation)fill_images();
        if(live_version!=deck_model_live_version())update_live();
    }
    if(context_version!=deck_model_context_version())update_context();
    if(toast_shown&&static_cast<int32_t>(millis()-toast_until)>=0){toast_shown=false;lv_obj_set_hidden(profile_toast,true);}
    if(rail_version!=deck_model_rail_version()){
        build_rail();
        bool available=false;
        for(int i=0;i<rail_count;++i)available|=view_of(rail_list[i].kind)==view;
        if(!available)set_view(ViewKeys);
    }
    /* The list is rebuilt only while it shows: behind an open thread or another screen only the rail dot follows. The
     * open thread follows only while it shows, so a new message is never drawn behind the mixer or the clock. */
    const bool t3_seen=view==ViewT3&&deck_model_screen()==DECK_SCREEN_DECK;
    if(t3_dirty||t3_version!=deck_model_t3_version()){
        if(t3_seen&&!t3_open_id[0])build_t3();
        else if(t3_dot!=deck_model_t3_version()){t3_dot=deck_model_t3_version();update_rail_dot();}
    }
    if(t3_seen){sync_t3_open();if(t3_open_id[0])t3_receive_picture();}
    /* A thread waiting for you only lights the dot on the rail: the panel never jumps to it by itself. */
    const int wanted=deck_model_take_view_request();
    if(wanted>=0){if(!t3_open_id[0])cancel_resume();set_view(wanted);}
    for(auto& hold:fader_hold)if(hold&&static_cast<int32_t>(millis()-hold)>=0)hold=0;
    bool voice_hold_due=false;
    for(auto& hold:voice_hold)if(hold&&static_cast<int32_t>(millis()-hold)>=0){hold=0;voice_hold_due=true;}
    if(view==ViewDiscord&&(!voice_synced||voice_hold_due||discord_version!=deck_model_discord_version()))sync_discord();
    if(faders_version!=deck_model_faders_version())sync_faders();
    if(stats_version!=deck_model_stats_version())sync_stats();
    sample_stats();
    /* The to-do list follows while it shows, and at midnight (late and today move); a tick settles to its place. */
    if(todo_version!=deck_model_todo_version())todo_dirty=true;
    if(view==ViewSpotify)sync_music();
    if(view==ViewTodo&&(todo_dirty||time_service_today()!=todo_today||deck_model_host_linked(HostTimeoutMs)!=todo_linked||(todo_settling&&static_cast<int32_t>(millis()-todo_settle_at)>=0)))sync_todo();
    const bool keys_seen=view==ViewKeys&&!drawer_open()&&deck_model_screen()==DECK_SCREEN_DECK&&!deck_model_dimmed();
    if(keys_seen&&!drag.on)for(auto& image:K->images)if(image.image&&image.image->frames.size()>1&&static_cast<int32_t>(millis()-image.due)>=0){image.frame=(image.frame+1)%image.image->frames.size();image_frame(image);shown_changed_now();}
    keep_ahead(keys_seen);
    int id=0;deck_feedback_t result;
    while(deck_model_take_feedback(&id,&result)){
        if(id<1||id>DECK_MAX_BUTTONS)continue;
        awaiting[id]=false;if(stale[id]){stale[id]=false;continue;}
        for(int i=0;i<DECK_MAX_BUTTONS;++i)if(K->ids[i]==id&&K->keys[i]){
            if(result==DECK_FEEDBACK_ALERT){flash(i,AlertBg,500);continue;}
            flash(i,OkBg,DoneFadeMs+50);K->flash_until[i]=0;  /* the fade puts the colour back, not the flash timer */
            lv_anim_t fade;lv_anim_init(&fade);lv_anim_set_var(&fade,K->keys[i]);lv_anim_set_custom_exec_cb(&fade,done_fade);
            lv_anim_set_user_data(&fade,reinterpret_cast<void*>(static_cast<uintptr_t>(K->base_bg[i])));
            lv_anim_set_values(&fade,LV_OPA_COVER,LV_OPA_TRANSP);lv_anim_set_duration(&fade,DoneFadeMs);
            lv_anim_set_path_cb(&fade,lv_anim_path_ease_out);lv_anim_set_early_apply(&fade,false);
            lv_anim_set_completed_cb(&fade,[](lv_anim_t *anim){shown_changed_now();(void)anim;});
            lv_anim_start(&fade);
        }
    }
    for(int i=0;i<DECK_MAX_BUTTONS;++i)if(K->flash_until[i]&&K->keys[i]&&static_cast<int32_t>(millis()-K->flash_until[i])>=0){stop_key_anims(K->keys[i]);lv_obj_set_style_bg_opa(K->keys[i],LV_OPA_COVER,0);lv_obj_set_style_bg_color(K->keys[i],lv_color_hex(K->base_bg[i]),0);K->flash_until[i]=0;shown_changed_now();}
    confirm_tick();
    update_link();
    update_lock();
    update_ambient();
    update_notice();track_threads();refresh_drawer();remember_view();
    set_text(period,time_service_meridiem());
    /* Runs every 10 ms: only touch the label when the minute changed. */
    const char *clock_now=time_service_time_text();
    if(strcmp(lv_label_get_text(clock_label),clock_now))lv_label_set_text(clock_label,clock_now);
}
}

extern "C" void ui_init(void) {
    W=lv_display_get_horizontal_resolution(nullptr);H=lv_display_get_vertical_resolution(nullptr);
    /* Native 1280 x 800: a 104 px rail, a 58 px header and 18 px edges leave the 7 x 4 keys 147 x 165 each. */
    Rail=104;Pad=28;Top=18;HeadH=58;RailTop=sc(84);RailPitch=sc(76);BackW=sc(46);ContentW=W-Rail-2*Pad;
    FaderGap=16;FaderW=(ContentW-(DECK_FADERS_MAX-1)*FaderGap)/DECK_FADERS_MAX;TrackW=sc(110);TrackH=H-2*Top-sc(216);
    LaneH=(H-Top-HeadH-sc(50)-(DECK_T3_MAX-1)*sc(10))/DECK_T3_MAX;T3SideW=sc(330);T3BodyH=H-Top-HeadH-Top;
    StatGap=16;StatInset=sc(18);StatW=(ContentW-3*StatGap)/4;StatH=(H-Top-HeadH-Top-2*StatGap)/3;  /* three rows of four fill the screen */
    init_styles();
    link_subject=lv_subject_create(LV_SUBJECT_TYPE_INT);lv_subject_set_int(link_subject,-1);
    lock_subject=lv_subject_create(LV_SUBJECT_TYPE_INT);
    brightness_subject=lv_subject_create(LV_SUBJECT_TYPE_INT);
    screen=lv_obj_create(nullptr);flat(screen,Bg);
    for(int i=0;i<ViewCount;++i)views[i]=clear_box(screen,Rail,0,W-Rail,H);
    /* Keys: a Back button when there is a page to go back to, the page's name, and the profile as a chip on the right. */
    {
        auto *view=views[ViewKeys];const int bh=sc(38),by=Top+(HeadH-bh)/2-sc(2);
        back_button=lv_button_create(view);flat(back_button,RailOn);lv_obj_set_pos(back_button,Pad,by);lv_obj_set_size(back_button,BackW,bh);
        lv_obj_set_style_radius(back_button,bh/2,0);lv_obj_set_style_bg_color(back_button,lv_color_hex(Line),LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(back_button,sc(8));lv_obj_set_hidden(back_button,true);
        auto *arrow=lv_label_create(back_button);lv_label_set_text(arrow,LV_SYMBOL_LEFT);lv_obj_set_style_text_font(arrow,&lv_font_montserrat_24,0);
        lv_obj_set_style_text_color(arrow,lv_color_hex(Text),0);lv_obj_center(arrow);
        lv_obj_add_event_cb(back_button,back_pressed,LV_EVENT_CLICKED,nullptr);
        page_label=label(view,"Main",Pad,0,ContentW/2,fit(&fq_font_dejavu_bold_28),Text);
        lv_obj_set_y(page_label,by+bh/2-lv_font_get_line_height(fit(&fq_font_dejavu_bold_28))/2);
        const int ch=sc(34);
        profile_chip=box(view,0,0,LV_SIZE_CONTENT,ch,ch/2,Card);
        lv_obj_set_flex_flow(profile_chip,LV_FLEX_FLOW_ROW);lv_obj_set_flex_align(profile_chip,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_hor(profile_chip,sc(14),0);lv_obj_set_style_pad_column(profile_chip,sc(10),0);
        profile_dot=box(profile_chip,0,0,sc(9),sc(9),sc(5),Accent);
        profile_label=label(profile_chip,"",0,0,LV_SIZE_CONTENT,fit(&fq_font_dejavu_20),Soft);lv_obj_set_style_max_width(profile_label,ContentW/2-sc(40),0);
        lv_obj_align(profile_chip,LV_ALIGN_TOP_RIGHT,-Pad,by+(bh-ch)/2);
        lv_obj_bind_int(profile_chip,link_subject,[](lv_obj_t *,int32_t){refresh_chip();});
    }
    keys_area=clear_box(views[ViewKeys],Pad,Top+HeadH,ContentW,H-Top-HeadH-Top);
    /* Swipes end here (keys bubble them up); clickable so a swipe may start between keys too. */
    lv_obj_set_clickable(keys_area,true);lv_obj_set_gesture_bubble(keys_area,false);
    lv_obj_add_event_cb(keys_area,swipe,LV_EVENT_GESTURE,nullptr);
    /* The page on the glass sits in keys_area; the pages built ahead wait on a screen that is never shown. */
    shelf=lv_obj_create(nullptr);flat(shelf,Bg);
    for(int i=0;i<3;++i){
        auto *area=key_pages[i].area=clear_box(i?shelf:keys_area,0,0,ContentW,H-Top-HeadH-Top);
        lv_obj_set_clickable(area,false);
    }
    ahead[0].page=&key_pages[1];ahead[1].page=&key_pages[2];
    slide=clear_box(keys_area,0,0,ContentW,H-Top-HeadH-Top);lv_obj_set_clickable(slide,false);lv_obj_set_hidden(slide,true);
    lv_obj_add_event_cb(slide,slide_cover,LV_EVENT_COVER_CHECK,nullptr);lv_obj_add_event_cb(slide,slide_draw,LV_EVENT_DRAW_MAIN,nullptr);
    lv_display_add_event_cb(lv_obj_get_display(keys_area),keys_invalidated,LV_EVENT_INVALIDATE_AREA,nullptr);
    lv_display_register_vsync_event(lv_obj_get_display(keys_area),drag_vsync,nullptr);
    lv_display_register_vsync_event(lv_obj_get_display(keys_area),idle_work,nullptr);
    lv_display_add_event_cb(lv_obj_get_display(keys_area),picture_invalidated,LV_EVENT_INVALIDATE_AREA,nullptr);
    keys_veil=box(views[ViewKeys],Pad,Top+HeadH,ContentW,H-Top-HeadH-Top,0,Bg);lv_obj_set_clickable(keys_veil,false);
    lv_obj_set_hidden(keys_veil,true);
    page_dots=clear_box(views[ViewKeys],0,H-Top+(Top-sc(8))/2,LV_SIZE_CONTENT,sc(8));
    lv_obj_set_flex_flow(page_dots,LV_FLEX_FLOW_ROW);lv_obj_set_style_pad_column(page_dots,sc(10),0);
    lv_obj_align(page_dots,LV_ALIGN_TOP_MID,0,H-Top+(Top-sc(8))/2);lv_obj_set_hidden(page_dots,true);lv_obj_set_clickable(page_dots,false);
    {
        const int th=sc(64);
        profile_toast=box(views[ViewKeys],0,0,LV_SIZE_CONTENT,th,th/2,RailOn);lv_obj_set_clickable(profile_toast,false);
        lv_obj_set_style_pad_hor(profile_toast,sc(36),0);lv_obj_set_style_border_width(profile_toast,2,0);
        lv_obj_set_style_border_color(profile_toast,lv_color_hex(Accent),0);
        profile_toast_label=label(profile_toast,"",0,0,LV_SIZE_CONTENT,fit(&fq_font_dejavu_bold_28),Text);
        lv_obj_set_style_max_width(profile_toast_label,ContentW-sc(120),0);lv_obj_center(profile_toast_label);
        lv_obj_align(profile_toast,LV_ALIGN_TOP_MID,0,Top+HeadH+(H-Top-HeadH-Top-th)/2);lv_obj_set_hidden(profile_toast,true);
    }
    /* T3 Code: the list of threads, and the opened thread in its place */
    t3_list=clear_box(views[ViewT3],0,0,W-Rail,H);
    lv_obj_set_clickable(t3_list,true);lv_obj_set_gesture_bubble(t3_list,false);
    lv_obj_add_event_cb(t3_list,subscreen_back_swipe,LV_EVENT_GESTURE,nullptr);
    head(t3_list,"T3 Code",&t3_summary);
    t3_area=clear_box(t3_list,Pad,Top+HeadH,ContentW,H-Top-HeadH);
#if __has_include("bsp/label_run.h")
    for(auto code:{LV_EVENT_COVER_CHECK,LV_EVENT_DRAW_MAIN,LV_EVENT_DRAW_POST_END})
        lv_obj_add_event_cb(t3_list,t3_draw_list,code,nullptr);
#endif
    t3_detail=clear_box(views[ViewT3],0,0,W-Rail,H);lv_obj_set_hidden(t3_detail,true);
    lv_obj_set_clickable(t3_detail,true);lv_obj_set_gesture_bubble(t3_detail,false);
    lv_obj_add_event_cb(t3_detail,t3_detail_swipe,LV_EVENT_GESTURE,nullptr);
    {
        const int bh=sc(38),by=Top+(HeadH-bh)/2-sc(2),ChipW=sc(330),title_y=by+bh/2-lv_font_get_line_height(fit(&fq_font_dejavu_bold_28))/2;
        t3_back=lv_button_create(t3_detail);flat(t3_back,RailOn);lv_obj_set_pos(t3_back,Pad,by);lv_obj_set_size(t3_back,BackW,bh);
        lv_obj_set_style_radius(t3_back,bh/2,0);lv_obj_set_style_bg_color(t3_back,lv_color_hex(Line),LV_STATE_PRESSED);lv_obj_set_ext_click_area(t3_back,sc(8));
        auto *arrow=lv_label_create(t3_back);lv_label_set_text(arrow,LV_SYMBOL_LEFT);lv_obj_set_style_text_font(arrow,&lv_font_montserrat_24,0);
        lv_obj_set_style_text_color(arrow,lv_color_hex(Text),0);lv_obj_center(arrow);
        lv_obj_add_event_cb(t3_back,[](lv_event_t *){if(!deck_model_locked())close_t3();},LV_EVENT_CLICKED,nullptr);
        const lv_font_t *title_font=fit(&fq_font_dejavu_bold_28);
        t3_title=label(t3_detail,"",Pad+BackW+sc(12),title_y,ContentW-BackW-sc(28)-ChipW,title_font,Text);
        t3_chip=label(t3_detail,"",Pad+ContentW-ChipW,0,ChipW,fit(&fq_font_dejavu_20),Muted);lv_obj_set_style_text_align(t3_chip,LV_TEXT_ALIGN_RIGHT,0);
        lv_obj_set_y(t3_chip,title_y+ascent(t3_title)-ascent(t3_chip));  /* on the title's baseline */
        /* The message: a card with the picture in a box that scrolls; the column of answers beside it. */
        const int y0=Top+HeadH,CardW=ContentW-T3SideW-sc(24),inset=sc(16),ScrollW=CardW-inset-sc(6);
        T3ScrollH=T3BodyH-2*inset;T3TextW=ScrollW-sc(18);  /* room on the right for the scroll bar */
        auto *card=box(t3_detail,Pad,y0,CardW,T3BodyH,sc(20),Card);
        t3_scroll=lv_obj_create(card);flat(t3_scroll,Card);lv_obj_set_pos(t3_scroll,inset,inset);lv_obj_set_size(t3_scroll,ScrollW,T3ScrollH);
        lv_obj_set_scrollable(t3_scroll,true);lv_obj_set_scroll_dir(t3_scroll,LV_DIR_VER);lv_obj_set_scrollbar_mode(t3_scroll,LV_SCROLLBAR_MODE_AUTO);
        lv_obj_set_style_bg_color(t3_scroll,lv_color_hex(Line),LV_PART_SCROLLBAR);lv_obj_set_style_bg_opa(t3_scroll,LV_OPA_COVER,LV_PART_SCROLLBAR);
        lv_obj_set_style_width(t3_scroll,sc(6),LV_PART_SCROLLBAR);lv_obj_set_style_radius(t3_scroll,sc(3),LV_PART_SCROLLBAR);
        t3_image=lv_image_create(t3_scroll);lv_obj_set_pos(t3_image,0,0);lv_obj_set_clickable(t3_image,false);
        t3_note=label(t3_scroll,"",0,0,T3TextW,fit(&fq_font_dejavu_20),Muted);
        t3_side=clear_box(t3_detail,Pad+CardW+sc(24),y0,T3SideW,T3BodyH);
    }
    /* Mixer: no heading, the faders take the whole height. Swipe right outside fader columns returns to Keys. */
    lv_obj_set_clickable(views[ViewMixer],true);lv_obj_set_gesture_bubble(views[ViewMixer],false);
    lv_obj_add_event_cb(views[ViewMixer],subscreen_back_swipe,LV_EVENT_GESTURE,nullptr);
    mixer_area=clear_box(views[ViewMixer],Pad,Top,ContentW,H-2*Top);
    lv_obj_set_clickable(mixer_area,true);
    lv_obj_set_flex_flow(mixer_area,LV_FLEX_FLOW_ROW);lv_obj_set_style_pad_column(mixer_area,FaderGap,0);
    lv_obj_set_flex_align(mixer_area,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_START);
    /* Status: four cards to a row (4 x StatW and 3 gaps fit ContentW), the rest wrap below. Three rows fit at 1024 x 600 and 800 x 480. */
    lv_obj_set_clickable(views[ViewStatus],true);lv_obj_set_gesture_bubble(views[ViewStatus],false);
    lv_obj_add_event_cb(views[ViewStatus],subscreen_back_swipe,LV_EVENT_GESTURE,nullptr);
    head(views[ViewStatus],"This PC",&stats_summary);
    stats_area=clear_box(views[ViewStatus],Pad,Top+HeadH,ContentW,H-Top-HeadH);
    lv_obj_set_clickable(stats_area,true);
    lv_obj_set_flex_flow(stats_area,LV_FLEX_FLOW_ROW_WRAP);lv_obj_set_style_pad_column(stats_area,StatGap,0);lv_obj_set_style_pad_row(stats_area,StatGap,0);
    /* To-do: the list lives on the panel too, so it works and takes ticks with the PC away (no offline card). */
    build_todo(views[ViewTodo]);
    build_discord(views[ViewDiscord]);
    build_music(views[ViewSpotify]);
    /* Rail */
    auto *rail=box(screen,0,0,Rail,H,0,RailBg);
    logo=clear_box(rail,0,sc(8),Rail,sc(68));make_logo(logo,(Rail-sc(46))/2,sc(12));lv_obj_set_clickable(logo,true);
    lv_obj_add_event_cb(logo,open_about,LV_EVENT_LONG_PRESSED,nullptr);
    const int side=sc(54);
    lock_badge=lv_button_create(rail);flat(lock_badge,RailOn);lv_obj_set_pos(lock_badge,sc(15),sc(14));lv_obj_set_size(lock_badge,side,side);
    lv_obj_set_style_radius(lock_badge,side/2,0);lv_obj_add_event_cb(lock_badge,lock_touched,LV_EVENT_PRESSED,nullptr);
    if(!glyph(lock_badge,"lc:e10b",side/2,side/2,sc(26),Amber)){auto *mark=label(lock_badge,"L",0,sc(15),side,fit(&fq_font_dejavu_bold_20),Amber);lv_obj_set_style_text_align(mark,LV_TEXT_ALIGN_CENTER,0);}
    lock_ring=make_ring(lock_badge,side,sc(3),Amber,Accent,0);
    lv_obj_bind_bool(logo,lock_subject,lv_obj_set_hidden);
    lv_obj_bind_int(lock_badge,lock_subject,[](lv_obj_t *badge,int32_t locked){lv_obj_set_hidden(badge,locked!=1);});
    rail_items=clear_box(rail,0,0,Rail,H);
    /* Bold 20 is too wide for a narrower rail. */
    link_label=label(rail,"NO PC",0,H-116,Rail,&fq_font_dejavu_bold_20,Amber);lv_obj_set_style_text_align(link_label,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_bind_int(link_label,link_subject,hide_when_linked);
    clock_badge=counter(rail,8,H-89);
    period=label(rail,"",54,H-85,50,&fq_font_dejavu_16,Muted);
    clock_label=label(rail,"--:--",0,H-sc(48),Rail,&fq_font_dejavu_bold_24,Text);lv_obj_set_style_text_align(clock_label,LV_TEXT_ALIGN_CENTER,0);
    for(lv_indev_t *indev=lv_indev_get_next(nullptr);indev;indev=lv_indev_get_next(indev)){
        lv_indev_add_event_cb(indev,drawer_gesture,LV_EVENT_GESTURE,nullptr);
        lv_indev_add_event_cb(indev,wake_touch,LV_EVENT_PRESSED,nullptr);lv_indev_add_event_cb(indev,touch_started,LV_EVENT_PRESSED,nullptr);}
    build_ambient();
    deck_model_place(&resume);quiet=resume.quiet;
    todo_page=resume.todo_page;
    build_keys();build_rail();update_context();build_t3();sync_faders();sync_stats();sync_todo();
    set_view(resume.view<ViewCount?static_cast<int>(resume.view):ViewKeys);
    for(auto *area:{t3_area,t3_side,mixer_area,stats_area,voice_area,music_all})add_offline_card(area);
    /* The widgets with many children side by side: each tile of a full redraw skips the ones it cannot touch. */
    for(auto *parent:{screen,rail,rail_items,keys_area,t3_list,t3_area,mixer_area,stats_area,todo_area,voice_area,voice_cards,music_all,music_area,music_keys})bsp_display_cull_children(parent);
    for(auto *view:views)bsp_display_cull_children(view);
    for(auto &page:key_pages)bsp_display_cull_children(page.area);
    {
        const int pw=sc(520),ph=sc(64);
        lock_pill=box(views[ViewKeys],Pad+(ContentW-pw)/2,Top+HeadH+(H-Top-HeadH-Top-ph)/2,pw,ph,ph/2,Card);
        lv_obj_set_style_border_width(lock_pill,2,0);lv_obj_set_style_border_color(lock_pill,lv_color_hex(Amber),0);
        lv_obj_set_flex_flow(lock_pill,LV_FLEX_FLOW_ROW);lv_obj_set_flex_align(lock_pill,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(lock_pill,sc(12),0);
        char packed[5]{};
        if(deck_lucide_glyph("lc:e10b",packed)){auto *icon=label(lock_pill,packed,0,0,34,lucide(30),Amber);lv_obj_set_style_text_align(icon,LV_TEXT_ALIGN_CENTER,0);}
        label(lock_pill,"Locked: hold the lock to unlock",0,0,LV_SIZE_CONTENT,fit(&fq_font_dejavu_20),Text);
        lv_obj_set_hidden(lock_pill,true);
        lv_obj_bind_int(lock_pill,lock_subject,[](lv_obj_t *,int32_t){dim_keys();});
        lv_obj_bind_int(keys_area,link_subject,[](lv_obj_t *,int32_t){dim_keys();});
    }
    build_drawer();lv_obj_set_hidden(drawer,true);
    bsp_display_cull_children(drawer);
    update_link();
    /* Every 10 ms: a new page from the PC waits for this tick before it is drawn (it was 40, a fifth of a flip). */
    lv_screen_load(screen);update(nullptr);lv_timer_create(update,10,nullptr);
}
/* Names are user text: a quote or backslash must not break the JSON of the status line. */
static void json_escape(const char *in,char *out,size_t size) {
    size_t n=0;
    for(;*in&&n+2<size;++in){if(*in=='"'||*in=='\\')out[n++]='\\';out[n++]=*in;}
    out[n]='\0';
}
extern "C" int ui_debug_visible_text(char *out,size_t size) {
    if(!out||!size)return -1;
    const auto context=deck_model_context();
    char profile[2*sizeof(context.profile)],page[2*sizeof(context.page)];
    json_escape(context.profile,profile,sizeof(profile));json_escape(context.page,page,sizeof(page));
    const int n=snprintf(out,size,"{\"screen\":\"%s\",\"view\":\"%s\",\"buttons\":%d,\"profile\":\"%s\",\"page\":\"%s\",\"canBack\":%s,\"pc\":%s,\"weather\":\"%s\",\"t3\":\"%s\",\"quick\":%d,\"quiet\":%d,\"unread\":%d}",
                         deck_model_screen()==DECK_SCREEN_AMBIENT?"ambient":"deck",ViewNames[view],deck_model_button_count(),profile,page,context.can_go_back?"true":"false",link_subject&&lv_subject_get_int(link_subject)==1?"true":"false",weather_shown,t3_open_id,drawer_open(),quiet,unread);
    return n>0&&n<static_cast<int>(size)?0:-1;
}
extern "C" void ui_set_finger_source(int (*peak)(void),int (*now)(void)) {finger_peak=peak;finger_now=now;}
extern "C" void ui_set_firmware_version(const char *version) {
    if(version)snprintf(firmware_version,sizeof(firmware_version),"%s",version);
}
extern "C" void ui_boot_start(void) {
    if(!screen||boot)return;
    boot=lv_obj_create(nullptr);flat(boot,Bg);
    const int margin=sc(BootMargin),w=static_cast<int>(std::lround(616*scale)),h=static_cast<int>(std::lround(120*scale));
    auto *logo=clear_box(boot,(W-w)/2-margin,(H-h)/2-sc(4)-margin,w+2*margin,h+2*margin);
    lv_obj_add_event_cb(logo,boot_draw,LV_EVENT_DRAW_MAIN,nullptr);
    if(isdigit(static_cast<unsigned char>(firmware_version[0]))) {  /* "unknown" is not worth a line */
        char text[40];snprintf(text,sizeof(text),"v%s",firmware_version);
        boot_version=label(boot,text,0,0,W,fit(&fq_font_dejavu_16),Bg);lv_obj_set_style_text_align(boot_version,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_set_y(boot_version,H-sc(32)-ascent(boot_version));
    }
    lv_screen_load(boot);
    lv_anim_t anim;lv_anim_init(&anim);lv_anim_set_var(&anim,logo);lv_anim_set_exec_cb(&anim,boot_frame);
    lv_anim_set_values(&anim,0,BootEndMs);lv_anim_set_duration(&anim,BootEndMs);lv_anim_set_completed_cb(&anim,boot_done);
    lv_anim_start(&anim);
}
/* Shows one of the four screens (keys, T3 Code, mixer, status); used by the tests. */
extern "C" void ui_show_view(int index) {if(screen)set_view(index);}
extern "C" void ui_rotation_changed(void) {
    drop_view_pictures();
    drop_picture(shown_picture);shown_stale=true;
    for(auto &side:ahead)drop_picture(side.picture);
    t3_drop_picture();
    if(t3_open_id[0])t3_text_seen=0;
}
