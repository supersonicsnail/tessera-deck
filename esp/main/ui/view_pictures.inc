/* Included inside ui.cpp's private namespace, after the screens. Opening a screen draws all of it at once, which on a
 * full one takes longer than a scan of the panel. So each screen is drawn ahead into a picture, a band at a time in
 * scans with nothing else to draw, and opening it copies that picture onto the glass (bsp_display_show_picture, as the
 * keys do). The widgets are then drawn over it, a strip a scan: a picture that missed a change is right again within a
 * few frames. Without a fresh picture the screen is drawn as usual. */
constexpr int DrawerPicture=ViewCount,PictureCount=ViewCount+1,PictureBand=40,HealStrips=8;
constexpr uint32_t PictureQuietMs=300;
constexpr size_t PictureSpare=6u*1024*1024;  /* PSRAM left for key images and long messages */
struct ViewPicture {lv_draw_buf_t *picture=nullptr;uint32_t sig=0,changed=0;bool stale=true;};
ViewPicture view_pictures[PictureCount];
struct {int target=-1,y=0;uint32_t changed=0;lv_draw_buf_t *band=nullptr;} picture_job;
struct {int target=-1,strip=0,wait=0;bool drawing=false;} heal;
bool pictures_unsupported=false,picture_no_room=false;
uint32_t idle_at=0;bool idle_seen=false;
int picture_rotation=-1;

bool idle_running() {return idle_seen&&millis()-idle_at<250;}
/* The PC screen draws in time as it is, and its numbers change every second. */
lv_obj_t *pictured(int i) {return i==DrawerPicture?drawer:i==ViewT3||i==ViewMixer||i==ViewTodo||i==ViewDiscord?views[i]:nullptr;}
int picture_shown() {return drawer_open()?DrawerPicture:view;}  /* the one on the glass, or behind the clock */
void picture_job_end() {
    if(picture_job.band)lv_draw_buf_destroy(picture_job.band);
    picture_job.band=nullptr;picture_job.target=-1;
}
void drop_view_pictures() {
    picture_job_end();
    for(auto &kept:view_pictures){drop_picture(kept.picture);kept.stale=true;kept.changed=millis();}
}
void fill_drawer();
/* What a screen shows, as versions: another value means the picture is old. Changes on the glass mark it themselves. */
uint32_t picture_sig(int i) {
    uint32_t hash=2166136261u;
    auto add=[&](uint32_t v){hash=(hash^v)*16777619u;};
    auto words=[&](const char *c){for(;*c;++c)add(static_cast<uint8_t>(*c));};
    add(link_subject?lv_subject_get_int(link_subject):0);
    switch(i){
    case ViewT3:
        add(deck_model_t3_version());add(deck_model_t3_detail_version());add(t3_history);add(t3_dirty);words(t3_open_id);
        add(t3_text_hash);add(t3_job.on);add(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(t3_picture)));
        if(t3_open_id[0]){uint32_t text=0;deck_model_t3_text(nullptr,nullptr,0,&text);add(text);add(lv_obj_get_scroll_y(t3_scroll));}
        break;
    case ViewMixer:add(deck_model_faders_version());break;
    case ViewTodo:add(deck_model_todo_version());add(todo_page);add(time_service_today());add(todo_settling);break;
    case ViewDiscord:add(deck_model_discord_version());break;
    case DrawerPicture: {
        char name[140];
        add(deck_model_brightness());add(quiet);add(event_count);
        if(event_count){words(events[0].text);words(events[0].at);}
        for(bool mic:{false,true}){deck_model_endpoint(mic,name,sizeof(name));words(name);}
        break;
    }
    }
    return hash;
}
/* The widgets of a screen that is not showing, brought up to date as opening it would. */
void sync_hidden(int i) {
    switch(i){
    case ViewT3:
        if(t3_open_id[0]){sync_t3_open();t3_receive_picture();}
        else if(t3_dirty||t3_version!=deck_model_t3_version())build_t3();
        break;
    case ViewMixer:if(faders_version!=deck_model_faders_version())sync_faders();break;
    case ViewTodo:todo_settling=false;sync_todo();break;
    case ViewDiscord:if(!voice_synced||discord_version!=deck_model_discord_version())sync_discord();break;
    case DrawerPicture:history_page=0;history();fill_drawer();break;
    }
    lv_obj_update_layout(pictured(i));
}
/* `area` of `obj` (which may be hidden) into `band`, on the deck's background: what lv_snapshot does, for a part. */
void draw_band(lv_obj_t *obj,lv_draw_buf_t *band,const lv_area_t &area) {
    lv_display_t *display=lv_obj_get_display(obj);
    lv_layer_t layer;lv_layer_init(&layer);
    layer.draw_buf=band;layer.display=display;layer.color_format=LV_COLOR_FORMAT_RGB565;
    layer.buf_area=layer._clip_area=layer.phy_clip_area=area;
    lv_draw_unit_send_event(nullptr,LV_EVENT_CHILD_CREATED,&layer);
    lv_display_t *before=lv_refr_get_disp_refreshing();
    lv_layer_t *head=display->layer_head;
    display->layer_head=&layer;lv_refr_set_disp_refreshing(display);
    lv_draw_fill_dsc_t fill;lv_draw_fill_dsc_init(&fill);fill.color=lv_color_hex(Bg);lv_draw_fill(&layer,&fill,&area);
    lv_obj_redraw(&layer,obj);
    layer.all_tasks_added=true;
    while(layer.draw_task_head){
#if LV_USE_OS
        lv_draw_dispatch_wait_for_request();
#endif
        lv_draw_dispatch();
    }
    display->layer_head=head;lv_refr_set_disp_refreshing(before);
    lv_draw_unit_send_event(nullptr,LV_EVENT_SCREEN_LOAD_START,&layer);
    lv_draw_unit_send_event(nullptr,LV_EVENT_CHILD_DELETED,&layer);
}
/* One band of the picture being made, or the start of the next one that is due. */
void picture_step() {
    const uint32_t now=millis();
    if(picture_job.target<0){
        if(pictures_unsupported)return;
        for(int i=0;i<PictureCount;++i){
            auto &kept=view_pictures[i];lv_obj_t *obj=pictured(i);
            if(!obj)continue;
            const uint32_t sig=picture_sig(i);
            if(sig!=kept.sig){kept.sig=sig;kept.stale=true;kept.changed=now;}
            if(!kept.stale||now-kept.changed<PictureQuietMs||(i==ViewT3&&t3_job.on))continue;
            const int32_t w=lv_obj_get_width(obj),h=lv_obj_get_height(obj);
            if(!kept.picture){
                if(picture_no_room&&now%5000>20)continue;
                picture_no_room=heap_caps_get_free_size(MALLOC_CAP_SPIRAM)<static_cast<size_t>(w)*h*2+PictureSpare;
                if(picture_no_room)continue;
                kept.picture=lv_draw_buf_create(w,h,LV_COLOR_FORMAT_RGB565,LV_STRIDE_AUTO);
                if(!kept.picture)continue;
                if(!bsp_display_picture_begin(kept.picture)){drop_picture(kept.picture);pictures_unsupported=true;return;}
            }
            picture_job.band=lv_draw_buf_create(w,PictureBand,LV_COLOR_FORMAT_RGB565,LV_STRIDE_AUTO);
            if(!picture_job.band)return;
            picture_job.target=i;picture_job.y=0;
            if(picture_shown()!=i)sync_hidden(i);
            kept.sig=picture_sig(i);picture_job.changed=kept.changed;
            return;
        }
        return;
    }
    const int i=picture_job.target;auto &kept=view_pictures[i];lv_obj_t *obj=pictured(i);
    if(kept.changed!=picture_job.changed||kept.sig!=picture_sig(i)){picture_job_end();return;}  /* it changed: again, later */
    const int32_t h=lv_obj_get_height(obj),rows=LV_MIN(PictureBand,h-picture_job.y);
    lv_area_t area;lv_obj_get_coords(obj,&area);area.y1+=picture_job.y;area.y2=area.y1+rows-1;
    picture_job.band->header.h=rows;
    draw_band(obj,picture_job.band,area);
    bsp_display_picture_put(kept.picture,picture_job.band,picture_job.y);
    picture_job.y+=rows;
    if(picture_job.y>=h){kept.stale=false;picture_job_end();}
}
/* Something drawn on the screen that shows: its picture is old. */
void picture_invalidated(lv_event_t *event) {
    const auto *area=static_cast<const lv_area_t*>(lv_event_get_param(event));
    const int i=picture_shown();
    if(heal.drawing||!area||lv_screen_active()!=screen||(i!=DrawerPicture&&area->x2<Rail))return;
    view_pictures[i].stale=true;view_pictures[i].changed=millis();
}
/* Around hiding one screen and showing another: that marks areas for redraw, which is no change to either. */
struct {bool stale;uint32_t changed;} held[PictureCount];
void pictures_hold() {for(int i=0;i<PictureCount;++i)held[i]={view_pictures[i].stale,view_pictures[i].changed};}
void pictures_open() {
    for(int i=0;i<PictureCount;++i){view_pictures[i].stale=held[i].stale;view_pictures[i].changed=held[i].changed;}
    heal.target=-1;
    const int i=picture_shown();auto &kept=view_pictures[i];lv_obj_t *obj=pictured(i);
    if(!obj||!kept.picture||kept.stale||kept.sig!=picture_sig(i))return;
    lv_area_t area;lv_obj_get_coords(obj,&area);
    if(bsp_display_show_picture(obj,&area,lv_color_hex(Bg),kept.picture,area.x1)){heal.target=i;heal.strip=0;heal.wait=4;}
}
/* Each end of scan, after the touch is read and before the frame is drawn. With nothing to draw the scan is free. */
void idle_work(lv_event_t *) {
    const uint32_t start=millis();
    idle_at=start;idle_seen=true;
    lv_display_t *display=lv_obj_get_display(screen);
    if(const int rotation=lv_display_get_rotation(display);rotation!=picture_rotation){
        /* Pictures are kept in the panel's own order: turned the other way they are all made again. */
        if(picture_rotation>=0){
            drop_view_pictures();
            for(auto &side:ahead){drop_picture(side.picture);side.version=UINT32_MAX;}
            shown_changed_now();
            if(t3_open_id[0]){t3_drop_picture();t3_text_seen=0;}
        }
        picture_rotation=rotation;
    }
    if(todo_changed&&!todo_filled_now)todo_draw_changed(TodoRows/2);
    todo_filled_now=false;
    /* An animation has not moved yet for this scan: it is about to mark what it draws. */
    if(display->inv_p||drag.on||lv_anim_count_running())return;
    if(heal.target>=0){
        if(heal.target!=picture_shown()||lv_screen_active()!=screen){heal.target=-1;return;}
        if(heal.wait-->0)return;  /* the glass's other buffer takes the picture first (frame_pipe's sync_ahead) */
        lv_area_t area;lv_obj_get_coords(pictured(heal.target),&area);
        const int32_t top=area.y1,h=lv_area_get_height(&area);
        area.y1=top+h*heal.strip/HealStrips;area.y2=top+h*(heal.strip+1)/HealStrips-1;
        heal.drawing=true;lv_obj_invalidate_area(pictured(heal.target),&area);heal.drawing=false;
        if(++heal.strip==HealStrips)heal.target=-1;
        return;
    }
    todo_measure_ahead();
    /* Steps until about half the scan is gone. */
    do{if(t3_job.on)t3_job_step();else picture_step();}
    while(!display->inv_p&&!t3_job.ready&&(t3_job.on||picture_job.target>=0)&&millis()-start<6);
}
