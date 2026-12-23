/* Included inside ui.cpp's private namespace. The Spotify screen (host/spotify_service.py): tabs for playlists, albums,
 * liked songs, what played last, search and devices; six rows of the open list; and a bar with what plays. The PC reads
 * Spotify and sends the rows; the panel sends taps back, a row's with the number of the list it was on. */
constexpr int MusicRows=DECK_SPOTIFY_ROWS,MusicTabs=DECK_SPOTIFY_TABS,MusicSearch=4,MusicDevices=5;
const char *const MusicTabNames[MusicTabs]={"Playlists","Albums","Liked","Recent","Search","Devices"};
enum {MusicToggle=0,MusicPrevious,MusicNext,MusicShuffle,MusicLike,MusicBack,MusicAll,MusicUp,MusicDown};
const char *const MusicWords[]={"toggle","previous","next","shuffle","like","back","all"};
EXT_RAM_BSS_ATTR deck_spotify_list_t music_list{},music_list_next{};
EXT_RAM_BSS_ATTR deck_spotify_now_t music_now{};
uint32_t music_list_version=0,music_now_version=0,music_now_at=0,music_volume_hold=0,music_volume_sent=0,music_tap_at=0;
int music_tab=0,music_second=-1,music_volume=-1,music_row_width=0;
char music_query[DECK_SPOTIFY_QUERY]="";
int MusicBarY=686,MusicRowPitch=90,MusicRowH=82,MusicKeysW=430,MusicVolumeW=200;
lv_obj_t *music_all=nullptr,*music_area=nullptr,*music_keys=nullptr,*music_bar=nullptr,*music_tabs[MusicTabs]{},*music_heading=nullptr;
lv_obj_t *music_back=nullptr,*music_play_all=nullptr,*music_up=nullptr,*music_down=nullptr,*music_pages=nullptr,*music_note=nullptr;
lv_obj_t *music_row[MusicRows]{},*music_title[MusicRows]{},*music_sub[MusicRows]{},*music_right[MusicRows]{},*music_play[MusicRows]{};
lv_obj_t *music_song=nullptr,*music_artist=nullptr,*music_time=nullptr,*music_done=nullptr,*music_button[5]{},*music_icon[5]{};
lv_obj_t *music_level=nullptr,*music_level_fill=nullptr,*music_level_text=nullptr;
/* Rows are marked for drawing at the scans after they are filled, two a scan, as the to-do list's (todo_draw_changed). */
uint32_t music_changed=0,music_seen[MusicRows]{};bool music_filled_now=false;
constexpr int MusicPlayW=92;

void music_say(const char *what,const char *rest="") {
    char line[160];snprintf(line,sizeof(line),"{\"type\":\"spotify\",\"do\":\"%s\"%s}",what,rest);deck_model_queue_line(line);
}
bool music_ready() {return !deck_model_locked()&&deck_model_host_linked(HostTimeoutMs)&&music_now.ok;}

#if __has_include("bsp/label_run.h")
EXT_RAM_BSS_ATTR bsp_text_row_t music_layout[MusicRows];
bool music_fast[MusicRows]{},music_area_skipped=false;
lv_obj_t *music_label(int r,int j) {return j==0?music_title[r]:j==1?music_sub[r]:j==2?music_right[r]:music_play[r];}
void music_prepare_row(int r) {
    auto &row=music_layout[r];
    row.card={};row.card_color=lv_color_hex(Card);row.radius=sc(16);row.dot_radius=0;
    for(auto &run:row.labels)run.count=0;
    music_fast[r]=true;
    for(int j=0;j<4&&music_fast[r];++j)music_fast[r]=label_run(music_label(r,j),row.labels[j],j<2);
}
lv_obj_t *music_fast_row(int r) {
    if(!music_fast[r])return nullptr;
    auto &row=music_layout[r];
    if(!lv_area_is_equal(&row.card,&music_row[r]->coords)){
        row.card=music_row[r]->coords;
        for(int j=0;j<4;++j)if(row.labels[j].count)row.labels[j].box=music_label(r,j)->coords;
    }
    return music_row[r];
}
lv_obj_t *music_no_ring(int) {return nullptr;}
void music_draw_rows(lv_event_t *event) {
    if(fast_rows_skipped(event,music_area,music_area_skipped)||music_list.count<=0)return;
    draw_fast_rows(event,{music_area,music_list.count,MusicRowPitch,MusicBarY,music_layout,music_fast_row,music_no_ring},music_area_skipped);
}
#else
void music_prepare_row(int) {}
#endif
void music_draw_changed(int most=MusicRows) {
    for(int r=0;r<MusicRows&&most;++r)if(music_changed>>r&1){
        --most;music_changed&=~(1u<<r);
        lv_area_t area;lv_obj_get_coords(music_row[r],&area);lv_obj_invalidate_area(music_area,&area);
    }
}
/* The rows beside the search's letters are narrower. */
void music_set_width(int width) {
    if(width==music_row_width)return;
    music_row_width=width;
    lv_obj_set_x(music_area,ContentW-width);lv_obj_set_width(music_area,width);
    const int right=sc(120),left=sc(20);
    for(int r=0;r<MusicRows;++r){
        lv_obj_set_width(music_row[r],width);
        for(auto *shown:{music_title[r],music_sub[r]})lv_obj_set_width(shown,width-left-right-MusicPlayW-sc(12));
        lv_obj_set_x(music_right[r],width-MusicPlayW-right);
        lv_obj_set_x(music_play[r],width-MusicPlayW/2-lv_obj_get_style_width(music_play[r],LV_PART_MAIN)/2);
        music_seen[r]=0;
    }
    lv_obj_set_width(music_note,width);
}
void music_fill_rows() {
    uint32_t changed=0;
    marks_off(music_area);
    for(int r=0;r<MusicRows;++r){
        const bool shown=r<music_list.count;
        const auto &row=music_list.rows[r];
        uint32_t hash=2166136261u;
        auto add=[&](uint32_t v){hash=(hash^v)*16777619u;};
        auto words=[&](const char *c){for(;*c;++c)add(static_cast<uint8_t>(*c));add(0);};
        add(shown?2:1);
        if(shown){words(row.title);words(row.sub);words(row.right);add(row.play);add(row.on);}
        if(hash==music_seen[r])continue;
        music_seen[r]=hash;changed|=1u<<r;
        lv_obj_set_hidden(music_row[r],!shown);
        if(!shown)continue;
        set_text(music_title[r],row.title);set_text(music_sub[r],row.sub);set_text(music_right[r],row.right);
        set_color(music_title[r],LV_STYLE_TEXT_COLOR,row.on?Accent:Text);
        lv_obj_set_hidden(music_play[r],!row.play);
        music_prepare_row(r);
    }
    if(changed)lv_obj_update_layout(music_area);
    marks_on(music_area);
    music_changed|=changed;music_filled_now=changed!=0;
    if(!idle_running())music_draw_changed();
}
void music_show_tab() {
    for(int i=0;i<MusicTabs;++i){
        set_color(music_tabs[i],LV_STYLE_BG_COLOR,i==music_tab?Accent:Card);
        set_color(lv_obj_get_child(music_tabs[i],0),LV_STYLE_TEXT_COLOR,i==music_tab?0x06130C:Soft);
    }
}
void music_show_query() {
    char text[DECK_SPOTIFY_QUERY+8];  
    snprintf(text,sizeof(text),"%.*s_",DECK_SPOTIFY_QUERY,music_query);
    set_text(music_heading,music_query[0]?text:"What do you want to hear?");
    set_color(music_heading,LV_STYLE_TEXT_COLOR,music_query[0]?Text:Muted);
}
void music_show_list() {
    const bool search=music_tab==MusicSearch&&!music_list.open,letters_change=lv_obj_is_hidden(music_keys)==search;
    if(letters_change)marks_off(music_all);
    lv_obj_set_hidden(music_keys,!search);
    music_set_width(search?ContentW-MusicKeysW-sc(16):ContentW);
    lv_obj_set_hidden(music_back,!music_list.open);lv_obj_set_hidden(music_play_all,!music_list.open);
    lv_obj_set_x(music_heading,music_list.open?sc(100):0);
    if(search)music_show_query();
    else{set_text(music_heading,music_list.open?music_list.head:"");set_color(music_heading,LV_STYLE_TEXT_COLOR,Text);}
    const bool paged=music_list.pages>1;
    for(auto *shown:{music_up,music_down,music_pages})lv_obj_set_hidden(shown,!paged);
    if(paged){
        char text[24];snprintf(text,sizeof(text),"%d / %d",music_list.page,music_list.pages);set_text(music_pages,text);
        todo_arrow_look(music_up,music_list.page>1);todo_arrow_look(music_down,music_list.page<music_list.pages);
    }
    const char *note=!music_list_version?"Waiting for the PC":!music_now.ok?(music_now.note[0]?music_now.note:"Sign in to Spotify in the Tessera app on the PC")
                     :music_list.busy&&!music_list.count?"Asking Spotify\xE2\x80\xA6":music_list.count?"":music_list.note;
    set_text(music_note,note);lv_obj_set_hidden(music_note,!note[0]);
    music_fill_rows();
    if(letters_change){
        music_changed=0;
        lv_obj_update_layout(music_all);
        marks_on(music_all);
        draw_in_strips(music_all);
        update_tile_cuts();
    }
}
void music_show_level(int level) {
    const bool known=level>=0;
    lv_obj_set_hidden(music_level,!known);lv_obj_set_hidden(music_level_text,!known);
    if(!known)return;
    lv_obj_set_width(music_level_fill,LV_MAX(sc(22),MusicVolumeW*level/100));
    char text[16];snprintf(text,sizeof(text),"%d %%",level);set_text(music_level_text,text);
}
void music_show_time() {
    const int run=music_now.playing?static_cast<int>((millis()-music_now_at)/1000):0;
    const int at=LV_MIN(music_now.position+run,music_now.length);
    if(at==music_second)return;
    music_second=at;
    char text[32]="";
    if(music_now.length)snprintf(text,sizeof(text),"%d:%02d / %d:%02d",at/60,at%60,music_now.length/60,music_now.length%60);
    set_text(music_time,text);
    lv_obj_set_width(music_done,music_now.length?LV_MAX(1,static_cast<int>(static_cast<int64_t>(ContentW)*at/music_now.length)):0);
}
void music_show_now() {
    set_text(music_song,music_now.title[0]?music_now.title:music_now.ok?"Nothing is playing":"Spotify");
    char who[160];
    if(music_now.artist[0]&&music_now.device[0])snprintf(who,sizeof(who),"%s  \xC2\xB7  %s",music_now.artist,music_now.device);
    else snprintf(who,sizeof(who),"%s",music_now.artist[0]?music_now.artist:music_now.device);
    const bool note=music_now.note[0]&&music_now.ok;  /* a note takes the time's place too */
    set_text(music_artist,note?music_now.note:who);
    set_color(music_artist,LV_STYLE_TEXT_COLOR,note?Amber:Muted);
    const int32_t words=lv_obj_get_style_width(music_song,LV_PART_MAIN),width=note?words:words-sc(140);
    if(lv_obj_get_style_width(music_artist,LV_PART_MAIN)!=width)lv_obj_set_width(music_artist,width);
    lv_obj_set_hidden(music_time,note);
    char packed[5]{};
    if(music_icon[MusicToggle]&&deck_lucide_glyph(music_now.playing?"lc:e12e":"lc:e13c",packed))set_text(music_icon[MusicToggle],packed);
    set_color(music_icon[MusicShuffle],LV_STYLE_TEXT_COLOR,music_now.shuffle?Accent:Soft);
    set_color(music_icon[MusicLike],LV_STYLE_TEXT_COLOR,music_now.liked==1?Accent:Soft);
    lv_obj_set_hidden(music_button[MusicLike],music_now.liked<0);
    if(!music_volume_hold&&music_volume!=music_now.volume){music_volume=music_now.volume;music_show_level(music_volume);}
    music_second=-1;music_show_time();
}
/* Follows the PC while the screen shows, or while its picture is made. */
void sync_music() {
    if(music_volume_hold&&static_cast<int32_t>(millis()-music_volume_hold)>=0){music_volume_hold=0;music_now_version=0;}
    bool list=false;
    if(music_now_version!=deck_model_spotify_now_version()){
        const bool ok=music_now.ok;
        music_now_version=deck_model_spotify_now_version();
        deck_model_spotify_now(&music_now);music_now_at=millis();
        music_show_now();
        list=ok!=music_now.ok||!music_now.ok;
    } else if(music_now.playing)music_show_time();
    if(music_list_version!=deck_model_spotify_list_version()){
        music_list_version=deck_model_spotify_list_version();
        deck_model_spotify_list(&music_list_next);
        /* A list sent before the tap on another tab arrived there must not pull the screen back. */
        if(music_list_next.tab!=music_tab&&music_tap_at&&millis()-music_tap_at<1500){music_list_version=0;return;}
        const bool first=music_list_next.tab!=music_tab;
        music_list=music_list_next;music_tab=music_list.tab;
        if(first)snprintf(music_query,sizeof(music_query),"%s",music_list.query);
        music_show_tab();list=true;
    }
    if(list)music_show_list();
}
void music_tab_pressed(lv_event_t *event) {
    const int tab=slot_of(event);
    if(!music_ready()||(tab==music_tab&&!music_list.open))return;
    music_tab=tab;music_tap_at=millis();
    char rest[16];snprintf(rest,sizeof(rest),",\"i\":%d",tab);music_say("tab",rest);
    music_show_tab();
}
void music_row_pressed(lv_event_t *event) {
    const int r=slot_of(event);
    if(!music_ready()||r<0||r>=music_list.count)return;
    lv_point_t point{};if(lv_indev_t *indev=lv_indev_active())lv_indev_get_point(indev,&point);
    lv_area_t area;lv_obj_get_coords(music_row[r],&area);
    char rest[32];snprintf(rest,sizeof(rest),",\"i\":%d,\"rev\":%d",r,music_list.rev);
    music_say(music_list.rows[r].play&&point.x>area.x2-MusicPlayW?"play":"row",rest);
}
void music_turn(int step) {
    if(music_list.page+step<1||music_list.page+step>music_list.pages){shake(music_area,step);return;}
    char rest[16];snprintf(rest,sizeof(rest),",\"i\":%d",step);music_say("page",rest);
}
void music_action(lv_event_t *event) {
    const int action=slot_of(event);
    if(!music_ready())return;
    if(action==MusicUp||action==MusicDown){music_turn(action==MusicDown?1:-1);return;}
    music_say(MusicWords[action]);
    if(action==MusicToggle){  /* at once: Spotify's own answer takes a moment */
        music_now.position=LV_MAX(0,music_second);music_now_at=millis();
        music_now.playing=!music_now.playing;music_show_now();
    }
}
void music_letter(lv_event_t *event) {
    auto *keys=lv_event_get_target_obj(event);
    const uint32_t id=lv_buttonmatrix_get_selected_button(keys);
    const char *text=id==LV_BUTTONMATRIX_BUTTON_NONE?nullptr:lv_buttonmatrix_get_button_text(keys,id);
    if(!text||!music_ready())return;
    size_t n=strlen(music_query);
    if(!strcmp(text,"Clear"))n=0;
    else if(!strcmp(text,"Delete")){if(n)--n;}
    else if(n+1<sizeof(music_query)&&(n||strcmp(text,"Space")))music_query[n++]=!strcmp(text,"Space")?' ':text[0];
    else return;
    music_query[n]='\0';
    music_show_query();
    char rest[DECK_SPOTIFY_QUERY+8];snprintf(rest,sizeof(rest),",\"q\":\"%s\"",music_query);music_say("search",rest);
}
void music_volume_touch(lv_event_t *event) {
    auto *indev=lv_indev_active();
    if(!indev||!music_ready()||music_volume<0)return;
    const bool released=lv_event_get_code(event)==LV_EVENT_RELEASED;
    lv_point_t point;lv_area_t area;lv_indev_get_point(indev,&point);lv_obj_get_coords(music_level,&area);
    const int level=LV_CLAMP(0,(point.x-area.x1)*100/LV_MAX(1,area.x2-area.x1),100);
    music_volume_hold=millis()+1500;
    if(level==music_volume&&!released)return;
    music_volume=level;music_show_level(level);
    if(!released&&millis()-music_volume_sent<150)return;
    music_volume_sent=millis();
    char rest[16];snprintf(rest,sizeof(rest),",\"i\":%d",level);music_say("volume",rest);
}
void music_swipe(lv_event_t *) {
    auto *indev=lv_indev_active();if(!indev)return;
    const lv_dir_t dir=lv_indev_get_gesture_dir(indev);
    if(dir==LV_DIR_RIGHT&&finger_peak&&finger_peak()>=2)return;
    if(dir==LV_DIR_LEFT)return;
    lv_indev_wait_release(indev);  /* no tap for the row the swipe began on */
    if(deck_model_locked())return;
    if(dir==LV_DIR_RIGHT){if(music_list.open&&music_ready())music_say("back");else set_view(ViewKeys);}
    else if(music_ready())music_turn(dir==LV_DIR_TOP?1:-1);
}
lv_obj_t *music_pill(lv_obj_t *parent,int x,int y,int w,int h,const char *icon,const char *text,int action) {
    auto *button=todo_pill(parent,w,h,icon,text);lv_obj_set_pos(button,x,y);
    lv_obj_set_ext_click_area(button,sc(6));
    lv_obj_add_event_cb(button,music_action,LV_EVENT_CLICKED,slot_data(action));
    return button;
}
void build_music(lv_obj_t *view) {
    const lv_font_t *name_font=fit(&fq_font_dejavu_24),*small=fit(&fq_font_dejavu_20),*bold=fit(&fq_font_dejavu_bold_20);
    const int gap=sc(8),tab_w=(ContentW-(MusicTabs-1)*gap)/MusicTabs,tab_h=52,line_y=Top+tab_h+gap,line_h=48,rows_y=line_y+line_h+gap;
    MusicBarY=H-Top-96;
    MusicRowPitch=(MusicBarY-rows_y)/MusicRows;MusicRowH=MusicRowPitch-gap;
    lv_obj_set_clickable(view,true);lv_obj_set_gesture_bubble(view,false);
    lv_obj_add_event_cb(view,music_swipe,LV_EVENT_GESTURE,nullptr);
    music_all=clear_box(view,Pad,0,ContentW,H);
    for(int i=0;i<MusicTabs;++i){
        auto *tab=music_tabs[i]=lv_button_create(music_all);flat(tab,Card);
        lv_obj_set_pos(tab,i*(tab_w+gap),Top);lv_obj_set_size(tab,tab_w,tab_h);lv_obj_set_style_radius(tab,sc(14),0);
        lv_obj_set_style_bg_color(tab,lv_color_hex(RailOn),LV_STATE_PRESSED);
        auto *caption=label(tab,MusicTabNames[i],0,0,tab_w,bold,Soft);lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_center(caption);lv_obj_set_clickable(caption,false);
        lv_obj_add_event_cb(tab,music_tab_pressed,LV_EVENT_CLICKED,slot_data(i));
    }
    /* The line under the tabs: Back and Play for an opened list, its name or the search's words, and the pages. */
    music_back=music_pill(music_all,0,line_y,sc(88),line_h,nullptr,"Back",MusicBack);
    const int arrow=sc(56),pages=sc(100),play=sc(110);
    int x=ContentW-arrow;
    music_down=music_pill(music_all,x,line_y,arrow,line_h,"lc:e06d",nullptr,MusicDown);
    x-=pages;music_pages=label(music_all,"",x,line_y+(line_h-lv_font_get_line_height(small))/2,pages,small,Muted);
    lv_obj_set_style_text_align(music_pages,LV_TEXT_ALIGN_CENTER,0);
    x-=arrow;music_up=music_pill(music_all,x,line_y,arrow,line_h,"lc:e070",nullptr,MusicUp);
    x-=play+gap;music_play_all=music_pill(music_all,x,line_y,play,line_h,nullptr,"Play all",MusicAll);
    music_heading=label(music_all,"",0,line_y+(line_h-lv_font_get_line_height(name_font))/2,x-sc(112),name_font,Text);
    lv_label_set_long_mode(music_heading,LV_LABEL_LONG_DOT);lv_obj_set_height(music_heading,lv_font_get_line_height(name_font));
    /* The letters, on one side so one hand reaches them all. */
    static const char *const letters[]={"a","b","c","d","e","f","\n","g","h","i","j","k","l","\n","m","n","o","p","q","r","\n","s","t","u","v","w","x","\n",
                                        "y","z","0","1","2","3","\n","4","5","6","7","8","9","\n","Space","Delete","Clear",""};
    music_keys=lv_buttonmatrix_create(music_all);lv_buttonmatrix_set_map(music_keys,letters);
    flat(music_keys,Bg);lv_obj_set_pos(music_keys,0,rows_y);lv_obj_set_size(music_keys,MusicKeysW,MusicBarY-rows_y-gap);
    lv_obj_set_style_pad_all(music_keys,0,0);lv_obj_set_style_pad_row(music_keys,sc(6),0);lv_obj_set_style_pad_column(music_keys,sc(6),0);
    lv_obj_set_style_radius(music_keys,0,0);lv_obj_set_style_text_font(music_keys,bold,0);
    lv_obj_set_style_bg_color(music_keys,lv_color_hex(Card),LV_PART_ITEMS);lv_obj_set_style_bg_opa(music_keys,LV_OPA_COVER,LV_PART_ITEMS);
    lv_obj_set_style_bg_color(music_keys,lv_color_hex(PressedBg),LV_PART_ITEMS|LV_STATE_PRESSED);
    lv_obj_set_style_text_color(music_keys,lv_color_hex(Text),LV_PART_ITEMS);lv_obj_set_style_radius(music_keys,sc(12),LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(music_keys,0,LV_PART_ITEMS);lv_obj_set_style_border_width(music_keys,0,LV_PART_ITEMS);
    lv_obj_set_gesture_bubble(music_keys,false);
    lv_obj_add_event_cb(music_keys,music_letter,LV_EVENT_VALUE_CHANGED,nullptr);
    lv_obj_set_hidden(music_keys,true);
    /* The rows: the whole row is the target; its right end plays a playlist or album without opening it. */
    music_area=clear_box(music_all,0,rows_y,ContentW,MusicBarY-rows_y);
    const int name_h=lv_font_get_line_height(name_font),small_h=lv_font_get_line_height(small),y0=(MusicRowH-name_h-small_h)/2;
    for(int r=0;r<MusicRows;++r){
        auto *row=music_row[r]=lv_button_create(music_area);flat(row,Card);lv_obj_set_pos(row,0,r*MusicRowPitch);lv_obj_set_size(row,ContentW,MusicRowH);
        lv_obj_set_style_radius(row,sc(16),0);lv_obj_set_style_bg_color(row,lv_color_hex(RailOn),LV_STATE_PRESSED);
        lv_obj_add_event_cb(row,music_row_pressed,LV_EVENT_CLICKED,slot_data(r));
        music_title[r]=label(row,"",sc(20),y0,sc(600),name_font,Text);
        music_sub[r]=label(row,"",sc(20),y0+name_h,sc(600),small,Muted);
        for(auto *shown:{music_title[r],music_sub[r]}){
            lv_label_set_long_mode(shown,LV_LABEL_LONG_DOT);
            lv_obj_set_height(shown,lv_font_get_line_height(shown==music_sub[r]?small:name_font));}
        music_right[r]=label(row,"",0,(MusicRowH-small_h)/2,sc(120),small,Dim);lv_obj_set_style_text_align(music_right[r],LV_TEXT_ALIGN_RIGHT,0);
        lv_obj_set_height(music_right[r],small_h);
        music_play[r]=glyph(row,"lc:e13c",ContentW-MusicPlayW/2,MusicRowH/2,sc(28),Accent);
        for(auto *shown:{music_title[r],music_sub[r],music_right[r],music_play[r]})lv_obj_set_clickable(shown,false);
        lv_obj_set_hidden(row,true);bsp_display_cull_children(row);
    }
    music_note=label(music_area,"",0,sc(150),ContentW,name_font,Muted);lv_obj_set_style_text_align(music_note,LV_TEXT_ALIGN_CENTER,0);
#if __has_include("bsp/label_run.h")
    for(auto code:{LV_EVENT_COVER_CHECK,LV_EVENT_DRAW_MAIN,LV_EVENT_DRAW_POST_END})lv_obj_add_event_cb(view,music_draw_rows,code,nullptr);
#endif
    /* What plays. */
    music_bar=box(music_all,0,MusicBarY,ContentW,96,sc(18),Card);
    const int buttons=5,button_w=72,controls=buttons*button_w,controls_x=ContentW-MusicVolumeW-sc(90)-controls-sc(12),words_w=controls_x-sc(26);
    music_song=label(music_bar,"",sc(18),12,words_w,bold,Text);
    music_artist=label(music_bar,"",sc(18),12+lv_font_get_line_height(bold),words_w-sc(140),small,Muted);
    for(auto *shown:{music_song,music_artist}){
        lv_label_set_long_mode(shown,LV_LABEL_LONG_DOT);lv_obj_set_height(shown,lv_font_get_line_height(shown==music_song?bold:small));}
    music_time=label(music_bar,"",sc(18)+words_w-sc(136),12+lv_font_get_line_height(bold),sc(136),small,Dim);
    lv_obj_set_style_text_align(music_time,LV_TEXT_ALIGN_RIGHT,0);
    const int order[]={MusicShuffle,MusicPrevious,MusicToggle,MusicNext,MusicLike};
    const char *const icons[]={"lc:e15e","lc:e15f","lc:e13c","lc:e160","lc:e0f2"};
    for(int i=0;i<buttons;++i){
        auto *button=music_button[order[i]]=lv_button_create(music_bar);flat(button,Card);
        lv_obj_set_pos(button,controls_x+i*button_w,9);lv_obj_set_size(button,button_w,72);lv_obj_set_style_radius(button,36,0);
        lv_obj_set_style_bg_color(button,lv_color_hex(RailOn),LV_STATE_PRESSED);
        music_icon[order[i]]=glyph(button,icons[i],button_w/2,36,sc(order[i]==MusicToggle?32:26),order[i]==MusicToggle?Text:Soft);
        lv_obj_add_event_cb(button,music_action,LV_EVENT_CLICKED,slot_data(order[i]));
    }
    music_level=clear_box(music_bar,ContentW-MusicVolumeW-sc(90),10,MusicVolumeW,70);
    lv_obj_set_clickable(music_level,true);lv_obj_set_gesture_bubble(music_level,false);
    const int thick=sc(22);
    box(music_level,0,(70-thick)/2,MusicVolumeW,thick,thick/2,Bg);music_level_fill=box(music_level,0,(70-thick)/2,thick,thick,thick/2,Cyan);
    for(auto code:{LV_EVENT_PRESSED,LV_EVENT_PRESSING,LV_EVENT_RELEASED})lv_obj_add_event_cb(music_level,music_volume_touch,code,nullptr);
    music_level_text=label(music_bar,"",ContentW-sc(84),10+(70-lv_font_get_line_height(small))/2,sc(72),small,Soft);
    lv_obj_set_style_text_align(music_level_text,LV_TEXT_ALIGN_RIGHT,0);
    music_done=box(music_all,0,MusicBarY+96-4,0,4,0,Accent);
    music_show_tab();music_show_level(-1);music_set_width(ContentW);music_show_now();music_show_list();
}
