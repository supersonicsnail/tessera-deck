/* Part of deck_model.c: the Discord and Spotify screens. Their messages are too big for the console task's stack, so
 * each is parsed into a scratch copy that is used only under the lock. */

EXT_RAM_BSS_ATTR static deck_discord_t s_discord, s_discord_scratch;
static uint32_t s_discord_version = 1;

static int at_least_one(int value)
{
    return value < 1 ? 1 : value;
}

static bool discord_from_json(const cJSON *json, deck_discord_t *out)
{
    const cJSON *list = list_of(json, "users", DECK_DISCORD_MAX), *item;
    const cJSON *page = field(json, "page"), *pages = field(json, "pages"), *channels = field(json, "channels");
    if (!list || (page && !cJSON_IsNumber(page)) || (pages && !cJSON_IsNumber(pages)) ||
        (channels && !cJSON_IsArray(channels)))
        return false;
    COPY_FIELD(out->title, json, "title");
    out->ready = is_true(json, "ready");
    out->mute = is_true(json, "mute");
    out->deaf = is_true(json, "deaf");
    out->self_speaking = is_true(json, "selfSpeaking");
    out->pages = at_least_one(pages ? pages->valueint : 1);
    out->page = at_least_one(page ? page->valueint : 1);
    if (out->page > out->pages) out->page = out->pages;
    for (int i = 0; i < 3; ++i) {
        const cJSON *name = cJSON_GetArrayItem(channels, i);
        if (cJSON_IsString(name)) COPY_TEXT(out->channels[i], name->valuestring);
    }
    cJSON_ArrayForEach(item, list) {
        const char *id = text_of(item, "id");
        const size_t id_length = strlen(id);
        const int i = out->count++;
        if (!id_length || id_length >= sizeof(out->users[i].id) || strspn(id, "0123456789") != id_length ||
            !whole_number(field(item, "level"), 0, 200, &out->users[i].level))
            return false;
        COPY_TEXT(out->users[i].id, id);
        COPY_FIELD(out->users[i].name, item, "name");
        out->users[i].speaking = is_true(item, "speaking");
    }
    return true;
}

static bool read_discord(const cJSON *json)
{
    model_lock();
    memset(&s_discord_scratch, 0, sizeof(s_discord_scratch));
    const bool valid = discord_from_json(json, &s_discord_scratch);
    if (valid) keep_if_changed(&s_discord, &s_discord_scratch, sizeof(s_discord), &s_discord_version);
    model_unlock();
    return valid;
}

bool deck_model_discord_from_json(const char *json_text) { return read_json(json_text, read_discord); }
void deck_model_discord(deck_discord_t *out) { LOCKED(if (out) *out = s_discord); }
uint32_t deck_model_discord_version(void) { return LOCKED_GET(s_discord_version); }

EXT_RAM_BSS_ATTR static deck_spotify_now_t s_spotify_now, s_spotify_now_scratch;
EXT_RAM_BSS_ATTR static deck_spotify_list_t s_spotify_list, s_spotify_list_scratch;
static uint32_t s_spotify_now_version = 1, s_spotify_list_version = 1;
#define SPOTIFY_SECONDS_MAX 864000

static bool spotify_now_from_json(const cJSON *json, deck_spotify_now_t *out)
{
    COPY_FIELD(out->title, json, "t");
    COPY_FIELD(out->artist, json, "a");
    COPY_FIELD(out->device, json, "d");
    COPY_FIELD(out->note, json, "e");
    return cJSON_IsObject(json) && bit_of(json, "ok", &out->ok) && bit_of(json, "on", &out->playing) &&
           bit_of(json, "sh", &out->shuffle) && whole_or(json, "lk", -1, 1, -1, &out->liked) &&
           whole_or(json, "vol", -1, 100, -1, &out->volume) &&
           whole_or(json, "pos", 0, SPOTIFY_SECONDS_MAX, 0, &out->position) &&
           whole_or(json, "len", 0, SPOTIFY_SECONDS_MAX, 0, &out->length);
}

static bool read_spotify_now(const cJSON *json)
{
    model_lock();
    memset(&s_spotify_now_scratch, 0, sizeof(s_spotify_now_scratch));
    const bool valid = spotify_now_from_json(json, &s_spotify_now_scratch);
    if (valid) {
        s_spotify_now = s_spotify_now_scratch;
        ++s_spotify_now_version;  /* also when nothing differs: the position was read again */
    }
    model_unlock();
    return valid;
}

static bool spotify_list_from_json(const cJSON *json, deck_spotify_list_t *out)
{
    const cJSON *list = list_of(json, "rows", DECK_SPOTIFY_ROWS), *item;
    if (!list || !whole_or(json, "tab", 0, DECK_SPOTIFY_TABS - 1, 0, &out->tab) ||
        !whole_or(json, "pages", 1, 100000, 1, &out->pages) || !whole_or(json, "page", 1, out->pages, 1, &out->page) ||
        !whole_or(json, "rev", 0, 9999, 0, &out->rev) || !bit_of(json, "open", &out->open) ||
        !bit_of(json, "busy", &out->busy))
        return false;
    COPY_FIELD(out->head, json, "head");
    COPY_FIELD(out->note, json, "note");
    COPY_FIELD(out->query, json, "q");
    cJSON_ArrayForEach(item, list) {
        if (!cJSON_IsObject(item)) return false;
        const int i = out->count++;
        COPY_FIELD(out->rows[i].title, item, "t");
        COPY_FIELD(out->rows[i].sub, item, "s");
        COPY_FIELD(out->rows[i].right, item, "r");
        out->rows[i].play = field(item, "p") != NULL;
        out->rows[i].on = field(item, "on") != NULL;
    }
    return true;
}

static bool read_spotify_list(const cJSON *json)
{
    model_lock();
    memset(&s_spotify_list_scratch, 0, sizeof(s_spotify_list_scratch));
    const bool valid = spotify_list_from_json(json, &s_spotify_list_scratch);
    if (valid) keep_if_changed(&s_spotify_list, &s_spotify_list_scratch, sizeof(s_spotify_list), &s_spotify_list_version);
    model_unlock();
    return valid;
}

bool deck_model_spotify_now_from_json(const char *json_text) { return read_json(json_text, read_spotify_now); }
bool deck_model_spotify_list_from_json(const char *json_text) { return read_json(json_text, read_spotify_list); }
void deck_model_spotify_now(deck_spotify_now_t *out) { LOCKED(if (out) *out = s_spotify_now); }
void deck_model_spotify_list(deck_spotify_list_t *out) { LOCKED(if (out) *out = s_spotify_list); }
uint32_t deck_model_spotify_now_version(void) { return LOCKED_GET(s_spotify_now_version); }
uint32_t deck_model_spotify_list_version(void) { return LOCKED_GET(s_spotify_list_version); }
