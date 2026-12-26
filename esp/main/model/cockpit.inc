/* Part of deck_model.c: the mixer, the PC's vital signs and the rail. */

#define COLOR_METER 0x58E09B  /* a fader or reading without a color */

typedef struct {
    deck_fader_t items[DECK_FADERS_MAX];
    int count;
} fader_list_t;
typedef struct {
    deck_stat_t items[DECK_STATS_MAX];
    int count;
} stat_list_t;
typedef struct {
    deck_rail_item_t items[DECK_RAIL_MAX];
    int count;
} rail_list_t;
static fader_list_t s_faders;
static stat_list_t s_stats;
static rail_list_t s_rail;
static uint32_t s_faders_version = 1, s_stats_version = 1, s_rail_version = 1;

/* An id travels back to the host inside a JSON string, so it may not contain what would end that string. */
static bool audio_id_is_safe(const char *id)
{
    if (!id[0] || strlen(id) > DECK_ID_MAX) return false;
    for (const char *c = id; *c; ++c)
        if ((unsigned char)*c < 0x20 || *c == '"' || *c == '\\') return false;
    return true;
}

static bool read_faders(const cJSON *json)
{
    const cJSON *list = list_of(json, "faders", DECK_FADERS_MAX), *item;
    if (!list) return false;
    fader_list_t next;
    memset(&next, 0, sizeof(next));
    cJSON_ArrayForEach(item, list) {
        deck_fader_t *fader = &next.items[next.count++];
        fader->color = COLOR_METER;
        if (!audio_id_is_safe(text_of(item, "id")) || !color_of(item, "color", &fader->color)) return false;
        COPY_FIELD(fader->id, item, "id");
        COPY_FIELD(fader->name, item, "name");
        fader->level = percent_of(item, "level");
        fader->muted = is_true(item, "muted");
        fader->mic = is_true(item, "mic");
    }
    LOCKED(keep_if_changed(&s_faders, &next, sizeof(next), &s_faders_version));
    return true;
}

static bool read_stats(const cJSON *json)
{
    const cJSON *list = list_of(json, "stats", DECK_STATS_MAX), *item;
    if (!list) return false;
    stat_list_t next;
    memset(&next, 0, sizeof(next));
    cJSON_ArrayForEach(item, list) {
        deck_stat_t *stat = &next.items[next.count++];
        stat->color = COLOR_METER;
        if (!color_of(item, "color", &stat->color)) return false;
        COPY_FIELD(stat->name, item, "name");
        COPY_FIELD(stat->value, item, "value");
        COPY_FIELD(stat->unit, item, "unit");
        stat->percent = percent_of(item, "p");
        stat->warn = is_true(item, "warn");
    }
    LOCKED(keep_if_changed(&s_stats, &next, sizeof(next), &s_stats_version));
    return true;
}

static bool read_rail(const cJSON *json)
{
    enum { RAIL_T3 = 1, RAIL_PAGE = 4, RAIL_ACTION = 5, RAIL_AGENTS = 7 };  /* deck_rail_item_t.kind */
    static const char *const kinds[] = {"keys", "t3", "mixer", "status", "page",
                                        "act", "todo", "agents", "discord", "spotify", "couch"};
    const cJSON *list = list_of(json, "rail", DECK_RAIL_MAX), *item;
    if (!list) return false;
    rail_list_t next;
    memset(&next, 0, sizeof(next));
    cJSON_ArrayForEach(item, list) {
        int kind = INDEX_OF(text_of(item, "k"), kinds);
        if (kind < 0) return false;
        if (kind == RAIL_AGENTS) kind = RAIL_T3;  /* an older host's name for the screen the T3 screen replaced */
        deck_rail_item_t *entry = &next.items[next.count++];
        entry->kind = (uint8_t)kind;
        if (kind == RAIL_PAGE || kind == RAIL_ACTION) COPY_FIELD(entry->icon, item, "i");
        if (kind == RAIL_PAGE) {
            if (!text_of(item, "p")[0] || !text_of(item, "g")[0]) return false;
            COPY_FIELD(entry->profile, item, "p");
            COPY_FIELD(entry->page, item, "g");
        }
    }
    LOCKED(keep_if_changed(&s_rail, &next, sizeof(next), &s_rail_version));
    return true;
}

bool deck_model_faders_from_json(const char *json_text) { return read_json(json_text, read_faders); }
bool deck_model_stats_from_json(const char *json_text) { return read_json(json_text, read_stats); }
bool deck_model_rail_from_json(const char *json_text) { return read_json(json_text, read_rail); }

int deck_model_faders(deck_fader_t *out, int max_out)
{
    return copy_list(out, max_out, s_faders.items, &s_faders.count, sizeof(s_faders.items[0]));
}

int deck_model_stats(deck_stat_t *out, int max_out)
{
    return copy_list(out, max_out, s_stats.items, &s_stats.count, sizeof(s_stats.items[0]));
}

int deck_model_rail(deck_rail_item_t *out, int max_out)
{
    return copy_list(out, max_out, s_rail.items, &s_rail.count, sizeof(s_rail.items[0]));
}

uint32_t deck_model_faders_version(void) { return LOCKED_GET(s_faders_version); }
uint32_t deck_model_stats_version(void) { return LOCKED_GET(s_stats_version); }
uint32_t deck_model_rail_version(void) { return LOCKED_GET(s_rail_version); }

static char s_endpoints[2][128];  /* the PC's speaker and microphone */
void deck_model_set_endpoint(bool mic, const char *name) { LOCKED(COPY_TEXT(s_endpoints[mic], name)); }
void deck_model_endpoint(bool mic, char *out, size_t size) { LOCKED(copy_text(out, size, s_endpoints[mic])); }
