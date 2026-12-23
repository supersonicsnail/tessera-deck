/* Included inside ui.cpp's private namespace. Build the drawer before boot finishes.
 * Keep a bounded, volatile history. Only navigation and the quiet switch survive power loss. */
constexpr int HistorySize=DECK_NOTICE_HISTORY,VisibleEvents=5;
struct DeckEvent {char text[DECK_NOTICE_MAX+1],thread[9],at[12];};
EXT_RAM_BSS_ATTR DeckEvent events[HistorySize];
int event_count=0,unread=0,history_page=0;
bool quiet=false;
lv_obj_t *clock_badge=nullptr,*period=nullptr;
lv_obj_t *brightness_text=nullptr,*quiet_text=nullptr,*connection_text=nullptr,*endpoints[2]{};
lv_obj_t *history_rows[VisibleEvents]{},*history_pos=nullptr,*empty_history=nullptr;
uint32_t lanes_seen=0;
EXT_RAM_BSS_ATTR deck_t3_lane_t previous_lanes[DECK_T3_MAX];
int previous_count=0;

lv_obj_t *counter(lv_obj_t *parent,int x,int y) {
    auto *pill=box(parent,x,y,36,26,13,Red);
    auto *digits=label(pill,"",0,1,36,&fq_font_dejavu_bold_20,Bg);
    lv_obj_set_style_text_align(digits,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_set_hidden(pill,true);
    return pill;
}
void counts() {
    auto show=[](lv_obj_t *pill,int count){
        if(!pill)return;
        lv_obj_set_hidden(pill,!count);
        if(count){char s[12];snprintf(s,sizeof(s),"%d",count);set_text(lv_obj_get_child(pill,0),s);}
    };
    show(clock_badge,unread);show(t3_badge,unread_t3);
    if(rail_dot&&unread_t3)lv_obj_set_hidden(rail_dot,true);
}
void history() {
    const int pages=LV_MAX(1,(event_count+VisibleEvents-1)/VisibleEvents);
    history_page=LV_MIN(history_page,pages-1);
    char page[24];snprintf(page,sizeof(page),"%d / %d",history_page+1,pages);set_text(history_pos,page);
    lv_obj_set_hidden(empty_history,event_count!=0);
    for(int r=0;r<VisibleEvents;++r){
        const int index=history_page*VisibleEvents+r;
        auto *row=history_rows[r];lv_obj_set_hidden(row,index>=event_count);
        if(index>=event_count)continue;
        const auto &item=events[index];
        set_text(lv_obj_get_child(row,0),item.at);
        set_text(lv_obj_get_child(row,1),item.text);
        set_text(lv_obj_get_child(row,2),item.thread[0]?"T3  >":"");
        lv_obj_set_clickable(row,item.thread[0]);
    }
}
void record_event(const char *text,const char *thread="") {
    memmove(events+1,events,sizeof(events[0])*(HistorySize-1));
    auto &item=events[0];
    snprintf(item.text,sizeof(item.text),"%s",text);
    snprintf(item.thread,sizeof(item.thread),"%s",thread);
    snprintf(item.at,sizeof(item.at),"%s%s",time_service_time_text(),time_service_meridiem());
    event_count=LV_MIN(event_count+1,HistorySize);
    if(drawer_open()){history_page=0;history();return;}
    unread=LV_MIN(unread+1,HistorySize);
    const bool had_t3=unread_t3!=0;
    unread_t3=0;
    for(int i=0;i<unread;++i)if(events[i].thread[0])++unread_t3;
    counts();
    if(had_t3&&!unread_t3)update_rail_dot();
}
void track_threads() {
    if(lanes_seen==deck_model_t3_version())return;
    lanes_seen=deck_model_t3_version();
    EXT_RAM_BSS_ATTR static deck_t3_lane_t lanes[DECK_T3_MAX];
    const int count=deck_model_t3(lanes,DECK_T3_MAX);
    for(int i=0;i<count;++i){
        const auto &lane=lanes[i];
        if(resume.thread[0]&&!strcmp(resume.thread,lane.id)&&!t3_open_id[0]){
            open_t3(lane);
        }
        if(lane.state!=DECK_T3_DONE&&lane.state!=DECK_T3_FAILED)continue;
        for(int j=0;j<previous_count&&j<DECK_T3_MAX;++j){
            const auto &old=previous_lanes[j];
            if(strcmp(old.id,lane.id)||(old.state!=DECK_T3_WORKING&&old.state!=DECK_T3_WAITING))continue;
            char title[160];snprintf(title,sizeof(title),"%s   %s",lane.state==DECK_T3_DONE?"Completed":"Failed",lane.name);
            record_event(title,lane.id);break;
        }
    }
    if(count&&!t3_open_id[0])cancel_resume();
    memcpy(previous_lanes,lanes,sizeof(lanes[0])*count);previous_count=count;
    counts();
}
void close_drawer() {
    if(!drawer_open())return;
    /* As with set_view, revealing the keys invalidates their area without changing the keys. */
    const bool fresh=shown_picture&&!shown_stale;
    pictures_hold();
    lv_obj_set_hidden(drawer,true);lv_obj_set_hidden(views[view],false);
    shown_stale=!fresh;
    update_tile_cuts();
    pictures_open();
    if(view==ViewKeys&&shown_picture&&!shown_stale&&!drag.on){
        lv_area_t area;lv_obj_get_coords(keys_area,&area);
        bsp_display_show_picture(K->area,&area,lv_color_hex(Bg),shown_picture,area.x1);
    }
}
void drawer_action(lv_event_t *event) {
    if(deck_model_locked())return;
    int action=slot_of(event);
    if(action>=10){
        int i=history_page*VisibleEvents+action-10;
        if(i>=event_count||!events[i].thread[0])return;
        close_drawer();close_t3();set_view(ViewT3);
        for(int j=0;j<previous_count;++j)if(!strcmp(previous_lanes[j].id,events[i].thread)){open_t3(previous_lanes[j]);break;}
        return;
    }
    switch(action){
    case 0:close_drawer();break;
    case 1:case 2:deck_model_request_brightness(LV_CLAMP(1,deck_model_brightness()+(action==1?-10:10),100),true);break;
    case 3:quiet=!quiet;break;
    case 4:case 5:
        if(deck_model_host_linked(HostTimeoutMs))
            deck_model_queue_line(action==4?R"({"type":"quick","do":"output"})":R"({"type":"quick","do":"input"})");
        break;
    case 6:deck_model_queue_line(R"({"type":"quick","do":"reconnect"})");break;
    case 7:history_page=LV_MAX(0,history_page-1);history();break;
    case 8:++history_page;history();break;
    }
}
lv_obj_t *drawer_button(const char *name,int x,int y,int w,int h,int action) {
    auto *b=box(drawer,x,y,w,h,16,RailOn);lv_obj_set_clickable(b,true);
    lv_obj_set_style_bg_color(b,lv_color_hex(PressedBg),LV_STATE_PRESSED);
    lv_obj_add_event_cb(b,drawer_action,LV_EVENT_CLICKED,slot_data(action));
    if(!name)return b;
    auto *caption=label(b,name,12,(h-30)/2,w-24,&fq_font_dejavu_bold_24,Text);
    lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
    return caption;
}
void build_drawer() {
    drawer=box(screen,0,0,W,H,0,Bg);lv_obj_set_clickable(drawer,true);
    label(drawer,"Quick settings",36,29,420,&fq_font_dejavu_bold_40,Text);
    connection_text=label(drawer,"",604,42,250,&fq_font_dejavu_24,Accent);
    drawer_button("Reconnect",854,20,211,66,6);drawer_button("Close",1081,20,163,66,0);
    box(drawer,36,110,590,94,18,Card);
    brightness_text=label(drawer,"",60,140,348,&fq_font_dejavu_bold_24,Text);
    drawer_button("-",418,121,88,72,1);drawer_button("+",520,121,88,72,2);
    quiet_text=drawer_button("",644,110,600,94,3);
    for(int i=0;i<2;++i){
        auto *card=drawer_button(nullptr,i?644:36,220,i?600:590,112,4+i);
        label(card,i?"Microphone":"Audio output",22,14,400,&fq_font_dejavu_20,Muted);
        endpoints[i]=label(card,"",22,53,470,&fq_font_dejavu_bold_24,Text);
        label(card,"Next",500,53,84,&fq_font_dejavu_24,Accent);
    }
    label(drawer,"Notifications",36,372,560,&fq_font_dejavu_bold_28,Text);
    drawer_button("<",958,352,86,64,7);history_pos=label(drawer,"",1070,370,88,&fq_font_dejavu_24,Soft);
    drawer_button(">",1158,352,86,64,8);
    empty_history=label(drawer,"No notifications yet",36,458,900,&fq_font_dejavu_24,Muted);
    for(int i=0;i<VisibleEvents;++i){
        auto *row=history_rows[i]=drawer_button(nullptr,36,432+i*72,1208,64,10+i);
        label(row,"",18,19,113,&fq_font_dejavu_20,Muted);
        label(row,"",138,17,936,&fq_font_dejavu_24,Text);
        label(row,"",1100,17,96,&fq_font_dejavu_24,Accent);
    }
}
void refresh_drawer();
void fill_drawer();
void open_drawer() {
    if(deck_model_locked()||boot||about||drag.on||deck_model_dimmed()||lv_screen_active()!=screen)return;
    confirm_stop();wait_release_all();close_notice();
    pictures_hold();
    lv_obj_set_hidden(drawer,false);lv_obj_set_hidden(views[view],true);
    lv_obj_update_layout(drawer);update_tile_cuts();
    history_page=unread=unread_t3=0;history();counts();update_rail_dot();
    if(deck_model_host_linked(HostTimeoutMs))deck_model_queue_line(R"({"type":"quick","do":"read"})");
    refresh_drawer();
    pictures_open();
}
void drawer_gesture(lv_event_t *event) {
    auto *indev=static_cast<lv_indev_t*>(lv_event_get_target(event));
    if(touch_y<=HeadH&&lv_indev_get_gesture_dir(indev)==LV_DIR_BOTTOM&&(!drawer||lv_obj_is_hidden(drawer)))open_drawer();
}
void refresh_drawer() {
    if(!drawer_open())return;
    if(deck_model_locked()||deck_model_dimmed()||lv_screen_active()!=screen){close_drawer();return;}
    fill_drawer();
}
void fill_drawer() {
    char value[140];snprintf(value,sizeof(value),"Brightness    %d%%",deck_model_brightness());set_text(brightness_text,value);
    const bool linked=deck_model_host_linked(HostTimeoutMs);
    set_text(connection_text,linked?"PC connected":"PC offline");
    set_color(connection_text,LV_STYLE_TEXT_COLOR,linked?Accent:Amber);
    set_text(quiet_text,quiet?"Game mode   ·   Banners off":"Game mode   ·   Off");
    set_color(quiet_text,LV_STYLE_TEXT_COLOR,quiet?Accent:Text);
    for(int i=0;i<2;++i){
        deck_model_endpoint(i,value,sizeof(value));
        set_text(endpoints[i],!linked?"PC offline":value[0]?value:"Waiting for PC");
    }
}
void remember_view() {
    static uint32_t last=0;
    if(boot||drag.on||millis()-last<250)return;
    last=millis();
    deck_place_t place{};
    place.view=view;place.todo_page=todo_page;place.quiet=quiet;
    snprintf(place.thread,sizeof(place.thread),"%s",t3_open_id[0]?t3_open_id:resume.thread);
    if(t3_picture&&t3_open_id[0]){
        if(!strcmp(resume.thread,t3_open_id)){
            lv_obj_scroll_to_y(t3_scroll,resume.scroll,LV_ANIM_OFF);
            cancel_resume();
        }
        place.scroll=LV_CLAMP(0,lv_obj_get_scroll_y(t3_scroll),65535);
    } else if(place.thread[0])place.scroll=resume.scroll;
    deck_model_set_place(&place);
}
