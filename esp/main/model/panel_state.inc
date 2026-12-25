/* Part of deck_model.c: the display, the lock, brightness, which screen shows, and the host link. */

static bool s_dimmed;
static uint32_t s_wake_seq;

void deck_model_set_dimmed(bool dimmed) { LOCKED(s_dimmed = dimmed); }
bool deck_model_dimmed(void) { return LOCKED_GET(s_dimmed); }
void deck_model_request_wake(void) { LOCKED(s_dimmed = false; ++s_wake_seq); }
uint32_t deck_model_wake_sequence(void) { return LOCKED_GET(s_wake_seq); }

static int s_screen_request = -1;
static deck_screen_t s_screen = DECK_SCREEN_DECK;
static bool s_touch_return;
static char s_ambient[DECK_AMBIENT_MAX + 1];
static uint32_t s_ambient_version = 1;

void deck_model_request_screen(deck_screen_t screen) { LOCKED(s_screen_request = screen); }
int deck_model_take_screen_request(void) { return LOCKED_TAKE(s_screen_request, -1); }
void deck_model_set_screen(deck_screen_t screen) { LOCKED(s_screen = screen); }
deck_screen_t deck_model_screen(void) { return LOCKED_GET(s_screen); }
void deck_model_note_touch_return(void) { LOCKED(s_touch_return = true); }
bool deck_model_take_touch_return(void) { return LOCKED_TAKE(s_touch_return, false); }

void deck_model_set_ambient(const char *line)
{
    if (!line) line = "";
    model_lock();
    if (strncmp(s_ambient, line, sizeof(s_ambient)) != 0) {
        COPY_TEXT(s_ambient, line);
        ++s_ambient_version;
    }
    model_unlock();
}

void deck_model_ambient(char *out, size_t size) { LOCKED(copy_text(out, size, s_ambient)); }
uint32_t deck_model_ambient_version(void) { return LOCKED_GET(s_ambient_version); }

static int s_view_request = -1;
void deck_model_request_view(int view) { LOCKED(s_view_request = view); }
int deck_model_take_view_request(void) { return LOCKED_TAKE(s_view_request, -1); }

static deck_place_t s_place;
void deck_model_set_place(const deck_place_t *place) { LOCKED(s_place = *place); }
void deck_model_place(deck_place_t *out) { LOCKED(*out = s_place); }

static bool s_locked;
void deck_model_set_locked(bool locked) { LOCKED(s_locked = locked); }
bool deck_model_locked(void) { return LOCKED_GET(s_locked); }

static int s_brightness = 100, s_brightness_wanted = -1;
static bool s_brightness_save;

void deck_model_set_brightness(int level) { LOCKED(s_brightness = level); }
int deck_model_brightness(void) { return LOCKED_GET(s_brightness); }

void deck_model_request_brightness(int level, bool save)
{
    if (level < 1 || level > 100) return;
    /* A save stays pending until main takes it, even if a later drag step only previews. */
    LOCKED(s_brightness = s_brightness_wanted = level; s_brightness_save |= save);
}

bool deck_model_take_brightness_request(int *level, bool *save)
{
    model_lock();
    const bool pending = s_brightness_wanted >= 0;
    if (pending) {
        *level = s_brightness_wanted;
        *save = s_brightness_save;
        s_brightness_wanted = -1;
        s_brightness_save = false;
    }
    model_unlock();
    return pending;
}

static int64_t s_host_seen_ms = -1;

void deck_model_note_host(void)
{
    const int64_t now = esp_timer_get_time() / 1000;
    LOCKED(s_host_seen_ms = now);
}

bool deck_model_host_linked(int64_t timeout_ms)
{
    const int64_t now = esp_timer_get_time() / 1000, seen = LOCKED_GET(s_host_seen_ms);
    return seen >= 0 && now - seen <= timeout_ms;
}
