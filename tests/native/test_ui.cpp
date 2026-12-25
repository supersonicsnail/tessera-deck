#include <lvgl.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "cJSON.h"
#include "deck_images.h"
#include "deck_model.h"
#include "ui/ui.h"
#include "bsp/brightness_curve.h"
#include "ui/ui_palette.h"
#include "ui/icon_pack.h"
extern const lv_font_t fq_font_montserrat_60;
extern const lv_font_t fq_font_dejavu_16,fq_font_dejavu_20,fq_font_dejavu_bold_20,fq_font_dejavu_bold_24,fq_font_dejavu_bold_28,fq_font_dejavu_bold_34;

static uint32_t tick=10000;static std::vector<uint8_t> pixels;static unsigned flushes=0;
/* The screen (1280 x 800, the Waveshare 10.1" turned to landscape) and the panel's layout from the same formulas as
 * ui.cpp: lengths in units of the 1024 x 600 design, scaled by sc(). */
static int width=1280,height=800;static float scale=1;
static int sc(int v){return static_cast<int>(std::lround(v*scale));}
static int rail_w,pad,top,head_h,content_w,gap,key_w,key_h,fader_w,track_h;
static void set_layout(){
    scale=std::min(width/1024.f,height/600.f);rail_w=sc(84);pad=sc(26);top=sc(22);head_h=sc(50);content_w=width-rail_w-2*pad;
    gap=sc(12);key_w=(content_w-5*gap)/6;key_h=(height-2*top-head_h-2*gap)/3;fader_w=(content_w-4*sc(18))/5;track_h=height-2*top-sc(216);}
uint32_t millis(){return tick;}
extern "C" int64_t esp_timer_get_time(){return static_cast<int64_t>(tick)*1000;}
static const char *clock_text="14:32",*clock_meridiem="";
extern "C" const char* time_service_time_text(){return clock_text;}
extern "C" const char* time_service_meridiem(){return clock_meridiem;}
extern "C" const char* time_service_date_text(){return "Tue 20 Oct 2026";}
static int today_ymd=20261020;
extern "C" int time_service_today(){return today_ymd;}
static void flush(lv_display_t* display,const lv_area_t* area,uint8_t* data){++flushes;const auto* source=reinterpret_cast<const uint32_t*>(data);int offset=0;for(int y=area->y1;y<=area->y2;++y)for(int x=area->x1;x<=area->x2;++x){const uint32_t v=source[offset++];const int at=(y*width+x)*3;pixels[at]=v&255;pixels[at+1]=(v>>8)&255;pixels[at+2]=(v>>16)&255;}lv_display_flush_ready(display);}
static void step(uint32_t ms=40){lv_timer_handler();tick+=ms;lv_tick_inc(ms);}
static void updates(){for(int i=0;i<6;++i)step();lv_refr_now(nullptr);}
static std::filesystem::path output;
/* Writes the frame as it is now, for animations that capture()'s quarter second of updates would skip past. */
static void save(const char* name){lv_refr_now(nullptr);std::ofstream out(output/name,std::ios::binary);out<<"P6\n"<<width<<" "<<height<<"\n255\n";assert(flushes);assert(*std::max_element(pixels.begin(),pixels.end())>128);for(size_t i=0;i<pixels.size();i+=3){out.put(pixels[i+2]);out.put(pixels[i+1]);out.put(pixels[i]);}}
static void capture(const char* name){for(int i=0;i<6;++i)step();save(name);}
static bool touching=false;static lv_point_t touch_at{};
/* TESSERA_ROTATION=90 or 270: the screen is a portrait panel (the Waveshare 10.1", 800 x 1280) run as landscape, as on
 * tessera-p4-ws10. The touch controller then reports panel coordinates. A point the UI drew at (x, y) is on the panel
 * where esp_lvgl_port's PPA path puts it (lcd_ppa.c: 90 -> (y, W-1-x), 270 -> (H-1-y, x)); LVGL must turn the touch
 * there back into (x, y), so every tap below goes in as the raw panel point. */
static int rotation=0;
static lv_point_t panel_point(lv_point_t p){
    if(rotation==90)return {p.y,width-1-p.x};
    if(rotation==270)return {height-1-p.y,p.x};
    return p;}
static void touch_read(lv_indev_t*,lv_indev_data_t* data){data->point=panel_point(touch_at);data->state=touching?LV_INDEV_STATE_PRESSED:LV_INDEV_STATE_RELEASED;}
static void tap(int x,int y){touch_at={x,y};touching=true;updates();touching=false;updates();}
/* Keeps a finger down for about `ms` and lifts it. */
static void hold(int x,int y,uint32_t ms){touch_at={x,y};touching=true;for(uint32_t t=0;t<ms;t+=40)step();touching=false;updates();}
/* A finger sliding from one point to another over ten reads. */
static void drag(int x0,int y0,int x1,int y1){touching=true;for(int s=0;s<=10;++s){touch_at={x0+(x1-x0)*s/10,y0+(y1-y0)*s/10};step();}touching=false;updates();}
static lv_obj_t* find(lv_obj_t* root,const char* text){if(lv_obj_check_type(root,&lv_label_class)&&!strcmp(lv_label_get_text(root),text))return root;for(uint32_t i=0;i<lv_obj_get_child_count(root);++i)if(auto* result=find(lv_obj_get_child(root,i),text))return result;return nullptr;}
static bool shown(lv_obj_t* object){for(;object;object=lv_obj_get_parent(object))if(lv_obj_has_flag(object,LV_OBJ_FLAG_HIDDEN))return false;return true;}
static bool visible(const char* text){auto* found=find(lv_screen_active(),text);return found&&shown(found);}
/* The next line for the host; the activity note a screen switch sends is skipped. */
static std::string taken(){char line[128]="";while(deck_model_take_line(line,sizeof(line)))if(strncmp(line,R"({"type":"view")",14))return line;return std::string();}
static char status[384];
static bool view_is(const char* name){char want[32];snprintf(want,sizeof(want),"\"view\":\"%s\"",name);return ui_debug_visible_text(status,sizeof(status))==0&&strstr(status,want);}
static lv_obj_t* arc_in(lv_obj_t* parent){for(uint32_t i=0;i<lv_obj_get_child_count(parent);++i)if(lv_obj_check_type(lv_obj_get_child(parent,i),&lv_arc_class))return lv_obj_get_child(parent,i);return nullptr;}
static bool bg_is(lv_obj_t* object,uint32_t rgb){return lv_color_eq(lv_obj_get_style_bg_color(object,LV_PART_MAIN),lv_color_hex(rgb));}
static int arcs_in(lv_obj_t* parent){int n=0;for(uint32_t i=0;i<lv_obj_get_child_count(parent);++i)n+=lv_obj_check_type(lv_obj_get_child(parent,i),&lv_arc_class);return n;}
/* Key slot centres on the 6 x 3 grid the tests start on. */
static int key_x(int id){return rail_w+pad+((id-1)%6)*(key_w+gap)+key_w/2;}
static int key_y(int id){return top+head_h+((id-1)/6)*(key_h+gap)+key_h/2;}
/* Rail button n (42, 111 + 60 n), the logo and lock badge (42, 41),
 * the first fader at three quarters (191, 171), its mute (191, 522), the middle of the brightness slider (330, 250). */
/* Rail button centres: 104 px wide rail, buttons sc(76) apart from sc(84) down (five or fewer fit at full pitch). */
static int rail_x(){return 104/2;}
static int rail_y(int n){return sc(84)+n*sc(76)+(sc(76)-sc(8))/2;}
static int logo_y(){return sc(14)+sc(54)/2;}
static int fader_x(){return rail_w+pad+fader_w/2;}
static int fader_y(){return top+sc(64)+track_h/4;}
/* The mixer's mute pill: sc(68) high, under the track (H - 2 Top - sc(216) high) and the name line. */
static int mute_y(){return 18+sc(64)+(800-2*18-sc(216))+sc(20)+sc(36)+sc(68)/2;}
/* The about card is sc(560) x sc(300), centred right of the 104 px rail; the slider runs across it at sc(224). */
static int slider_x(){const int card=sc(560);return 104+(1280-104-card)/2+sc(40)+(card-sc(80))/2;}
static int slider_y(){return (800-sc(300))/2+sc(224)+sc(20)/2;}
static void keep_host(uint32_t ms){for(uint32_t t=0;t<ms;t+=1000){deck_model_note_host();tick+=1000;lv_tick_inc(1000);updates();}}

static deck_button_t parsed[18]{};static int count=0;
static void saved_buttons(deck_button_t* out,int* n){*n=0;for(int i=0;i<deck_model_button_count();++i)deck_model_get_button(i,&out[(*n)++]);}

static double luminance(uint32_t rgb){
    auto channel=[](uint32_t v){const double c=v/255.0;return c<=0.03928?c/12.92:std::pow((c+0.055)/1.055,2.4);};
    return 0.2126*channel((rgb>>16)&255)+0.7152*channel((rgb>>8)&255)+0.0722*channel(rgb&255);}
static double contrast(uint32_t a,uint32_t b){const double x=luminance(a),y=luminance(b);return (std::max(x,y)+0.05)/(std::min(x,y)+0.05);}
static void test_text_contrast(){
    /* WCAG AA for body text: every text colour against every surface it is drawn on. */
    using namespace ui_palette;
    const struct{uint32_t ink,ground;}pairs[]={
     {Text,Bg},{Text,Card},{Text,RailBg},{Soft,Bg},{Soft,Card},{Soft,RailBg},{Soft,WarnBg},{Muted,Bg},{Muted,Card},{Muted,WarnBg},
     {Dim,Bg},{Dim,Card},{Dim,RailBg},{Amber,Bg},{Amber,Card},{Amber,WarnBg},{Amber,RailBg},{Accent,Card},{Cyan,Card}};
    for(const auto& pair:pairs){const double ratio=contrast(pair.ink,pair.ground);
        if(ratio<4.5){printf("contrast %06X on %06X is %.2f\n",pair.ink,pair.ground,ratio);assert(false);}}
}
static void test_keys_layout(){
    /* Keys: an even six-by-three deck; every key sits in the slot its id names, whatever order the host sends. */
    assert(deck_model_buttons_from_json(R"({"buttons":[
 {"id":4,"label":"New tab","icon":"lc:e13d","color":"#F2B94B","hold":true},{"id":2,"label":"Reopen tab","icon":"lc:e2a6","color":"#F2B94B"},
 {"id":9,"label":"DevTools","icon":"lc:e09b","color":"#F2B94B"},{"id":1,"label":"Close tab","icon":"lc:e1b2","color":"#A3B2BC"},
 {"id":3,"label":"Back","icon":"lc:e04a","color":"#64B5F6"},{"id":5,"label":"Reload","icon":"lc:e145","color":"#64B5F6"},
 {"id":6,"label":"CPU","icon":"ok","color":"#58E09B","gauge":{"p":45,"t":"45%"}},{"id":7,"label":"Folder","icon":"folder","color":"#FFA868"},
 {"id":18,"label":"Home","icon":"lc:e0f5","color":"#64B5F6"}]})",parsed,18,&count));
    assert(count==9&&parsed[0].has_hold&&!parsed[1].has_hold&&!parsed[0].confirm);
    {deck_button_t twice[1]{};int twice_count=0;assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Tap","double":true}]})",twice,1,&twice_count)&&twice[0].has_double&&!twice[0].has_hold);}
    assert(deck_model_replace_buttons(parsed,count));deck_model_set_context("chrome","main",true);
    ui_set_firmware_version("9.8.7");ui_init();updates();
    assert(visible("Main")&&visible("Chrome")&&visible("New tab")&&visible("Home")&&visible("45%"));
    assert(view_is("keys")&&strstr(status,"\"screen\":\"deck\"")&&strstr(status,"\"pc\":true"));
    /* A page that can go back shows the Back button left of its name; a tap asks the host to go back. */
    {const int bh=sc(38),by=18+(58-bh)/2-sc(2);while(!taken().empty()){}
     tap(104+28+sc(46)/2,by+bh/2);assert(taken()==R"({"type":"nav","do":"back","step":-1})"&&taken().empty());}
    capture("keys.ppm");
}
static void test_titles(){
    /* The editor's text size, position and bold reach the panel; a hidden title is not drawn. */
    deck_button_t titled[3]{};int titled_count=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Top","icon":"lc:e13d","title":{"size":24,"position":"top","bold":true}},
 {"id":2,"label":"Middle","title":{"size":20,"position":"middle"}},{"id":3,"label":"Hidden","icon":"lc:e13d","title":{"position":"hidden"}}]})",titled,3,&titled_count));
    assert(titled_count==3&&titled[0].title_position==1&&titled[0].title_bold&&titled[0].title_size==24&&titled[1].title_position==2);
    assert(deck_model_replace_buttons(titled,titled_count));updates();
    assert(visible("Top")&&visible("Middle")&&!visible("Hidden"));capture("titles.ppm");
    assert(deck_model_replace_buttons(parsed,count));updates();
}
static void test_tap_lands_in_slot(){
    /* A tap lands on the key in that slot: id 4 is the fourth tile of the first row, id 1 the first. */
    int before=deck_model_last_event_id();tap(key_x(4),key_y(4));deck_event_t event{};
    assert(deck_model_events_since(before,&event,1)==1&&event.button_id==4&&!event.hold&&!strcmp(event.label,"New tab"));
    before=deck_model_last_event_id();tap(key_x(1),key_y(1));assert(deck_model_events_since(before,&event,1)==1&&event.button_id==1);
}
static void test_long_press_reports_hold(){
    /* A key with a hold action reports a hold past the long-press time, and nothing else. */
    const int before=deck_model_last_event_id();hold(key_x(4),key_y(4),700);deck_event_t events[2]{};
    assert(deck_model_events_since(before,events,2)==1&&events[0].button_id==4&&events[0].hold);
    /* A key without one still reports a single plain press however long it is held. A press goes out only while
     * the host is there, so keep it there. */
    keep_host(1000);const int again=deck_model_last_event_id();hold(key_x(1),key_y(1),700);
    assert(deck_model_events_since(again,events,2)==1&&events[0].button_id==1&&!events[0].hold);
}
static void test_dimmed_touch_only_wakes(){
    /* A touch on a dimmed panel only wakes it, even on a key; the next touch presses. */
    const int before=deck_model_last_event_id();const uint32_t wake=deck_model_wake_sequence();deck_model_set_dimmed(true);
    tap(key_x(1),key_y(1));assert(!deck_model_dimmed()&&deck_model_wake_sequence()==wake+1&&deck_model_last_event_id()==before);
    tap(key_x(1),key_y(1));assert(deck_model_last_event_id()==before+1&&deck_model_wake_sequence()==wake+1);
}
static void test_pending_key_times_out(){
    /* A pressed key keeps its pressed colour, still (no pulse), until the host confirms; with no answer it goes back
     * after ten seconds. */
    keep_host(1000);tap(key_x(2),key_y(2));
    auto* tile=lv_obj_get_parent(find(lv_screen_active(),"Reopen tab"));assert(tile&&bg_is(tile,ui_palette::PressedBg));
    assert(!lv_anim_get(tile,nullptr));
    keep_host(5000);assert(bg_is(tile,ui_palette::PressedBg)&&!lv_anim_get(tile,nullptr));
    keep_host(6000);assert(!lv_anim_get(tile,nullptr)&&lv_obj_get_style_bg_opa(tile,LV_PART_MAIN)==LV_OPA_COVER);
    assert(lv_color_eq(lv_obj_get_style_bg_color(tile,LV_PART_MAIN),lv_color_hex(ui_palette::Card)));
}
static void test_live_update_in_place(){
    /* A new label or gauge value updates the key in place: a rebuild would drop a touch in progress. */
    deck_button_t live[18]{};int live_count=0;saved_buttons(live,&live_count);
    auto* ring=arc_in(lv_obj_get_parent(find(lv_screen_active(),"45%")));assert(ring&&lv_arc_get_value(ring)==45);  /* the gauge ring shows p */
    const uint32_t structure=deck_model_buttons_version();strcpy(live[0].label,"New tab 2");strcpy(live[6].gauge_text,"80%");live[6].gauge_percent=80;
    assert(deck_model_replace_buttons(live,live_count)&&deck_model_buttons_version()==structure);updates();
    assert(visible("New tab 2")&&visible("80%")&&!find(lv_screen_active(),"45%"));
    assert(arc_in(lv_obj_get_parent(find(lv_screen_active(),"80%")))==ring&&lv_arc_get_value(ring)==80);
}
static void test_wide_keys(){
    /* Wide keys: a media key three slots wide and a timer ring two slots wide; the slots they cover stay free of tiles. */
    deck_button_t saved[18]{};int saved_count=0;saved_buttons(saved,&saved_count);
    deck_button_t wide[18]{};int wide_count=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[
 {"id":1,"label":"Midnight City","sub":"M83","icon":"lc:e12e","color":"#B388FF","span":3,"progress":38},
 {"id":4,"label":"04:56","sub":"Pomodoro","icon":"ok","color":"#FFB74D","span":2,"progress":80,"ring":true},
 {"id":6,"label":"Home","icon":"lc:e0f5","color":"#64B5F6"}]})",wide,18,&wide_count));
    assert(wide_count==3&&wide[0].span==3&&!strcmp(wide[0].sub,"M83")&&wide[0].has_progress&&wide[0].progress==38&&wide[1].ring&&wide[2].span==1);
    {deck_button_t refused[1]{};int refused_count=0;assert(!deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"x","span":4}]})",refused,1,&refused_count));}
    assert(deck_model_replace_buttons(wide,3));updates();
    assert(visible("Midnight City")&&visible("M83")&&visible("04:56")&&visible("Pomodoro")&&visible("Home"));
    capture("wide.ppm");
    /* A new title, artist or progress updates in place: no rebuild while a finger may be on the key. */
    const uint32_t structure=deck_model_buttons_version();strcpy(wide[0].label,"Nightcall");strcpy(wide[0].sub,"Kavinsky");wide[0].progress=64;wide[1].progress=40;strcpy(wide[1].label,"02:00");
    assert(deck_model_replace_buttons(wide,3)&&deck_model_buttons_version()==structure);updates();
    assert(visible("Nightcall")&&visible("Kavinsky")&&visible("02:00")&&!find(lv_screen_active(),"Midnight City"));
    deck_model_replace_buttons(saved,saved_count);deck_model_note_host();updates();
}
/* cJSON recurses once per level on small task stacks: a deeply nested key in a pushed layout (which is also saved
 * and parsed again at boot) must be refused, while the protocol's real depth still parses. */
static void test_deep_nesting_refused(){
    deck_button_t keys[2]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Top","title":{"size":24,"x":[[1]]}}]})",keys,2,&n)&&n==1);
    std::string deep=R"({"buttons":[{"id":1,"label":"x","junk":)";
    for(int i=0;i<64;++i)deep+='[';
    for(int i=0;i<64;++i)deep+=']';
    deep+="}]}";
    assert(!deck_model_buttons_from_json(deep.c_str(),keys,2,&n));
}
static void test_long_labels_stay_inside(){
    /* The longest label and second line the panel keeps end in dots on one line, inside their key. */
    deck_button_t saved[18]{};int saved_count=0;saved_buttons(saved,&saved_count);
    deck_button_t longest[2]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"WWWWWWWWWWWWWWWWWWWWWWWW","title":{"size":28,"bold":true}},
 {"id":2,"label":"WWWWWWWWWWWWWWWWWWWWWWWW","sub":"WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW","span":2,"progress":10}]})",longest,2,&n));
    assert(n==2&&deck_model_replace_buttons(longest,n));updates();
    int checked=0;
    std::vector<lv_obj_t*> stack{lv_screen_active()};
    while(!stack.empty()){auto* at=stack.back();stack.pop_back();for(uint32_t i=0;i<lv_obj_get_child_count(at);++i)stack.push_back(lv_obj_get_child(at,i));
        /* LONG_DOT writes the dots into the text, so the shown text is a shorter run of W ending in "..." (a 800 px
           screen's single key keeps two) */
        if(!lv_obj_check_type(at,&lv_label_class)||strncmp(lv_label_get_text(at),"WW",2))continue;
        assert(strstr(lv_label_get_text(at),"..."));
        lv_area_t text,key;lv_obj_get_coords(at,&text);lv_obj_get_coords(lv_obj_get_parent(at),&key);
        const int line=lv_font_get_line_height(lv_obj_get_style_text_font(at,LV_PART_MAIN));
        assert(text.x1>=key.x1&&text.x2<=key.x2&&text.y1>=key.y1&&text.y2<=key.y2&&lv_area_get_height(&text)==line);++checked;}
    assert(checked==3);capture("long_labels.ppm");
    deck_model_replace_buttons(saved,saved_count);updates();
}
static void test_confirm_key(){
    /* "cf":1: a press needs a 600 ms hold while a ring fills; lifting the finger earlier sends nothing. */
    deck_button_t saved[18]{};int saved_count=0;saved_buttons(saved,&saved_count);
    deck_button_t keys[3]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Shut down","cf":1},{"id":2,"label":"Also","cf":true},{"id":3,"label":"Plain","cf":0}]})",keys,3,&n));
    assert(n==3&&keys[0].confirm&&keys[1].confirm&&!keys[2].confirm);
    assert(deck_model_replace_buttons(keys,n));keep_host(1000);
    auto* tile=lv_obj_get_parent(find(lv_screen_active(),"Shut down"));assert(tile&&!arcs_in(tile));
    const int before=deck_model_last_event_id();
    tap(key_x(1),key_y(1));assert(deck_model_last_event_id()==before&&!arcs_in(tile));
    touch_at={key_x(1),key_y(1)};touching=true;for(int i=0;i<5;++i)step();
    assert(arcs_in(tile)==1&&deck_model_last_event_id()==before);capture("confirm.ppm");
    touching=true;for(int i=0;i<5;++i)step();
    deck_event_t event{};assert(deck_model_events_since(before,&event,1)==1&&event.button_id==1&&!event.hold&&!arcs_in(tile));
    touching=false;updates();assert(deck_model_last_event_id()==before+1);
    /* Sliding off the key before the ring is full cancels too. */
    touch_at={key_x(1),key_y(1)};touching=true;for(int i=0;i<4;++i)step();touch_at={key_x(5),key_y(5)};for(int i=0;i<12;++i)step();
    touching=false;updates();assert(deck_model_last_event_id()==before+1&&!arcs_in(tile));
    /* So does sliding off downward onto the key below, or slowly sideways a few pixels per read. The host stays
     * linked, or the press would be refused for that reason instead. */
    keep_host(1000);touch_at={key_x(1),key_y(1)};touching=true;for(int i=0;i<4;++i)step();touch_at={key_x(1),key_y(7)};for(int i=0;i<12;++i)step();
    touching=false;updates();assert(deck_model_last_event_id()==before+1&&!arcs_in(tile));
    /* Slow means 2 px a read, under LVGL's gesture speed, from 4 px inside the right edge into the gap. */
    keep_host(1000);touch_at={rail_w+pad+key_w-4,key_y(1)};touching=true;for(int i=0;i<4;++i)step();
    for(int i=0;i<12;++i){touch_at.x+=2;step();}
    touching=false;updates();assert(deck_model_last_event_id()==before+1&&!arcs_in(tile));
    /* A quick flick down that stays inside the key is a swipe, and a swipe never presses the key it started on. */
    keep_host(1000);touch_at={key_x(1),key_y(1)-sc(60)};touching=true;for(int i=0;i<2;++i)step();
    for(int i=0;i<6;++i){touch_at.y+=sc(20);step();}
    for(int i=0;i<12;++i)step();
    touching=false;updates();assert(deck_model_last_event_id()==before+1&&!arcs_in(tile));
    /* A screen that comes up under the finger, such as a permission question, cancels the hold: nothing may run on the
     * PC while another screen shows. */
    touch_at={key_x(1),key_y(1)};touching=true;for(int i=0;i<4;++i)step();assert(arcs_in(tile)==1);
    deck_model_request_view(1);for(int i=0;i<12;++i)step();
    touching=false;updates();assert(deck_model_last_event_id()==before+1&&!arcs_in(tile));
    ui_show_view(0);keep_host(1000);
    /* A plain key still presses on a tap. */
    tap(key_x(3),key_y(3));assert(deck_model_last_event_id()==before+2);
    deck_model_replace_buttons(saved,saved_count);updates();
}
static void test_swipe_goes_back(){
    /* In a folder a swipe right asks for Back, a swipe left or up does nothing, and the key under the finger is not
       pressed. On a page of the profile's row a swipe asks for the next or previous page, never past the ends. */
    keep_host(1000);while(!taken().empty()){}
    const int before=deck_model_last_event_id();
    deck_model_set_context_at("chrome","main",true,0,0,1,2);updates();
    drag(key_x(7),key_y(7),key_x(7)+sc(400),key_y(7));assert(taken()==R"({"type":"nav","do":"back","step":-1})"&&taken().empty());
    drag(key_x(10),key_y(10),key_x(10)-sc(400),key_y(10));assert(taken().empty());
    drag(key_x(8),key_y(8),key_x(8),key_y(8)-sc(160));assert(taken().empty());
    deck_model_set_context_at("chrome","main",false,2,3,1,2);updates();
    keep_host(1000);
    drag(key_x(10),key_y(10),key_x(10)-sc(400),key_y(10));assert(taken()==R"({"type":"nav","do":"page","step":1})"&&taken().empty());
    drag(key_x(7),key_y(7),key_x(7)+sc(400),key_y(7));assert(taken()==R"({"type":"nav","do":"page","step":-1})"&&taken().empty());
    deck_model_set_context_at("chrome","main",false,3,3,1,2);keep_host(1000);
    drag(key_x(10),key_y(10),key_x(10)-sc(400),key_y(10));assert(taken().empty());  /* the last page: only the dots shake */
    for(int i=0;i<20;++i)step();
    assert(deck_model_last_event_id()==before&&view_is("keys"));
    deck_model_set_context("chrome","main",true);updates();
}
static void test_feedback_queue(){
    /* Confirmations queue in order instead of overwriting each other. */
    int id=0;deck_feedback_t kind;deck_model_request_feedback(1,DECK_FEEDBACK_OK);deck_model_request_feedback(18,DECK_FEEDBACK_ALERT);
    const uint32_t first=deck_model_take_feedback(&id,&kind);assert(first&&id==1&&kind==DECK_FEEDBACK_OK);
    assert(deck_model_take_feedback(&id,&kind)==first+1&&id==18&&kind==DECK_FEEDBACK_ALERT);assert(!deck_model_take_feedback(&id,&kind));
}
static void test_feedback_after_page_change(){
    /* A folder key's answer arrives after the page it opened: it must not flash the key now in that slot. */
    deck_button_t before[18]{};int before_count=0;saved_buttons(before,&before_count);
    keep_host(1000);ui_show_view(0);updates();tap(key_x(1),key_y(1));
    deck_button_t other{};other.id=1;strcpy(other.label,"Other page");other.color=0xA3B2BC;
    assert(deck_model_replace_buttons(&other,1));updates();auto* tile=lv_obj_get_parent(find(lv_screen_active(),"Other page"));
    deck_model_request_feedback(1,DECK_FEEDBACK_OK);step();assert(tile&&!bg_is(tile,ui_palette::OkBg));updates();
    /* Feedback nobody pressed for (the control API) still shows: green at once, faded back to the key's colour soon after. */
    deck_model_request_feedback(1,DECK_FEEDBACK_OK);step();assert(bg_is(tile,ui_palette::OkBg));
    updates();assert(!bg_is(tile,ui_palette::OkBg));
    assert(deck_model_replace_buttons(before,before_count));keep_host(1000);
}
static void test_host_disconnect_reconnect(){
    /* Without host pings the rail says NO PC, the cockpit screens say so, a key flashes red; pings bring it all back. */
    keep_host(1000);assert(!visible("NO PC"));tick+=4000;lv_tick_inc(4000);updates();
    assert(visible("NO PC")&&ui_debug_visible_text(status,sizeof(status))==0&&strstr(status,"\"pc\":false"));
    ui_show_view(1);updates();assert(visible("PC not connected")&&visible("Start Tessera on the PC, or check the USB cable"));
    ui_show_view(0);updates();
    /* The red flash says nothing runs, so nothing is kept for a PC that wakes up or answers later. */
    const int before=deck_model_last_event_id();tap(key_x(1),key_y(1));assert(deck_model_last_event_id()==before);
    auto* tile=lv_obj_get_parent(find(lv_screen_active(),"Close tab"));
    assert(lv_color_eq(lv_obj_get_style_bg_color(tile,LV_PART_MAIN),lv_color_hex(ui_palette::AlertBg))&&!lv_anim_get(tile,nullptr));
    ui_show_view(1);deck_model_note_host();updates();
    assert(!visible("NO PC")&&!visible("Start Tessera on the PC, or check the USB cable")&&!visible("PC not connected"));
    assert(ui_debug_visible_text(status,sizeof(status))==0&&strstr(status,"\"pc\":true"));
    ui_show_view(0);updates();
}
static const char* const T3Lanes=R"({"t3":[
 {"id":"0000000a","n":"Pick the scroll approach","p":"tessera-deck","s":"w","x":"","at":"11:05"},
 {"id":"0000000b","n":"Port the touch driver","p":"tessera-deck","s":"r","x":"Running tests","at":"11:02"},
 {"id":"0000000c","n":"Nightly build","p":"tessera-deck","s":"d","x":"Merged","at":"09:40"}]})";
static const char* const T3Question=R"({"id":"0000000a","n":"Pick the scroll approach","p":"tessera-deck","k":"abc123_-","s":"w",
 "q":[{"h":"Scrolling","t":"How should long messages scroll?","o":["Snapshot","Label","Pages"]}],"r":["Now open a pull request"]})";
static lv_obj_t* find_shown(lv_obj_t* root,const char* text){if(lv_obj_check_type(root,&lv_label_class)&&!strcmp(lv_label_get_text(root),text)&&shown(root))return root;for(uint32_t i=0;i<lv_obj_get_child_count(root);++i)if(auto* result=find_shown(lv_obj_get_child(root,i),text))return result;return nullptr;}
static void press(const char* text){auto* found=find_shown(lv_screen_active(),text);if(!found)fprintf(stderr,"no label %s\n",text);assert(found);lv_area_t area;lv_obj_get_coords(found,&area);tap((area.x1+area.x2)/2,(area.y1+area.y2)/2);}
static void t3_back(){press(LV_SYMBOL_LEFT);}  /* the opened thread's Back button (the keys' one is on a hidden screen) */
static void test_t3_lanes(){
    /* T3 Code: one lane per thread, the waiting one first and called out; nothing jumps to the screen by itself. */
    keep_host(1000);while(!taken().empty()){}
    assert(deck_model_t3_from_json(T3Lanes));updates();assert(view_is("keys"));
    tap(rail_x(),rail_y(1));assert(view_is("t3"));
    assert(visible("Pick the scroll approach")&&visible("Waiting for you")&&visible("Working")&&visible("Done")&&visible("One needs you"));
    capture("t3.ppm");
    /* Bad handles and too many lanes are refused whole. */
    assert(!deck_model_t3_from_json(R"({"t3":[{"id":"a\"b","n":"x"}]})"));
    assert(!deck_model_t3_from_json(R"({"t3":[{"id":"0000000A","n":"x"}]})"));
    assert(!deck_model_t3_from_json(R"({"t3":[{"id":"00000001"},{"id":"00000002"},{"id":"00000003"},{"id":"00000004"},{"id":"00000005"},{"id":"00000006"},{"id":"00000007"}]})"));
}
static void row_action(const char* name,int which){  /* which: 0 Settle, 1 Snooze: icons at the row's right end */
    auto* row=lv_obj_get_parent(find(lv_screen_active(),name));lv_area_t area;lv_obj_get_coords(row,&area);
    tap(area.x2-16-(which?36:72+12+36),(area.y1+area.y2)/2);
}
static void test_t3_settle_and_snooze(){
    /* Each row has Settle and Snooze; Snooze asks how long first. Both go to the host; the row fades meanwhile. */
    keep_host(1000);while(!taken().empty()){}
    row_action("Nightly build",0);
    assert(taken()==R"({"type":"t3","do":"settle","id":"0000000c"})"&&taken().empty());
    assert(lv_obj_get_style_opa(lv_obj_get_parent(find(lv_screen_active(),"Nightly build")),LV_PART_MAIN)<LV_OPA_COVER);
    row_action("Port the touch driver",1);assert(taken().empty()&&visible("Snooze until")&&visible("Tomorrow, 9:00"));
    capture("t3-snooze.ppm");
    press("3 hours");assert(taken()==R"({"type":"t3","do":"snooze","id":"0000000b","for":"3h"})"&&!visible("Snooze until"));
    row_action("Pick the scroll approach",1);press("Cancel");assert(taken().empty()&&!visible("Snooze until"));
    assert(deck_model_t3_from_json(R"({"t3":[]})"));updates();assert(deck_model_t3_from_json(T3Lanes));updates();  /* fresh rows */
}
static void test_t3_words_change_in_place(){
    /* New words from a working thread change only its labels: the lanes stay, so a tap on one is not lost. */
    auto* lane=lv_obj_get_parent(find(lv_screen_active(),"Port the touch driver"));auto* words=find(lv_screen_active(),"tessera-deck  \xC2\xB7  Running tests");
    assert(lane&&words);
    std::string next=T3Lanes;next.replace(next.find("Running tests"),13,"Using Bash");
    assert(deck_model_t3_from_json(next.c_str()));updates();
    assert(lv_obj_get_parent(find(lv_screen_active(),"Port the touch driver"))==lane&&!strcmp(lv_label_get_text(words),"tessera-deck  \xC2\xB7  Using Bash"));
    assert(deck_model_t3_from_json(T3Lanes));updates();
}
static void test_t3_open_answer_close(){
    /* A tap opens the thread; its question's options answer it by number; Back closes it. */
    keep_host(1000);while(!taken().empty()){}
    press("Pick the scroll approach");assert(taken()==R"({"type":"t3","do":"open","id":"0000000a","w":626})"&&taken().empty());
    assert(visible("Loading\xE2\x80\xA6"));
    assert(deck_model_t3_detail_from_json(T3Question));
    assert(deck_model_t3_text_from_json(R"({"id":"0000000a","i":0,"n":2,"t":"## The plan\n\nDraw the **message** once, "})"));
    assert(deck_model_t3_text_from_json(R"({"id":"0000000a","i":1,"n":2,"t":"then move the `picture`."})"));
    updates();assert(visible("How should long messages scroll?")&&visible("Snapshot")&&visible("Stop the thread"));
    char text[128];uint32_t version=0;assert(deck_model_t3_text("0000000a",text,sizeof(text),&version)>0&&strstr(text,"**message**"));
    capture("t3-question.ppm");
    press("Label");assert(taken()==R"({"type":"t3","do":"answer","id":"0000000a","k":"abc123_-","a":[1]})"&&taken().empty());
    assert(visible("Sent")&&!visible("Stop the thread"));  /* once sent, the column waits for the thread to move on */
    /* The largest keyed answer still fits the outgoing line. */
    const std::string multi=R"({"h":"Choose","t":"Which?","m":1,"o":["Alpha","Beta","Gamma","Delta"]})";
    const std::string many=R"({"id":"0000000a","n":"Pick","k":"12345678","s":"w","q":[)"+multi+","+multi+","+multi+"]}";
    assert(deck_model_t3_detail_from_json(many.c_str()));updates();
    for(int q=0;q<3;++q){
        deck_model_note_host();  /* keep the simulated link alive throughout the 15 taps */
        press("Alpha");press("Beta");press("Gamma");press("Delta");press(q==2?"Send answer":"Next");
    }
    assert(taken()==R"({"type":"t3","do":"answer","id":"0000000a","k":"12345678","a":[[0,1,2,3],[0,1,2,3],[0,1,2,3]]})");
    /* The thread finished: T3's suggested next message shows, with Send; there are no canned replies. */
    std::string done=T3Question;done.replace(done.find(R"("s":"w")"),7,R"("s":"d")");
    assert(deck_model_t3_detail_from_json(done.c_str()));updates();
    assert(visible("Suggested next message")&&visible("Now open a pull request")&&!visible("Continue")&&!visible("Reply"));
    press("Send");assert(taken()==R"({"type":"t3","do":"reply","id":"0000000a","k":"abc123_-","r":0})");
    /* No suggestion: the column is empty. */
    std::string bare=done;bare.replace(bare.find(R"(,"r":["Now open a pull request"])"),strlen(R"(,"r":["Now open a pull request"])"),"");
    assert(deck_model_t3_detail_from_json(bare.c_str()));updates();
    assert(!visible("Suggested next message")&&!visible("Send"));
    assert(!deck_model_t3_detail_from_json(R"({"id":"0000000a","n":"x","s":"d","r":["one","two"]})"));  /* one suggestion at most */
    t3_back();assert(taken()==R"({"type":"t3","do":"close","id":"0000000a"})"&&view_is("t3"));
    assert(visible("Port the touch driver")&&deck_model_t3_text("0000000a",text,sizeof(text),&version)<0);
    /* Without the PC nobody would hear an answer: nothing is sent. */
    press("Pick the scroll approach");while(!taken().empty()){}
    assert(deck_model_t3_detail_from_json(T3Question));updates();
    tick+=4000;lv_tick_inc(4000);updates();press("Snapshot");assert(taken().empty());
    deck_model_note_host();updates();
    /* A detail for another thread does not show under this one's name. */
    assert(deck_model_t3_detail_from_json(R"({"id":"0000000c","n":"Nightly build","s":"d"})"));updates();assert(!visible("Nightly build"));
    /* ... nor does its late message: the model holds it, but not as the open thread's. */
    assert(deck_model_t3_text_from_json(R"({"id":"0000000c","i":0,"n":1,"t":"late words"})"));updates();
    assert(deck_model_t3_text("0000000a",text,sizeof(text),&version)<0&&deck_model_t3_text("0000000c",text,sizeof(text),&version)>0);
    t3_back();while(!taken().empty()){}
}
static void test_t3_history_and_tiles(){
    /* Settled-thread history paging + restore, and bounded AD_T3_TILE picture assembly. */
    keep_host(1000);while(!taken().empty()){}
    press("Settled threads");assert(taken()==R"({"type":"t3","do":"settled","id":""})"&&taken().empty());
    assert(deck_model_t3_from_json(R"({"history":true,"prev":false,"more":true,"t3":[
     {"id":"0000001a","n":"Archived refactor","p":"tessera-deck","s":"i","x":"","at":"08:00"}]})"));
    updates();assert(visible("Archived refactor")&&visible("Restore")&&visible("Older")&&!visible("Newer"));
    press("Older");assert(taken()==R"({"type":"t3","do":"older","id":""})"&&taken().empty());
    press("Restore");assert(taken()==R"({"type":"t3","do":"restore","id":"0000001a"})"&&taken().empty());
    press("Back");updates();assert(taken().empty()&&visible("Pick the scroll approach"));

    /* Open thread and send a valid 626x2 (1252 px) RLE picture in two chunks: 5 runs of 250 + 1 run of 2. */
    press("Pick the scroll approach");assert(taken()==R"({"type":"t3","do":"open","id":"0000000a","w":626})");
    assert(deck_model_t3_detail_from_json(T3Question));updates();
    /* Bad width, wrong id, out-of-order offset, or bad pixel count are refused. */
    assert(!deck_model_t3_tile_from_json(R"({"id":"0000000a","w":100,"h":2,"i":0,"n":4,"d":"AAAA"})"));
    assert(!deck_model_t3_tile_from_json(R"({"id":"0000000b","w":626,"h":2,"i":0,"n":4,"d":"AAAA"})"));
    assert(!deck_model_t3_tile_from_json(R"({"id":"0000000a","w":626,"h":2,"i":4,"n":8,"d":"AAAA"})"));
    assert(!deck_model_t3_tile_from_json(R"({"id":"0000000a","w":626,"h":2,"i":0,"n":4,"d":"CgAA"})"));
    /* 6 runs x 3 bytes = 18 bytes -> 24 base64 chars (12 + 12): 5x(250,0x18,0xE3) + 1x(2,0xFF,0xFF). */
    /* Base64 of [250,0x18,0xe3] is "+hjj"; [2,0xff,0xff] is "Av//". */
    assert(deck_model_t3_tile_from_json(R"({"id":"0000000a","w":626,"h":2,"i":0,"n":24,"d":"+hjj+hjj+hjj"})"));
    assert(deck_model_t3_tile_from_json(R"({"id":"0000000a","w":626,"h":2,"i":12,"n":24,"d":"+hjj+hjjAv//"})"));
    updates();
    assert(!visible("Loading the latest message\xE2\x80\xA6"));
    t3_back();while(!taken().empty()){}
}
static void test_discord(){
    keep_host(1000);while(!taken().empty()){}
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"discord"}]})"));
    const uint32_t v0=deck_model_discord_version();
    assert(deck_model_discord_from_json(R"({"title":"Lobby","ready":true,"page":0,"pages":0,"channels":["Gaming"],"users":[{"id":"123","name":"Alex","level":180,"speaking":true}]})"));
    assert(deck_model_discord_version()!=v0);
    const uint32_t v1=deck_model_discord_version();
    assert(deck_model_discord_from_json(R"({"title":"Lobby","ready":true,"page":1,"pages":1,"channels":["Gaming"],"users":[{"id":"123","name":"Alex","level":180,"speaking":true}]})"));
    assert(deck_model_discord_version()==v1);  /* identical state does not bump version */
    assert(!deck_model_discord_from_json(R"({"users":[{"id":"bad","level":5}]})"));
    assert(!deck_model_discord_from_json(R"({"users":[{"id":"123","level":201}]})"));
    assert(!deck_model_discord_from_json(R"({"users":[{"id":"123","level":50.5}]})"));
    assert(!deck_model_discord_from_json(R"({"channels":"bad","users":[]})"));
    updates();ui_show_view(5);updates();
    assert(visible("Alex")&&visible("180 %")&&visible("Lobby"));
    while(!taken().empty()){}
    press("Mute");
    const std::string mute_line=taken();
    assert(mute_line.find("\"do\":\"mute\"")!=std::string::npos&&mute_line.find("\"level\"")==std::string::npos);
    press("Gaming");assert(taken().find("\"do\":\"join\",\"level\":0")!=std::string::npos);
    touch_at={rail_w+pad+(content_w-5*gap)/12,height/2};
    touching=true;updates();
    while(!taken().empty()){}  // Only the release message proves the drag kept its user ID.
    touching=false;updates();
    assert(taken().find("\"do\":\"volume\",\"id\":\"123\"")!=std::string::npos);
    while(!taken().empty()){}
    assert(deck_model_discord_from_json(R"({"title":"Offline","users":[]})"));
    updates();assert(visible("Offline")&&!visible("Alex")&&!visible("Gaming"));
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"t3"},{"k":"mixer"},{"k":"status"}]})"));
    ui_show_view(0);updates();
}
static void test_mixer(){
    /* Mixer: dragging a fader and tapping mute both tell the host which sound and what to do. */
    assert(deck_model_faders_from_json(R"({"faders":[
 {"id":"speaker","name":"Master","level":62,"color":"#58E09B"},{"id":"app:Spotify.exe","name":"Spotify","level":38,"color":"#B388FF"},
 {"id":"app:chrome.exe","name":"Chrome","level":80,"color":"#F2B94B"},{"id":"app:Discord.exe","name":"Discord","level":45,"muted":true,"color":"#7C8CF8"},
 {"id":"mic","name":"Mic","level":70,"mic":true,"color":"#4DD0E1"}]})"));
    ui_show_view(2);updates();assert(visible("Master")&&visible("62 %")&&visible("Muted")&&visible("Mic"));
    capture("mixer.ppm");
    auto *digits=find(lv_screen_active(),"62 %");
    tap(fader_x(),fader_y());const std::string moved=taken();
    assert(moved.rfind(R"({"type":"fader","id":"speaker","level":7)",0)==0);while(!taken().empty()){}
    assert(!visible("62 %"));
    /* The number holds between samples during a drag, then catches up immediately on release. */
    touch_at={fader_x(),fader_y()+track_h/4};touching=true;step();
    const std::string middle=lv_label_get_text(digits);
    touch_at.y+=track_h/4;step();step();step();  /* 120 ms after the previous sample */
    assert(middle==lv_label_get_text(digits));
    step();assert(middle!=lv_label_get_text(digits));
    touch_at.y-=track_h/4;step();assert(middle!=lv_label_get_text(digits));
    touching=false;step();assert(middle==lv_label_get_text(digits));
    while(!taken().empty()){}
    tap(fader_x(),mute_y());assert(taken()==R"({"type":"mute","id":"speaker"})");
    assert(!deck_model_faders_from_json(R"({"faders":[{"id":"x","name":"x","color":"red"}]})"));
}
static void test_rail_shortcuts(){
    /* The rail: the host chooses the screens and adds shortcuts to a page; a shortcut tells the host and shows the keys. */
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"t3"},{"k":"status"},{"k":"page","i":"lc:e0e8","p":"Chrome","g":"main"},{"k":"page","i":"lc:e093","p":"coding","g":"main"}]})"));
    assert(!deck_model_rail_from_json(R"({"rail":[{"k":"weather"}]})")&&!deck_model_rail_from_json(R"({"rail":[{"k":"page","i":"lc:e0e8"}]})"));
    ui_show_view(1);updates();capture("rail.ppm");
    deck_model_note_host();  /* a shortcut does something only with the PC there */
    tap(rail_x(),rail_y(3));
    assert(taken()==R"({"type":"rail","i":3})"&&taken().empty()&&view_is("keys"));
}
static void test_rail_back_after_shortcut(){
    /* Keys while the keys show (after a shortcut) asks the host to go back; from another screen it only switches. */
    tap(rail_x(),rail_y(0));assert(taken()==R"({"type":"rail","i":0})"&&taken().empty());
    tap(rail_x(),rail_y(2));assert(view_is("status"));
    tap(rail_x(),rail_y(0));assert(taken().empty()&&view_is("keys"));
    /* A shortcut that runs steps tells the host and keeps the screen: here, status. */
    tap(rail_x(),rail_y(2));
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"t3"},{"k":"status"},{"k":"act","i":"lc:e09e"}]})"));updates();
    tap(rail_x(),rail_y(3));assert(taken()==R"({"type":"rail","i":3})"&&view_is("status"));
    tap(rail_x(),rail_y(0));assert(taken().empty()&&view_is("keys"));
    tap(rail_x(),rail_y(2));
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"t3"}]})"));updates();
    tap(rail_x(),rail_y(1));assert(view_is("t3"));
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"t3"},{"k":"mixer"},{"k":"status"}]})"));updates();ui_show_view(0);updates();
}
static void test_panel_lock(){
    /* AD_PANEL_LOCK 1: keys and the rail ignore taps; the logo becomes a lock badge, and only a 2 s hold on it
       unlocks the panel and tells the host. */
    keep_host(1000);while(!taken().empty()){}
    deck_model_set_locked(true);updates();capture("locked.ppm");
    const int before=deck_model_last_event_id();
    tap(key_x(1),key_y(1));hold(key_x(4),key_y(4),700);assert(deck_model_last_event_id()==before);
    tap(rail_x(),rail_y(1));assert(view_is("keys"));
    drag(key_x(7),key_y(7),key_x(7)+sc(400),key_y(7));assert(taken().empty());
    hold(rail_x(),logo_y(),1000);assert(deck_model_locked()&&taken().empty());
    hold(rail_x(),logo_y(),2200);assert(!deck_model_locked()&&taken()==R"({"type":"unlocked"})"&&taken().empty());
    keep_host(1000);tap(key_x(1),key_y(1));assert(deck_model_last_event_id()==before+1);
}
static void test_lock_covers_t3_and_mixer(){
    /* A locked panel still shows the threads, but opening one, the faders and mute do nothing until it is unlocked. */
    keep_host(1000);while(!taken().empty()){}
    deck_model_set_locked(true);ui_show_view(1);updates();assert(visible("Pick the scroll approach"));
    press("Pick the scroll approach");assert(taken().empty()&&visible("Pick the scroll approach"));
    /* An opened thread stays open: Back does nothing while locked. */
    deck_model_set_locked(false);updates();press("Pick the scroll approach");while(!taken().empty()){}
    deck_model_set_locked(true);updates();t3_back();assert(taken().empty()&&visible("Loading\xE2\x80\xA6"));
    deck_model_set_locked(false);updates();t3_back();assert(taken()==R"({"type":"t3","do":"close","id":"0000000a"})");
    deck_model_set_locked(true);updates();
    ui_show_view(2);updates();tap(fader_x(),fader_y());tap(fader_x(),mute_y());assert(taken().empty());
    deck_model_set_locked(false);updates();tap(fader_x(),mute_y());assert(taken()==R"({"type":"mute","id":"speaker"})");
    tap(fader_x(),mute_y());while(!taken().empty()){}ui_show_view(0);updates();
}
static void test_about_sheet(){
    /* A long press on the logo opens a sheet with the firmware, the PC link and a brightness slider; a tap outside closes it. */
    keep_host(1000);tap(rail_x(),logo_y());assert(!visible("Brightness"));
    hold(rail_x(),logo_y(),700);assert(visible("Tessera")&&visible("Firmware 9.8.7")&&visible("PC connected")&&visible("Brightness")&&visible("100 %"));
    capture("about.ppm");
    int level=0;bool save=false;while(deck_model_take_brightness_request(&level,&save)){}
    tap(slider_x(),slider_y());assert(deck_model_take_brightness_request(&level,&save)&&save&&level>30&&level<70&&deck_model_brightness()==level);
    char shown_level[8];snprintf(shown_level,sizeof(shown_level),"%d %%",level);assert(visible(shown_level));
    const int before=deck_model_last_event_id();
    tap(key_x(12),key_y(12));assert(!visible("Brightness")&&deck_model_last_event_id()==before);
    /* A locked panel has no logo to hold. */
    deck_model_set_locked(true);updates();hold(rail_x(),logo_y(),700);assert(!visible("Brightness"));deck_model_set_locked(false);updates();
    while(!taken().empty()){}
}
static void test_status_screen(){
    /* Status: the PC's readings, and the first one over its limit is named in the heading. */
    assert(deck_model_stats_from_json(R"({"stats":[
 {"name":"CPU load","value":"3","unit":"%","p":3,"color":"#58E09B"},{"name":"CPU temp","value":"50","unit":"C","p":50,"color":"#58E09B"},
 {"name":"RAM","value":"55","unit":"%","p":55,"color":"#64B5F6"},{"name":"Disk","value":"90","unit":"%","p":90,"color":"#FFB74D","warn":true},
 {"name":"GPU load","value":"0","unit":"%","p":0,"color":"#B388FF"},{"name":"GPU temp","value":"31","unit":"C","p":31,"color":"#B388FF"},
 {"name":"VRAM","value":"14","unit":"%","p":14,"color":"#B388FF"},{"name":"Network","value":"244","unit":"KB/s","p":20,"color":"#A3B2BC"}]})"));
    ui_show_view(3);updates();assert(visible("CPU load")&&visible("Disk is high")&&visible("244")&&visible("KB/s"));
    capture("status.ppm");
    /* A value that fits keeps the big font (40 px on a small screen and 60 px on a large one, as ui_init picks it); a long
       one steps down. */
    const lv_font_t* big=&fq_font_montserrat_60;
    auto font_of=[](const char* value){auto* text=find(lv_screen_active(),value);assert(text);return lv_obj_get_style_text_font(text,LV_PART_MAIN);};
    assert(font_of("244")==big);
    /* The longest values host/cockpit.py really sends fit their card with the unit beside them. */
    std::string longest=R"({"stats":[{"name":"Download","value":"123.4M","unit":"/s","p":100},
 {"name":"Uptime","value":"12d 23h","unit":"","p":100},{"name":"CPU clock","value":"4800","unit":"MHz","p":80},
 {"name":"GPU fan","value":"2450","unit":"RPM","p":80},{"name":"Uptime","value":"23h 59m","unit":"","p":14},
 {"name":"Uptime","value":"3d 23h","unit":"","p":40}]})";
    assert(deck_model_stats_from_json(longest.c_str()));
    ui_show_view(3);updates();capture("status_long.ppm");
    int clipped=0;
    for(const char* value:{"123.4M","12d 23h","4800","2450","23h 59m","3d 23h"}){
        auto* row=lv_obj_get_parent(find(lv_screen_active(),value));
        lv_area_t room;lv_obj_get_coords(row,&room);
        for(uint32_t i=0;i<lv_obj_get_child_count(row);++i){lv_area_t part;lv_obj_get_coords(lv_obj_get_child(row,i),&part);
            if(part.x2>room.x2){fprintf(stderr,"%s: ends at %d, the card's room at %d\n",value,(int)part.x2,(int)room.x2);++clipped;}}}
    assert(!clipped);
    assert(font_of("123.4M")!=big&&font_of("12d 23h")!=big&&font_of("23h 59m")!=big);
    assert(font_of("4800")==big&&font_of("2450")==big);
    /* The same card with a short value again gets the big font back. */
    longest.replace(longest.find("123.4M"),6,"9");assert(deck_model_stats_from_json(longest.c_str()));updates();assert(font_of("9")==big);
    /* Twelve readings make three rows of four, and every card is whole on the screen. A thirteenth is refused. */
    const std::string twelve=R"({"stats":[{"name":"CPU load","value":"12","unit":"%","p":12},{"name":"CPU temp","value":"61","unit":"C","p":61},
 {"name":"RAM","value":"48","unit":"%","p":48,"color":"#64B5F6"},{"name":"Disk","value":"71","unit":"%","p":71,"color":"#64B5F6"},
 {"name":"GPU load","value":"97","unit":"%","p":97,"color":"#B388FF"},{"name":"GPU temp","value":"88","unit":"C","p":88,"color":"#FFB74D","warn":true},
 {"name":"VRAM","value":"64","unit":"%","p":64,"color":"#B388FF"},{"name":"Download","value":"2.4M","unit":"/s","p":24,"color":"#A3B2BC"},
 {"name":"Upload","value":"310K","unit":"/s","p":3,"color":"#A3B2BC"},{"name":"Uptime","value":"3d 4h","p":44,"color":"#A3B2BC"},
 {"name":"CPU clock","value":"4800","unit":"MHz","p":80},{"name":"CPU power","value":"54","unit":"W","p":21})";
    assert(deck_model_stats_from_json((twelve+"]}").c_str()));
    ui_show_view(3);keep_host(1000);capture("status_12.ppm");
    for(const char* name:{"CPU load","Disk","GPU load","VRAM","Upload","CPU power"}){
        auto* card=lv_obj_get_parent(find(lv_screen_active(),name));assert(card&&shown(card));
        lv_area_t at;lv_obj_get_coords(card,&at);
        if(at.y2>=height||at.x2>=width){fprintf(stderr,"%s: card ends at %d,%d on a %dx%d screen\n",name,(int)at.x2,(int)at.y2,width,height);assert(false);}}
    assert(!deck_model_stats_from_json((twelve+R"(,{"name":"FPS","value":"60"}]})").c_str()));
    assert(deck_model_stats_from_json(R"({"stats":[{"name":"CPU load","value":"9","unit":"%","p":9}]})"));updates();assert(visible("9")&&visible("All good"));
    ui_show_view(0);updates();assert(visible("New tab 2"));
}
/* A 72 x 72 ADI1 image of `frames` frames colored by n, in runs of at most `longest` pixels; *crc gets its CRC-32. */
static std::vector<uint8_t> image_blob(unsigned n,int frames,int longest,uint32_t* crc,uint8_t side=72){
    std::vector<uint8_t> blob={'A','D','I','1',side,side,static_cast<uint8_t>(frames)};
    for(int f=0;f<frames;++f){std::vector<uint8_t> runs;int left=side*side;while(left>0){const int run=left>longest?longest:left;runs.push_back(static_cast<uint8_t>(run));runs.push_back(static_cast<uint8_t>(n));runs.push_back(static_cast<uint8_t>(f));runs.push_back(7);runs.push_back(255);left-=run;}
    blob.push_back(100);blob.push_back(0);const uint32_t len=runs.size();for(int i=0;i<4;++i)blob.push_back((len>>(8*i))&255);blob.insert(blob.end(),runs.begin(),runs.end());}
    uint32_t c=~0u;for(auto b:blob){c^=b;for(int k=0;k<8;++k)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}*crc=~c;
    return blob;}
/* Sends a 72 x 72 image of `frames` frames as the host does, as id im:<n in hex>; returns the AD_IMG_END answer. */
static std::string upload_image(unsigned n,int frames,uint8_t side=160){
    uint32_t c=0;const std::vector<uint8_t> blob=image_blob(n,frames,255,&c,side);
    char id[32];snprintf(id,sizeof id,"im:%012x",n);std::string reply;
    deck_image_command((std::string("AD_IMG_BEGIN ")+id+" "+std::to_string(blob.size())+" "+std::to_string(c)).c_str(),reply);
    for(size_t at=0;at<blob.size();at+=300){std::string hexed;for(size_t i=at;i<blob.size()&&i<at+300;++i){char two[3];snprintf(two,3,"%02x",blob[i]);hexed+=two;}deck_image_command(("AD_IMG_DATA "+std::to_string(at)+" "+hexed).c_str(),reply);}
    reply.clear();deck_image_command("AD_IMG_END",reply);return reply;}
static void test_image_cache(){
    /* Image cache: animated frames are counted, the 16 MiB limit holds, least recently used images go first, referenced ones stay. */
    auto upload=[](unsigned n,int frames){return upload_image(n,frames);};
    assert(deck_image_size(6)==160&&deck_image_size(7)==112&&deck_image_size(8)==104);
    assert(upload(1,5)=="AD_IMG_END INVALID");
    auto id_of=[](unsigned n){static char buffer[4][32];static int slot=0;char* id=buffer[slot++&3];snprintf(id,32,"im:%012x",n);return static_cast<const char*>(id);};
    size_t bytes=0,cached=0;
    /* Each page shows one image: the layout trims the cache to 16 MiB, oldest first, as the host trims its record. */
    for(unsigned n=1;n<=60;++n){assert(upload(n,4)==std::string("AD_IMG_END OK ")+id_of(n));deck_image_keep({id_of(n)});deck_image_cache_stats(&bytes,&cached);assert(bytes<=16u*1024*1024);}
    assert(cached==54&&deck_image_get(id_of(60))&&!deck_image_get(id_of(1)));
    {/* A page reusing an old image plus a new one: the upload evicts nothing, the layout drops the oldest other. */
    const unsigned oldest=61-cached;assert(deck_image_get(id_of(oldest))&&deck_image_get(id_of(oldest+1)));
    assert(upload(70,4)==std::string("AD_IMG_END OK ")+id_of(70)&&deck_image_get(id_of(oldest)));
    deck_image_keep({id_of(70),id_of(oldest)});deck_image_cache_stats(&bytes,&cached);
    assert(bytes<=16u*1024*1024&&deck_image_get(id_of(oldest))&&deck_image_get(id_of(70))&&!deck_image_get(id_of(oldest+1)));}
    {/* Uploads alone may pass 16 MiB by one page; past that, with every image on screen, the panel says FULL. */
    std::vector<std::shared_ptr<const DeckImage>> held;for(unsigned n=1;n<=70;++n)if(auto image=deck_image_get(id_of(n)))held.push_back(image);
    std::string reply;unsigned n=100;while((reply=upload(n,4))!="AD_IMG_END FULL"){assert(reply==std::string("AD_IMG_END OK ")+id_of(n)&&n<200);if(auto image=deck_image_get(id_of(n)))held.push_back(image);++n;}
    deck_image_cache_stats(&bytes,&cached);assert(bytes>16u*1024*1024&&bytes<=16u*1024*1024+18u*160*160*3*4&&!deck_image_get(id_of(n)));
    held.clear();deck_image_keep({id_of(n-1)});deck_image_cache_stats(&bytes,&cached);assert(bytes<=16u*1024*1024&&deck_image_get(id_of(n-1)));
    /* Replacing a cached image keeps the size and count but still counts as a new image for a waiting key. */
    const size_t stable=bytes;for(int round=0;round<5;++round){const uint32_t gen=deck_image_generation();const size_t was=cached;assert(upload(n-1,4).rfind("AD_IMG_END OK",0)==0);deck_image_cache_stats(&bytes,&cached);assert(bytes==stable&&cached==was&&deck_image_generation()!=gen);}}
    assert(upload(41,1)==std::string("AD_IMG_END OK ")+id_of(41));
}
static void test_image_upload_ack(){
    /* AD_IMG_BEGIN with a 4th token "ack": lines of up to 512 bytes, AD_IMG_DATA OK <bytes> every 2048 bytes and at
     * the end, INVALID once for a refused line. Without it the panel stays silent and keeps the 380-byte limit. */
    uint32_t crc=0;const std::vector<uint8_t> blob=image_blob(0x3e8,1,1,&crc);  /* 25,933 bytes, one pixel a run */
    const std::string id="im:0000000003e8",begin="AD_IMG_BEGIN "+id+" "+std::to_string(blob.size())+" "+std::to_string(crc);
    auto data=[&](size_t at,size_t bytes){std::string line="AD_IMG_DATA "+std::to_string(at)+" ";
        for(size_t i=at;i<at+bytes&&i<blob.size();++i){char two[3];snprintf(two,3,"%02x",blob[i]);line+=two;}return line;};
    auto send=[](const std::string& line){std::string reply;assert(deck_image_command(line.c_str(),reply));return reply;};
    auto answers=[&](const std::string& first,size_t chunk){std::vector<std::string> said;const std::string start=send(first);
        if(!start.empty())said.push_back(start);
        for(size_t at=0;at<blob.size();at+=chunk){const std::string reply=send(data(at,chunk));if(!reply.empty())said.push_back(reply);}
        return said;};
    /* The 3-token form: 380 bytes a line, no answer until AD_IMG_END; 381 bytes is refused, still silently. */
    assert(answers(begin,380).empty()&&send("AD_IMG_END")=="AD_IMG_END OK "+id);
    assert(answers(begin,381).empty()&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    assert(answers(begin,512).empty()&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    /* With "ack": 512 bytes (1,024 digits) a line, answered at every 2048 bytes and once all bytes are in. */
    std::vector<std::string> wanted;for(size_t n=2048;n<blob.size();n+=2048)wanted.push_back("AD_IMG_DATA OK "+std::to_string(n));
    wanted.push_back("AD_IMG_DATA OK "+std::to_string(blob.size()));
    assert(answers(begin+" ack",512)==wanted&&send("AD_IMG_END")=="AD_IMG_END OK "+id);
    /* After an upload with "ack" the next 3-token upload is silent again. */
    assert(answers(begin,380).empty()&&send("AD_IMG_END")=="AD_IMG_END OK "+id);
    /* A refused line answers INVALID once, and AD_IMG_END then says INVALID: a wrong offset, too long, not hex. */
    assert(send(begin+" ack").empty()&&send(data(0,512)).empty()&&send(data(1024,512))=="AD_IMG_DATA INVALID");
    assert(send(data(512,512)).empty()&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    assert(send(begin+" ack").empty()&&send(data(0,513))=="AD_IMG_DATA INVALID"&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    assert(send(begin+" ack").empty()&&send("AD_IMG_DATA 0 41444g")=="AD_IMG_DATA INVALID"&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    assert(send(begin+" ack").empty()&&send("AD_IMG_DATA x")=="AD_IMG_DATA INVALID"&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    assert(send(begin+" ack").empty()&&send("AD_IMG_DATA 0 ")=="AD_IMG_DATA INVALID"&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    /* A refused BEGIN with "ack" answers its first line, so the host does not wait for a window. */
    assert(send("AD_IMG_BEGIN im:bad "+std::to_string(blob.size())+" 1 ack").empty()&&send(data(0,512))=="AD_IMG_DATA INVALID");
    assert(send(data(512,512)).empty()&&send("AD_IMG_END")=="AD_IMG_END INVALID");
    /* Any other 4th token, or more tokens, is refused and stays silent. */
    for(const char* extra:{" nack"," ackx"," ac"," ack 1"," ACK"}){
        assert(answers(begin+extra,512).empty()&&send("AD_IMG_END")=="AD_IMG_END INVALID");}
}
static void test_key_styling(){
    /* Styling: own colors replace the defaults; a bad color rejects the whole page. */
    deck_button_t styled[2]{};int styled_count=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Hot","bg":"#102030","text_color":"#FFAA00","border":"#00FF00"},{"id":2,"label":"Plain"}]})",styled,2,&styled_count));
    assert(styled_count==2&&styled[0].style==(DECK_STYLE_BG|DECK_STYLE_TEXT|DECK_STYLE_BORDER)&&styled[0].bg==0x102030&&styled[0].text==0xFFAA00&&styled[0].border==0x00FF00&&styled[1].style==0);
    assert(!deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Bad","bg":"red"}]})",styled,2,&styled_count));
}
static lv_obj_t* tile_of(const char* text){auto* found=find(lv_screen_active(),text);assert(found);return lv_obj_get_parent(found);}
static void test_tap_after_layout_swap(){
    /* A tap on the old grid after a new page arrived, before the grid is rebuilt, is not sent as the new page's key. */
    deck_button_t saved[18]{};int saved_count=0;saved_buttons(saved,&saved_count);
    deck_button_t page[1]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Mute","icon":"lc:e13d"}]})",page,1,&n)&&deck_model_replace_buttons(page,n));
    keep_host(1000);auto* mute=tile_of("Mute");const int before=deck_model_last_event_id();
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Garage door","icon":"lc:e0f5"}]})",page,1,&n)&&deck_model_replace_buttons(page,n));
    lv_obj_send_event(mute,LV_EVENT_CLICKED,nullptr);assert(deck_model_last_event_id()==before);
    updates();tap(key_x(1),key_y(1));deck_event_t event{};
    assert(deck_model_events_since(before,&event,1)==1&&event.button_id==1&&!strcmp(event.label,"Garage door"));
    deck_model_request_feedback(1,DECK_FEEDBACK_OK);deck_model_replace_buttons(saved,saved_count);keep_host(1000);
}
static bool has_image(lv_obj_t* tile){for(uint32_t i=0;i<lv_obj_get_child_count(tile);++i)if(lv_obj_check_type(lv_obj_get_child(tile,i),&lv_image_class))return true;return false;}
static void test_image_fills_its_key(){
    /* An image that arrives for a key on show goes into that key alone, also while a finger holds another key: the
     * grid is not rebuilt, so the confirm ring keeps filling and the press is sent. */
    deck_button_t saved[18]{};int saved_count=0;saved_buttons(saved,&saved_count);
    std::string layout=R"({"buttons":[{"id":1,"label":"Shut down","cf":1},{"id":2,"label":"Photo","icon":"im:0000000003e7"}]})";
    deck_button_t keys[2]{};int n=0;assert(!deck_image_get("im:0000000003e7"));
    assert(deck_model_buttons_from_json(layout.c_str(),keys,2,&n)&&deck_model_replace_buttons(keys,n));keep_host(1000);while(!taken().empty()){}
    auto* tile=tile_of("Shut down");auto* photo=tile_of("Photo");assert(!has_image(photo));const int before=deck_model_last_event_id();
    touch_at={key_x(1),key_y(1)};touching=true;for(int i=0;i<5;++i)step();assert(arcs_in(tile)==1);
    assert(upload_image(999,1,112)=="AD_IMG_END OK im:0000000003e7");
    auto photo_data=deck_image_get("im:0000000003e7");
    const auto& pixels=photo_data->frames[0];
    assert(pixels.size()==112*112*3&&pixels[0]==(999&255)/8&&pixels[1]==0&&pixels[112*112*2]==255);
    for(int i=0;i<2;++i)step();
    assert(tile_of("Photo")==photo&&has_image(photo)&&tile_of("Shut down")==tile&&arcs_in(tile)==1);
    for(int i=0;i<13;++i)step();
    deck_event_t event{};assert(deck_model_events_since(before,&event,1)==1&&event.button_id==1);
    touching=false;updates();assert(has_image(tile_of("Photo")));
    deck_model_request_feedback(1,DECK_FEEDBACK_OK);while(!taken().empty()){}
    deck_model_replace_buttons(saved,saved_count);keep_host(1000);
}
static void test_ambient_clock(){
    /* Ambient clock: shown on request, rendered, and a touch returns to the deck and tells the host once. */
    deck_model_set_ambient("12 C, clear sky - Oslo");deck_model_request_screen(DECK_SCREEN_AMBIENT);updates();
    assert(deck_model_screen()==DECK_SCREEN_AMBIENT);capture("ambient.ppm");
    assert(ui_debug_visible_text(status,sizeof(status))==0&&strstr(status,"\"screen\":\"ambient\"")&&strstr(status,"\"weather\":\"lc:e178\""));
    /* Precipitation wins over cloud, and the place after " - " never picks the icon. */
    const char *const lines[][2]={{"3 C, Snow showers - Oslo","lc:e090"},{"8 C, Rain showers - Oslo","lc:e08e"},{"1 C, Freezing rain - Oslo","lc:e08e"},
        {"9 C, Light drizzle - Oslo","lc:e08a"},{"20 C, Thunderstorm with hail - Oslo","lc:e08c"},{"5 C, Rime fog - Oslo","lc:e214"},
        {"7 C, Partly cloudy - Oslo","lc:e216"},{"2 C, Clear night - Oslo","lc:e11e"},{"2 C, Partly cloudy night - Oslo","lc:e215"},{"7 C, Overcast - Snowflake","lc:e088"},{"7 C - Rainham","",}};
    for(const auto& line:lines){
        char want[40];snprintf(want,sizeof(want),"\"weather\":\"%s\"",line[1]);
        deck_model_set_ambient(line[0]);updates();
        assert(ui_debug_visible_text(status,sizeof(status))==0&&strstr(status,want));
    }
    deck_model_set_ambient("12 C, clear sky - Oslo");updates();
    /* 12-hour clocks with PM beside them, centred on the lit tiles: a leading "1" has empty outer columns. */
    const char *const twelve[][2]={{"2:32","ambient-12h.ppm"},{"10:49","ambient-12h-10.ppm"},{"12:59","ambient-12h-12.ppm"}};
    for(const auto& item:twelve){clock_text=item[0];clock_meridiem="PM";updates();capture(item[1]);}
    clock_text="14:32";clock_meridiem="";updates();
    tap(width/2,height/2);assert(deck_model_screen()==DECK_SCREEN_DECK&&deck_model_take_touch_return()&&!deck_model_take_touch_return());
    assert(ui_debug_visible_text(status,sizeof(status))==0&&strstr(status,"\"screen\":\"deck\""));
}
static void test_icon_pack(){
    char glyph[5];unsigned resolved=0;
    for(uint32_t code=DECK_LUCIDE_FIRST;code<=DECK_LUCIDE_LAST;++code){char name[16];snprintf(name,sizeof(name),"lc:%04x",code);if(deck_lucide_glyph(name,glyph))++resolved;}
    assert(resolved==DECK_LUCIDE_COUNT&&deck_lucide_glyph("lc:e10b",glyph));  /* the lock badge's glyph */
}

static bool boot_deleted=false;
static void test_boot_screen(){
    /* The boot screen covers the deck while the logo builds, then the keys replace it and it is deleted. */
    ui_boot_start();lv_obj_add_event_cb(lv_screen_active(),[](lv_event_t*){boot_deleted=true;},LV_EVENT_DELETE,nullptr);
    step();lv_refr_now(nullptr);
    assert(visible("v9.8.7")&&!visible("14:32"));
    for(int t=40;t<1100;t+=40)step();save("boot.ppm");
    assert(visible("v9.8.7")&&!visible("14:32"));
    for(int t=0;t<1000;t+=40)step();
    assert(!visible("v9.8.7")&&visible("14:32")&&deck_model_screen()==DECK_SCREEN_DECK&&boot_deleted);
    /* A finger down since boot presses nothing when it lifts over a key: LVGL presses no widget it was dragged onto. */
    const int before=deck_model_last_event_id();
    ui_boot_start();touch_at={key_x(4),key_y(4)};touching=true;for(int t=0;t<1560;t+=40){deck_model_note_host();step();}
    assert(visible("14:32"));touching=false;updates();assert(deck_model_last_event_id()==before&&taken().empty());
    tap(key_x(4),key_y(4));assert(deck_model_last_event_id()==before+1);
    /* An ambient request meanwhile waits for the boot screen, then wins; a touch brings the deck back. */
    ui_boot_start();for(int t=0;t<500;t+=40)step();
    deck_model_request_screen(DECK_SCREEN_AMBIENT);for(int t=0;t<400;t+=40)step();
    assert(visible("v9.8.7")&&deck_model_screen()==DECK_SCREEN_AMBIENT);
    for(int t=0;t<1000;t+=40)step();
    assert(!visible("v9.8.7")&&visible("Tue 20 Oct 2026"));
    tap(width/2,height/2);assert(deck_model_screen()==DECK_SCREEN_DECK&&deck_model_take_touch_return()&&visible("14:32"));
}
/* The banner on the top layer whose label reads `text`, or nullptr. */
static lv_obj_t* banner_of(const char* text){auto* found=find(lv_layer_top(),text);return found?lv_obj_get_parent(found):nullptr;}
static int banners(){return static_cast<int>(lv_obj_get_child_count(lv_layer_top()));}
static void tap_center(lv_obj_t* object){lv_area_t area;lv_obj_get_coords(object,&area);tap((area.x1+area.x2)/2,(area.y1+area.y2)/2);}
static void test_notice_banner(){
    /* AD_NOTIFY <level> <seconds> <text>: anything else is refused and changes nothing. */
    for(const char* bad:{"loud 5 x","okay 5 x","o 5 x","ok 0 x","ok 31 x","ok 5","ok 5 ","ok +5 x","ok -5 x","ok 5x y","ok 99999999999 x"," ok 5 x",""})
        assert(!deck_model_notice_from_line(bad));
    assert(!deck_model_notice_from_line(nullptr));
    keep_host(1000);while(!taken().empty()){}updates();assert(!banners());
    /* A banner over the keys: the keys beside it still take taps, a tap on it closes it and presses nothing. */
    assert(deck_model_notice_from_line("ok 5 Build passed"));updates();
    auto* card=banner_of("Build passed");assert(card&&banners()==1);
    lv_area_t area;lv_obj_get_coords(card,&area);assert(area.x1>rail_w&&area.x2<width&&area.y1>0&&area.y2<top+head_h);  /* one line leaves the keys clear */
    capture("notice.ppm");
    const int before=deck_model_last_event_id();tap(key_x(1),key_y(1));assert(deck_model_last_event_id()==before+1&&banner_of("Build passed"));
    deck_model_request_feedback(1,DECK_FEEDBACK_OK);keep_host(1000);while(!taken().empty()){}
    tap_center(card);assert(!banners()&&deck_model_last_event_id()==before+1&&taken().empty());
    /* A long message wraps to two lines and ends in dots inside the banner; text from the host is never a format. */
    std::string longest="error 30 %s%n%d ";for(int i=0;i<30;++i)longest+="WWWW ";
    assert(deck_model_notice_from_line(longest.c_str()));updates();assert(banners()==1);
    card=lv_obj_get_child(lv_layer_top(),0);lv_obj_t* words=nullptr;
    for(uint32_t i=0;i<lv_obj_get_child_count(card);++i)if(lv_obj_check_type(lv_obj_get_child(card,i),&lv_label_class))words=lv_obj_get_child(card,i);
    assert(words&&!strncmp(lv_label_get_text(words),"%s%n%d WWWW",11)&&strstr(lv_label_get_text(words),"..."));
    const int line=lv_font_get_line_height(lv_obj_get_style_text_font(words,LV_PART_MAIN));
    lv_area_t text;lv_obj_get_coords(words,&text);lv_obj_get_coords(card,&area);
    assert(lv_area_get_height(&text)==2*line&&text.x1>area.x1&&text.x2<area.x2&&text.y1>area.y1&&text.y2<area.y2);
    capture("notice_long.ppm");
    /* The two-line banner reaches over key 1: a tap on its lower edge closes it and does not press the key. */
    {const int events=deck_model_last_event_id();tap(key_x(1),area.y2-2);assert(!banners()&&deck_model_last_event_id()==events&&taken().empty());}
    assert(deck_model_notice_from_line("warn 3 Disk almost full"));updates();
    /* A new message replaces the one on show, and each goes after its own seconds. */
    assert(deck_model_notice_from_line("warn 3 Disk almost full"));updates();assert(banner_of("Disk almost full")&&banners()==1);
    keep_host(2000);assert(banner_of("Disk almost full"));keep_host(2000);assert(!banners());
    /* Over the clock as well: a tap on the banner closes it and leaves the clock showing. */
    deck_model_request_screen(DECK_SCREEN_AMBIENT);updates();assert(deck_model_screen()==DECK_SCREEN_AMBIENT);
    assert(deck_model_notice_from_line("info 5 Meeting in 5 minutes"));updates();assert(banner_of("Meeting in 5 minutes"));
    capture("notice_ambient.ppm");
    tap_center(banner_of("Meeting in 5 minutes"));
    assert(!banners()&&deck_model_screen()==DECK_SCREEN_AMBIENT&&!deck_model_take_touch_return());
    tap(width/2,height/2);assert(deck_model_screen()==DECK_SCREEN_DECK&&deck_model_take_touch_return());
    /* During the boot screen a message waits, then shows over the keys, which still take taps. */
    ui_boot_start();step();assert(deck_model_notice_from_line("ok 5 Panel ready"));
    for(int t=0;t<800;t+=40)step();assert(!banners()&&visible("v9.8.7"));
    for(int t=0;t<1000;t+=40)step();assert(banner_of("Panel ready")&&visible("14:32"));
    deck_model_note_host();const int ready=deck_model_last_event_id();tap(key_x(1),key_y(1));assert(deck_model_last_event_id()==ready+1);
    deck_model_request_feedback(1,DECK_FEEDBACK_OK);keep_host(6000);assert(!banners());while(!taken().empty()){}
}
static void test_touch_across_screen_change(){
    /* A finger that is down when the screen or view changes is spent: it presses nothing on what shows next. */
    deck_button_t saved[18]{};int saved_count=0;saved_buttons(saved,&saved_count);
    deck_button_t keys[2]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Held","hold":true},{"id":2,"label":"Plain"}]})",keys,2,&n));
    assert(deck_model_replace_buttons(keys,n));keep_host(1000);
    const int before=deck_model_last_event_id();
    /* The touch that wakes the clock, kept on a key with a hold action. */
    deck_model_request_screen(DECK_SCREEN_AMBIENT);updates();assert(deck_model_screen()==DECK_SCREEN_AMBIENT);
    hold(key_x(1),key_y(1),900);assert(deck_model_screen()==DECK_SCREEN_DECK);assert(deck_model_last_event_id()==before);
    /* A key held while the host switches to the T3 view. */
    touch_at={key_x(2),key_y(2)};touching=true;for(int i=0;i<3;++i)step();
    deck_model_request_view(1);for(int i=0;i<3;++i)step();
    touching=false;updates();assert(deck_model_last_event_id()==before);
    ui_show_view(0);updates();
    /* A hold key held while the host shows the clock: neither its hold nor its click runs behind the clock. */
    touch_at={key_x(1),key_y(1)};touching=true;for(int i=0;i<3;++i)step();
    deck_model_request_screen(DECK_SCREEN_AMBIENT);for(int i=0;i<20;++i){deck_model_note_host();step();}
    touching=false;updates();assert(deck_model_screen()==DECK_SCREEN_AMBIENT&&deck_model_last_event_id()==before);
    tap(width/2,height/2);assert(deck_model_screen()==DECK_SCREEN_DECK&&deck_model_take_touch_return());
    /* A finger held on a hold key through the end of the boot screen: LVGL already waits for the release when it
     * deletes the boot screen the finger pressed. */
    ui_boot_start();touch_at={key_x(1),key_y(1)};touching=true;for(int t=0;t<2400;t+=40){deck_model_note_host();step();}
    touching=false;updates();assert(visible("Held")&&deck_model_last_event_id()==before);
    tap(key_x(2),key_y(2));assert(deck_model_last_event_id()==before+1);
    deck_model_request_feedback(2,DECK_FEEDBACK_OK);keep_host(1000);while(!taken().empty()){}
    deck_model_replace_buttons(saved,saved_count);updates();
}
/* ---- Key grids (docs/GRID.md) ---- */
static deck_grid_t grid_of(const cJSON* pair){return deck_grid_t{static_cast<uint8_t>(cJSON_GetArrayItem(pair,0)->valueint),static_cast<uint8_t>(cJSON_GetArrayItem(pair,1)->valueint)};}
static void test_grid_cases(){
    /* The worked examples the host and the editor are checked against: the panel rearranges its saved layout the same way. */
    std::ifstream file(GRID_CASES);assert(file);std::string text((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());
    cJSON* cases=cJSON_Parse(text.c_str());assert(cases);int checked=0;
    const cJSON* convert=cJSON_GetObjectItemCaseSensitive(cases,"convert");
    for(const cJSON* item=convert->child;item;item=item->next){
        const char* name=cJSON_GetObjectItemCaseSensitive(item,"name")->valuestring;
        deck_button_t keys[DECK_MAX_BUTTONS]{};int n=0;
        for(const cJSON* key=cJSON_GetObjectItemCaseSensitive(item,"page")->child;key;key=key->next,++n){
            keys[n].id=cJSON_GetObjectItemCaseSensitive(key,"id")->valueint;snprintf(keys[n].label,sizeof(keys[n].label),"K%d",keys[n].id);
            const cJSON* span=cJSON_GetObjectItemCaseSensitive(key,"span");keys[n].span=span?static_cast<uint8_t>(span->valueint):1;
            keys[n].live=cJSON_GetObjectItemCaseSensitive(key,"live")!=nullptr;}
        const int kept=deck_grid_convert(keys,n,grid_of(cJSON_GetObjectItemCaseSensitive(item,"from")),grid_of(cJSON_GetObjectItemCaseSensitive(item,"to")));
        const cJSON* shown=cJSON_GetObjectItemCaseSensitive(item,"shown");
        if(kept!=cJSON_GetArraySize(shown)){fprintf(stderr,"%s: %d keys, want %d\n",name,kept,cJSON_GetArraySize(shown));assert(false);}
        int i=0;for(const cJSON* want=shown->child;want;want=want->next,++i){
            const cJSON* span=cJSON_GetObjectItemCaseSensitive(want,"span");
            if(keys[i].id!=cJSON_GetObjectItemCaseSensitive(want,"id")->valueint||keys[i].span!=(span?span->valueint:1)){
                fprintf(stderr,"%s: key %d is %d wide %d\n",name,i,keys[i].id,keys[i].span);assert(false);}}
        ++checked;}
    assert(checked>=10);cJSON_Delete(cases);
}
static void test_layout_grid(){
    /* A layout names its grid; one without is 6 x 3. Ids count in that grid, and a layout for another grid is told apart. */
    deck_button_t keys[DECK_MAX_BUTTONS]{};int n=0;deck_grid_t grid{};const deck_grid_t six{6,3},seven{7,4};
    assert(deck_model_layout_from_json(R"({"buttons":[{"id":18,"label":"A"}]})",&six,keys,DECK_MAX_BUTTONS,&n,&grid)==DECK_LAYOUT_OK&&grid.cols==6&&grid.rows==3);
    assert(deck_model_layout_from_json(R"({"buttons":[{"id":19,"label":"A"}]})",&six,keys,DECK_MAX_BUTTONS,&n,nullptr)==DECK_LAYOUT_INVALID);
    assert(deck_model_layout_from_json(R"({"grid":[7,4],"buttons":[{"id":28,"label":"A","live":true,"span":1}]})",&seven,keys,DECK_MAX_BUTTONS,&n,&grid)==DECK_LAYOUT_OK&&n==1&&keys[0].live&&grid.cols==7);
    assert(deck_model_layout_from_json(R"({"grid":[7,4],"buttons":[{"id":29,"label":"A"}]})",&seven,keys,DECK_MAX_BUTTONS,&n,nullptr)==DECK_LAYOUT_INVALID);
    assert(deck_model_layout_from_json(R"({"grid":[7,4],"buttons":[{"id":1,"label":"A"}]})",&six,keys,DECK_MAX_BUTTONS,&n,&grid)==DECK_LAYOUT_OTHER_GRID&&grid.cols==7&&grid.rows==4);
    assert(deck_model_layout_from_json(R"({"buttons":[{"id":1,"label":"A"}]})",&seven,keys,DECK_MAX_BUTTONS,&n,nullptr)==DECK_LAYOUT_OTHER_GRID);
    assert(deck_model_layout_from_json(R"({"grid":[8,4],"buttons":[{"id":32,"label":"A"}]})",nullptr,keys,DECK_MAX_BUTTONS,&n,&grid)==DECK_LAYOUT_OK&&grid.cols==8);
    for(const char* bad:{R"({"grid":[9,4],"buttons":[]})",R"({"grid":[0,3],"buttons":[]})",R"({"grid":[7],"buttons":[]})",R"({"grid":[7,4,1],"buttons":[]})",
                         R"({"grid":"7x4","buttons":[]})",R"({"grid":[7.5,4],"buttons":[]})",R"({"grid":[8,5],"buttons":[]})"})
        assert(deck_model_layout_from_json(bad,nullptr,keys,DECK_MAX_BUTTONS,&n,nullptr)==DECK_LAYOUT_INVALID);
    /* The panel's own check: deck_model_buttons_from_json takes only its current grid, 6 x 3 here. */
    assert(!deck_model_buttons_from_json(R"({"grid":[7,4],"buttons":[{"id":1,"label":"A"}]})",keys,DECK_MAX_BUTTONS,&n));
    for(const char* text:{"6x3","7x4","8x4","1x1"})assert(deck_grid_parse(text,&grid));
    for(const char* text:{"","7","7x","x4","9x4","8x5","07x4","7x4 ","7X4"})assert(!deck_grid_parse(text,&grid));
}
static int grid_key_x(deck_grid_t grid,int id){const int w=(content_w-(grid.cols-1)*gap)/grid.cols;return rail_w+pad+((id-1)%grid.cols)*(w+gap)+w/2;}
static int grid_key_y(deck_grid_t grid,int id){const int h=(height-2*top-head_h-(grid.rows-1)*gap)/grid.rows;return top+head_h+((id-1)/grid.cols)*(h+gap)+h/2;}
static void test_grid_switch(){
    /* A board that offers 7 x 4 and 8 x 4: switching rearranges the keys on show, a tap lands on the key of its slot in the
     * new grid, and going back to 6 x 3 gives back the same keys. A grid the board does not offer is refused. */
    deck_button_t saved[DECK_MAX_BUTTONS]{};int saved_count=0;saved_buttons(saved,&saved_count);
    const deck_grid_t six{6,3},seven{7,4},eight{8,4},offered[]={six,seven,eight};
    assert(!deck_model_set_grid(seven));deck_model_offer_grids(offered,3);
    deck_grid_t listed[DECK_GRIDS_MAX]{};assert(deck_model_grids(listed,DECK_GRIDS_MAX)==3&&deck_grid_equal(listed[2],eight));
    deck_button_t keys[DECK_MAX_BUTTONS]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"One"},{"id":7,"label":"Seven"},{"id":13,"label":"Music","span":3,"live":true},
 {"id":18,"label":"Last"}]})",keys,DECK_MAX_BUTTONS,&n)&&deck_model_replace_buttons(keys,n));updates();
    const uint32_t version=deck_model_buttons_version();
    assert(deck_model_set_grid(seven)&&deck_grid_equal(deck_model_grid(),seven)&&deck_model_buttons_version()!=version);updates();
    deck_button_t now[DECK_MAX_BUTTONS]{};int now_count=0;saved_buttons(now,&now_count);
    assert(now_count==4&&now[0].id==1&&now[1].id==8&&now[2].id==15&&now[2].span==3&&now[3].id==20);  /* row and column kept */
    {   /* the same keys in one copy, with the versions they belong to; a short buffer takes the first ones */
        deck_button_t all[DECK_MAX_BUTTONS]{};uint32_t layout=0,live=0;
        assert(deck_model_buttons(all,DECK_MAX_BUTTONS,&layout,&live)==now_count&&!memcmp(all,now,sizeof(all[0])*now_count));
        assert(layout==deck_model_buttons_version()&&live==deck_model_live_version());
        assert(deck_model_buttons(all,2,nullptr,nullptr)==2&&deck_model_buttons(nullptr,2,nullptr,nullptr)==0);
        strcpy(now[0].sub,"live");assert(deck_model_replace_buttons(now,now_count));uint32_t layout2=0,live2=0;
        assert(deck_model_buttons(all,DECK_MAX_BUTTONS,&layout2,&live2)==now_count&&layout2==layout&&live2==live+1&&!strcmp(all[0].sub,"live"));
        now[0].sub[0]=0;assert(deck_model_replace_buttons(now,now_count));updates();}
    assert(visible("Seven")&&visible("Last"));capture("keys-7x4.ppm");
    int before=deck_model_last_event_id();deck_event_t event{};
    tap(grid_key_x(seven,8),grid_key_y(seven,8));assert(deck_model_events_since(before,&event,1)==1&&event.button_id==8&&!strcmp(event.label,"Seven"));
    deck_model_request_feedback(8,DECK_FEEDBACK_OK);keep_host(1000);while(!taken().empty()){}
    before=deck_model_last_event_id();tap(grid_key_x(seven,7),grid_key_y(seven,7));assert(deck_model_last_event_id()==before);  /* the new column is empty */
    /* A 7 x 4 layout on the 7 x 4 panel, then 8 x 4, and back. */
    assert(deck_model_buttons_from_json(R"({"grid":[7,4],"buttons":[{"id":7,"label":"Corner"},{"id":26,"label":"Timer","span":3,"live":true},{"id":22,"label":"Low"}]})",keys,DECK_MAX_BUTTONS,&n)
           &&deck_model_replace_buttons(keys,n));updates();assert(visible("Corner")&&visible("Low"));
    assert(deck_model_set_grid(eight));updates();saved_buttons(now,&now_count);
    assert(now_count==3&&now[0].id==7&&now[1].id==25&&now[2].id==29&&now[2].span==3);capture("keys-8x4.ppm");
    assert(deck_model_set_grid(six));updates();saved_buttons(now,&now_count);
    assert(now_count==0);  /* column 7 and row 4 have no place on 6 x 3: the panel waits for the host's 6 x 3 page */
    const deck_grid_t only_six[]={six};deck_model_offer_grids(only_six,1);assert(!deck_model_set_grid(seven));
    assert(deck_model_replace_buttons(saved,saved_count));updates();
}
static void test_screen_type(){
    /* The 10.1" 1280 x 800 screen: the cockpit a quarter larger with its type one size up; 7 x 4 keys there are about the
       size of 6 x 3 keys on 1024 x 600 (138 x 160) and are drawn like them, larger 6 x 3 keys get the larger type. */
    deck_button_t saved[DECK_MAX_BUTTONS]{};int saved_count=0;saved_buttons(saved,&saved_count);
    const deck_grid_t six{6,3},seven{7,4},offered[]={six,seven};deck_model_offer_grids(offered,2);
    ui_show_view(0);updates();
    auto font_of=[](const char* text){auto* found=find(lv_screen_active(),text);assert(found);return lv_obj_get_style_text_font(found,LV_PART_MAIN);};
    deck_button_t keys[DECK_MAX_BUTTONS]{};int n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Plain","icon":"lc:e038"},{"id":2,"label":"Wide","sub":"second line","span":2}]})",keys,DECK_MAX_BUTTONS,&n)&&deck_model_replace_buttons(keys,n));
    deck_model_set_context("main","type",false);updates();
    assert(font_of("Type")==&fq_font_dejavu_bold_34);  /* the page heading */
    assert(font_of("Plain")==&fq_font_dejavu_20);  /* 6 x 3: 172 x 217 keys on 1280 x 800 */
    assert(deck_model_set_grid(seven));updates();
    auto* tile=lv_obj_get_parent(find(lv_screen_active(),"Plain"));
    {
        assert(lv_obj_get_width(tile)>=140&&lv_obj_get_width(tile)<=150&&lv_obj_get_height(tile)>=155&&lv_obj_get_height(tile)<=165);
        /* The icon is drawn at the font's own size: a scaled glyph goes through a layer and doubled a page's draw time. */
        int icons=0;
        for(uint32_t i=0;i<lv_obj_get_child_count(tile);++i){auto* child=lv_obj_get_child(tile,i);
            if(lv_obj_check_type(child,&lv_label_class)&&lv_obj_get_style_text_font(child,LV_PART_MAIN)!=lv_obj_get_style_text_font(find(lv_screen_active(),"Plain"),LV_PART_MAIN)){
                ++icons;assert(lv_obj_get_style_transform_scale_x(child,LV_PART_MAIN)==LV_SCALE_NONE&&lv_obj_get_style_transform_scale_y(child,LV_PART_MAIN)==LV_SCALE_NONE);}}
        assert(icons==1);
        capture("keys-7x4-type.ppm");
    }
    assert(font_of("Plain")==&fq_font_dejavu_20&&font_of("Wide")==&fq_font_dejavu_bold_24);  /* 7 x 4 keys: the title one size up, read from arm's length */
    assert(deck_model_set_grid(six));const deck_grid_t only_six[]={six};deck_model_offer_grids(only_six,1);
    assert(deck_model_replace_buttons(saved,saved_count));updates();
}
static void test_todo(){
    /* To-do: the list comes from the PC in pieces, the panel sorts it, a tap ticks an item and tells the PC, and every
       tick waits on the panel (saved with the list) until a list from the PC says Google has it. */
    while(!taken().empty()){}
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"t3"},{"k":"status"},{"k":"todo"}]})"));updates();
    tap(rail_x(),rail_y(3));assert(view_is("todo")&&visible("No list yet"));
    assert(taken().empty());
    capture("todo-empty.ppm");
    assert(deck_model_todo_from_json(R"({"i":0,"n":2,"items":[{"id":"00000001","t":"Water the plants","d":20261020},
 {"id":"00000002","t":"Book the dentist","d":20261017},{"id":"00000003","t":"Read chapter 4"}]})"));
    updates();assert(!visible("Water the plants"));  /* the list waits for its last piece */
    assert(deck_model_todo_from_json(R"({"i":1,"n":2,"at":"14:32","items":[{"id":"00000004","t":"Pay the electricity bill","d":20261021,"s":1},
 {"id":"00000005","t":"Send the photos","x":1},{"id":"00000006","t":"Plan the weekend trip","d":20261024}]})"));updates();
    assert(visible("Water the plants")&&visible("Today")&&visible("Late · 17 Oct")&&visible("Tomorrow")&&visible("Sat"));
    assert(visible("5 left · 1 late")&&visible("Clear done"));
    /* Important first, then by day, the done one at the foot. */
    auto row_y=[](const char* text){lv_area_t area;lv_obj_get_coords(find(lv_screen_active(),text),&area);return area.y1;};
    assert(row_y("Pay the electricity bill")<row_y("Book the dentist")&&row_y("Book the dentist")<row_y("Water the plants")
           &&row_y("Water the plants")<row_y("Plan the weekend trip")&&row_y("Plan the weekend trip")<row_y("Read chapter 4")
           &&row_y("Read chapter 4")<row_y("Send the photos"));
    capture("todo.ppm");
    /* A tick crosses it out where it is, tells the PC, and settles at the foot. */
    const int before=row_y("Water the plants");
    press("Water the plants");assert(taken()==R"({"type":"todo","do":"done","id":"00000001","n":1})");
    assert(row_y("Water the plants")==before&&deck_model_todo_waiting()==1);
    assert(lv_obj_get_style_text_decor(find(lv_screen_active(),"Water the plants"),LV_PART_MAIN)==LV_TEXT_DECOR_STRIKETHROUGH);
    for(int i=0;i<40;++i)step();updates();
    assert(row_y("Water the plants")>row_y("Read chapter 4")&&visible("1 change saved until the PC is back"));  /* no PC here */
    deck_model_note_host();updates();assert(visible("4 left · 1 late"));  /* the PC back */
    capture("todo-ticked.ppm");
    /* A list that has not seen the tick keeps it and sends it again; one that has (ack) lets it go. */
    assert(deck_model_todo_from_json(R"({"i":0,"n":1,"ack":0,"items":[{"id":"00000001","t":"Water the plants","d":20261020}]})"));
    assert(taken()==R"({"type":"todo","do":"done","id":"00000001","n":1})"&&taken().empty());
    deck_todo_t list[DECK_TODO_MAX];assert(deck_model_todo(list,DECK_TODO_MAX)==1&&list[0].done&&list[0].waiting);
    /* Saved and restored, ticks and all (the panel restarting with the PC away). */
    uint32_t version=0;char* saved=deck_model_todo_save_json(&version);assert(saved&&version==deck_model_todo_version());
    assert(deck_model_todo_from_json(R"({"i":0,"n":1,"ack":1,"items":[{"id":"00000001","t":"Water the plants","x":1}]})"));
    assert(deck_model_todo_waiting()==0);
    assert(deck_model_todo_restore(saved));free(saved);
    assert(deck_model_todo_waiting()==1&&deck_model_todo(list,DECK_TODO_MAX)==1&&list[0].done);
    assert(taken()==R"({"type":"todo","do":"done","id":"00000001","n":1})");
    assert(!deck_model_todo_restore(R"({"items":[{"id":"x"}],"ops":[],"seq":0})"));
    /* Unticking goes back as undo; the op for the same item is replaced, not added. */
    updates();press("Water the plants");assert(taken()==R"({"type":"todo","do":"undo","id":"00000001","n":2})");
    assert(deck_model_todo_waiting()==1);
    /* Clear done hides the done ones at once and tells the PC. */
    assert(deck_model_todo_from_json(R"({"i":0,"n":1,"ack":2,"items":[{"id":"00000001","t":"Water the plants"},{"id":"00000005","t":"Send the photos","x":1}]})"));
    updates();assert(visible("Send the photos")&&visible("Clear done"));
    press("Clear done");assert(taken()==R"({"type":"todo","do":"clear","n":3})");updates();
    assert(!visible("Send the photos")&&!visible("Clear done"));
    assert(deck_model_todo_from_json(R"({"i":0,"n":1,"ack":3,"items":[{"id":"00000001","t":"Water the plants"}]})"));
    /* More than a page: arrows and a swipe up turn it. */
    std::string many=R"({"i":0,"n":1,"ack":3,"items":[)";
    for(int i=1;i<=12;++i){char item[96];snprintf(item,sizeof(item),R"(%s{"id":"%08x","t":"Item %d"})",i>1?",":"",i,i);many+=item;}
    many+="]}";assert(deck_model_todo_from_json(many.c_str()));updates();
    assert(visible("1 / 2")&&visible("Item 8")&&!visible("Item 9"));
    drag(700,600,700,250);assert(visible("2 / 2")&&visible("Item 9")&&!visible("Item 1")&&taken().empty());
    capture("todo-page2.ppm");
    drag(700,250,700,600);assert(visible("1 / 2"));
    /* Bad pieces are refused: an id that could break the JSON, a piece out of order. */
    assert(!deck_model_todo_from_json(R"({"i":0,"n":1,"items":[{"id":"a\"b","t":"x"}]})"));
    assert(!deck_model_todo_from_json(R"({"i":1,"n":2,"items":[]})"));
    /* Signed out: the empty list says where to sign in. */
    assert(deck_model_todo_from_json(R"({"i":0,"n":1,"auth":1,"e":"Not signed in","items":[]})"));updates();
    assert(visible("Sign in to Google Tasks")&&visible("Sign-in needed on the PC"));
    capture("todo-signin.ppm");
    assert(deck_model_rail_from_json(R"({"rail":[{"k":"keys"},{"k":"t3"},{"k":"mixer"},{"k":"status"}]})"));ui_show_view(0);updates();
}
static void test_brightness_curve(){
    /* Gamma 2.2 curve: 0 -> 0, 1 -> dimmest visible (>= 1), 100 -> 255, monotonic, clamps out-of-range inputs. */
    assert(bsp_brightness_gamma(-10)==0&&bsp_brightness_gamma(0)==0);
    assert(bsp_brightness_gamma(1)==1);
    assert(bsp_brightness_gamma(15)==4&&bsp_brightness_gamma(50)==55&&bsp_brightness_gamma(100)==255);
    assert(bsp_brightness_gamma(150)==255);
    for(int p=1;p<=100;++p)assert(bsp_brightness_gamma(p)>=bsp_brightness_gamma(p-1));
    /* Fade math: linear endpoints, midpoint, upward and downward ramps, zero duration immediate. */
    assert(bsp_brightness_fade_step(0,255,0,300)==0);
    assert(bsp_brightness_fade_step(0,255,150,300)==128);
    assert(bsp_brightness_fade_step(0,255,300,300)==255);
    assert(bsp_brightness_fade_step(0,255,500,300)==255);
    assert(bsp_brightness_fade_step(200,0,300,600)==100);
    assert(bsp_brightness_fade_step(200,0,600,600)==0);
    assert(bsp_brightness_fade_step(10,200,0,0)==200);
}
static void test_subscreen_back_swipe_and_polish(){
    /* Status: swipe right returns to Keys. */
    ui_show_view(3);updates();assert(visible("This PC"));
    drag(300,400,700,400);updates();assert(!visible("This PC"));
    /* T3 list: swipe right returns to Keys. */
    assert(deck_model_t3_from_json(T3Lanes));
    ui_show_view(1);updates();assert(visible("T3 Code"));
    drag(300,400,700,400);updates();assert(!visible("T3 Code"));
    /* Mixer: long channel name preserved (not cut at 15 chars) and truncated with "..." by LV_LABEL_LONG_DOT;
     * drag on a fader column MUST NOT trigger back-swipe, while swipe right in the margin outside faders returns to Keys. */
    assert(deck_model_faders_from_json(R"({"faders":[{"id":"speaker","name":"Speaker","level":50,"color":"#58E09B"},
        {"id":"discord","name":"Discord with a long name","level":40,"color":"#7C8CF8"}]})"));
    ui_show_view(2);updates();
    auto* spk_label=find(lv_screen_active(),"Speaker");assert(spk_label&&shown(spk_label));
    /* Walk mixer_area children to verify the second fader's name label was ellipsized with "...". */
    auto* mixer_parent=lv_obj_get_parent(lv_obj_get_parent(spk_label));
    bool found_ellipsis=false;
    for(uint32_t c=0;c<lv_obj_get_child_count(mixer_parent);++c){
        auto* card=lv_obj_get_child(mixer_parent,c);
        for(uint32_t j=0;j<lv_obj_get_child_count(card);++j){
            auto* ch=lv_obj_get_child(card,j);
            if(lv_obj_check_type(ch,&lv_label_class)){
                const char* t=lv_label_get_text(ch);
                if(t&&!strncmp(t,"Discord",7)&&strstr(t,"..."))found_ellipsis=true;
            }
        }
    }
    assert(found_ellipsis);
    lv_area_t card_box;lv_obj_get_coords(lv_obj_get_parent(spk_label),&card_box);
    const int fx=(card_box.x1+card_box.x2)/2,fy=(card_box.y1+card_box.y2)/2;
    drag(fx,fy,fx+260,fy);updates();
    assert(view_is("mixer")&&visible("Speaker"));  /* still on Mixer! */
    /* Swipe right starting in the left margin outside the fader columns returns to Keys. */
    drag(130,400,480,400);updates();
    assert(view_is("keys"));
    /* U+2713 checkmark in a key label maps to U+F00C (LV_SYMBOL_OK), which exists in every fq_dejavu text font. */
    deck_button_t check_btn[1]{};int check_n=0;
    assert(deck_model_buttons_from_json(R"({"buttons":[{"id":1,"label":"Done \u2713","icon":"ok","color":"#35D07F"}]})",check_btn,1,&check_n)&&check_n==1);
    assert(deck_model_replace_buttons(check_btn,check_n));updates();
    assert(find(lv_screen_active(),"Done \xEF\x80\x8C")!=nullptr);
}
int main(int argc,char** argv){
    output=argc>1?argv[1]:".";std::filesystem::create_directories(output);
    alignas(64)static uint32_t buffer[1280*800];
    if(const char* turn=getenv("TESSERA_ROTATION")){rotation=atoi(turn);if(rotation!=0&&rotation!=90&&rotation!=270){fprintf(stderr,"TESSERA_ROTATION must be 0, 90 or 270\n");return 2;}}
    set_layout();
    lv_init();lv_tick_set_cb(millis);pixels.resize(static_cast<size_t>(width)*height*3);
    /* A rotated screen is created as the portrait panel and turned, as main.cpp does on tessera-p4-ws10. */
    auto* display=rotation?lv_display_create(height,width):lv_display_create(width,height);
    if(rotation){lv_display_set_rotation(display,rotation==90?LV_DISPLAY_ROTATION_90:LV_DISPLAY_ROTATION_270);
        assert(lv_display_get_horizontal_resolution(display)==width&&lv_display_get_vertical_resolution(display)==height);}
    lv_display_set_color_format(display,LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display,buffer,nullptr,static_cast<uint32_t>(width*height*4),LV_DISPLAY_RENDER_MODE_FULL);lv_display_set_flush_cb(display,flush);lv_tick_inc(tick);deck_model_init();
    auto* touch=lv_indev_create();lv_indev_set_type(touch,LV_INDEV_TYPE_POINTER);lv_indev_set_read_cb(touch,touch_read);deck_model_note_host();
    struct Test{const char* name;void(*run)();};
    const Test tests[]={
     {"text contrast",test_text_contrast},{"keys layout",test_keys_layout},{"titles",test_titles},
     {"tap lands in its slot",test_tap_lands_in_slot},{"long press reports a hold",test_long_press_reports_hold},
     {"a dimmed touch only wakes",test_dimmed_touch_only_wakes},{"pending key times out",test_pending_key_times_out},
     {"live update in place",test_live_update_in_place},{"wide keys",test_wide_keys},{"deep nesting refused",test_deep_nesting_refused},{"long labels stay inside",test_long_labels_stay_inside},
     {"confirm key",test_confirm_key},{"swipe goes back",test_swipe_goes_back},{"feedback queue",test_feedback_queue},
     {"feedback after a page change",test_feedback_after_page_change},
     {"host disconnect and reconnect",test_host_disconnect_reconnect},{"T3 lanes",test_t3_lanes},{"T3 words change in place",test_t3_words_change_in_place},{"T3 settle and snooze",test_t3_settle_and_snooze},
     {"T3 open, answer and close",test_t3_open_answer_close},{"T3 history and tiles",test_t3_history_and_tiles},{"discord",test_discord},{"mixer",test_mixer},{"rail shortcuts",test_rail_shortcuts},
     {"rail back after a shortcut",test_rail_back_after_shortcut},{"panel lock",test_panel_lock},{"lock covers T3 and mixer",test_lock_covers_t3_and_mixer},{"about sheet",test_about_sheet},
     {"status screen",test_status_screen},{"image cache",test_image_cache},{"image upload with acknowledgements",test_image_upload_ack},{"key styling",test_key_styling},
     {"tap after a layout swap",test_tap_after_layout_swap},{"image fills its key",test_image_fills_its_key},
     {"ambient clock",test_ambient_clock},{"icon pack",test_icon_pack},{"boot screen",test_boot_screen},{"notice banner",test_notice_banner},
     {"touch across a screen change",test_touch_across_screen_change},
     {"grid cases",test_grid_cases},{"layout grid",test_layout_grid},{"grid switch",test_grid_switch},{"screen type",test_screen_type},{"to-do",test_todo},
     {"brightness curve and fade",test_brightness_curve},{"sub-screen back-swipe and polish",test_subscreen_back_swipe_and_polish}};
    for(const auto& test:tests){printf("- %s\n",test.name);fflush(stdout);test.run();}
    capture("deck.ppm");puts("Standalone Deck model, context and render checks passed.");
}
