/* Discord voice: your own buttons, a volume fader for each person in the channel, and channels to join. The faders stay
 * across changes of who speaks, and a drag stays with the person it began on. */
#include "screens.h"
#include <cstdio>

namespace ui {
constexpr int Gap = 15, ButtonH = 73, AreaH = H - BodyY, MostLevel = 200;
constexpr int CardW = (ContentW - 5 * Gap) / 6, CardsY = ButtonH + Gap, CardH = AreaH - Top - ButtonH - Gap - CardsY,
              TrackH = CardH - 143;
constexpr uint32_t SendMs = 60;
enum { Mute, Deafen, Leave, NextPage, Join, ActionCount = Join + 3 };
struct Speaker {
    lv_obj_t *card, *name, *level;
    Fader fader;
    uint32_t sent = 0, hold = 0, readout = 0;
    bool dragging = false;
    char drag_id[21] = "";
};
static Speaker speakers[DECK_DISCORD_MAX];
EXT_RAM_BSS_ATTR static deck_discord_t voice, next;
static struct {
    lv_obj_t *area, *cards, *title, *buttons[ActionCount], *captions[ActionCount];
    uint32_t version = UINT32_MAX;
} discord;

static void draw_speaker(int i, bool dragging = false) {
    auto &to = speakers[i];
    const auto &user = voice.users[i];
    move_fader(to.fader, user.level, MostLevel);
    set_bg(to.fader.fill, user.speaking ? Accent : Cyan);
    if (dragging && millis() - to.readout < ReadoutMs) return;
    to.readout = millis();
    char text[12];
    snprintf(text, sizeof(text), "%d %%", user.level);
    set_text(to.level, text);
    set_text_color(to.level, user.speaking ? Accent : Text);
}
static bool ready() { return can_send() && voice.ready; }
static void action_pressed(lv_event_t *event) {
    static const char *const Words[] = {"mute", "deaf", "leave", "next"};
    const int action = slot_of(event);
    if (!ready()) return;
    if (action >= Join)
        send("{\"type\":\"discord\",\"do\":\"join\",\"level\":%d}", action - Join);
    else
        send("{\"type\":\"discord\",\"do\":\"%s\"}", Words[action]);
}
static void fader_touch(lv_event_t *event) {
    const int i = slot_of(event);
    const auto code = lv_event_get_code(event);
    auto &to = speakers[i];
    auto &user = voice.users[i];
    if (code == LV_EVENT_PRESS_LOST) {
        to.dragging = false;
        to.drag_id[0] = '\0';
        return;
    }
    if (i >= voice.count || !lv_indev_active() || !ready()) return;
    const bool released = code == LV_EVENT_RELEASED;
    if (code == LV_EVENT_PRESSED) {
        to.dragging = true;
        memcpy(to.drag_id, user.id, sizeof(to.drag_id));
    } else if (released)
        to.dragging = false;
    const int level = fader_level(to.fader, MostLevel);
    to.hold = millis() + HoldMs;
    const char *id = to.drag_id[0] ? to.drag_id : user.id;
    if (level == user.level && !released) {
        if (millis() - to.readout >= ReadoutMs) draw_speaker(i);
        return;
    }
    user.level = level;
    draw_speaker(i, !released);
    if (!released && millis() - to.sent < SendMs) return;
    to.sent = millis();
    send("{\"type\":\"discord\",\"do\":\"volume\",\"id\":\"%s\",\"level\":%d}", id, level);
    if (released) to.drag_id[0] = '\0';
}

static void sync_actions() {
    char page[40];
    snprintf(page, sizeof(page), "Next  %d/%d", next.page, next.pages);
    const char *captions[ActionCount] = {next.mute ? "Unmute" : "Mute",
                                         next.deaf ? "Undeafen" : "Deafen",
                                         "Leave",
                                         page,
                                         next.channels[0],
                                         next.channels[1],
                                         next.channels[2]};
    for (int i = 0; i < ActionCount; ++i) {
        const bool hide = !next.ready || !captions[i][0] || (i == NextPage && next.pages < 2);
        if (lv_obj_is_hidden(discord.buttons[i]) != hide) lv_obj_set_hidden(discord.buttons[i], hide);
        if (!hide) set_text(discord.captions[i], captions[i]);
    }
    set_bg(discord.buttons[Mute], next.mute ? AlertBg : Card);
    set_bg(discord.buttons[Deafen], next.deaf ? AlertBg : Card);
    set_text_color(discord.captions[Mute], next.self_speaking ? Accent : Text);
}
static void sync_speaker(int i) {
    auto &to = speakers[i];
    auto &user = next.users[i];
    const auto &old = voice.users[i];
    const bool hide = i >= next.count, was_hidden = lv_obj_is_hidden(to.card);
    if (was_hidden != hide) lv_obj_set_hidden(to.card, hide);
    if (hide) {
        to.hold = 0;
        to.dragging = false;
        to.drag_id[0] = '\0';
        return;
    }
    const bool same_user = i < voice.count && !strcmp(old.id, user.id);
    if (!same_user) {
        to.hold = 0;
        to.dragging = false;
    }
    if (to.hold && due(to.hold)) to.hold = 0;
    if (to.dragging || to.hold) user.level = old.level; /* the finger's, not yet the host's */
    set_text(to.name, user.name);
    set_text_color(to.name, user.speaking ? Accent : Soft);
    const bool draw = was_hidden || !same_user || old.speaking != user.speaking || old.level != user.level;
    voice.users[i] = user;
    if (draw) draw_speaker(i, to.dragging);
}
void sync_discord() {
    deck_model_discord(&next);
    set_text(discord.title, next.title[0] ? next.title : "Waiting for the host");
    sync_actions();
    for (int i = 0; i < DECK_DISCORD_MAX; ++i) sync_speaker(i);
    voice = next;
    discord.version = deck_model_discord_version();
}
void update_discord() {
    bool let_go = false;
    for (auto &speaker : speakers)
        if (speaker.hold && due(speaker.hold)) {
            speaker.hold = 0;
            let_go = true;
        }
    if (view == ViewDiscord && (let_go || discord.version != deck_model_discord_version())) sync_discord();
}

static void build_actions() {
    for (int i = 0; i < ActionCount; ++i) { /* your own above the people, the channels below */
        const int in_row = i < Join ? 4 : 3, width = (ContentW - (in_row - 1) * Gap) / in_row;
        auto *item = discord.buttons[i] =
            button(discord.area, (i % 4) * (width + Gap), i < Join ? 0 : AreaH - Top - ButtonH, width, ButtonH, 18,
                   i == Leave ? AlertBg : Card, action_pressed, i);
        pressed_bg(item, RailOn);
        discord.captions[i] = caption(item, "", width - 15, &fq_font_dejavu_24, Text);
        lv_obj_set_hidden(item, true);
    }
}
static void build_speaker(int i) {
    auto &to = speakers[i];
    auto *card = to.card = box(discord.cards, i * (CardW + Gap), 0, CardW, CardH, 20, Card);
    to.level = centered(label(card, "", 0, 18, CardW, &fq_font_dejavu_bold_30, Text));
    to.fader = make_fader(card, CardW, 70, LV_MIN(138, CardW - 15), TrackH, 50, Cyan);
    on(to.fader.zone, {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST}, fader_touch, i);
    to.name = centered(label(card, "", 8, CardH - 55, CardW - 15, &fq_font_dejavu_24, Soft));
    lv_obj_set_hidden(card, true);
}
void build_discord() {
    auto *root = views[ViewDiscord];
    head(root, "Discord", &discord.title);
    discord.area = clear_box(root, Pad, BodyY, ContentW, AreaH);
    build_actions();
    discord.cards = cards[ViewDiscord] = clear_box(discord.area, 0, CardsY, ContentW, CardH);
    for (int i = 0; i < DECK_DISCORD_MAX; ++i) build_speaker(i);
    add_offline_card(discord.area);
    for (auto *parent : {discord.area, discord.cards}) bsp_display_cull_children(parent);
}
} // namespace ui
