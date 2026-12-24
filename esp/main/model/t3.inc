/* Part of deck_model.c: the T3 screen (host/t3_link.py). */

/* The lanes on show, or one page of the settled threads. */
typedef struct {
    deck_t3_lane_t items[DECK_T3_MAX];
    int count;
    char problem[96];
    bool auth;
    bool prev, more;  /* history only: there is a page before, after */
} t3_lanes_t;
static t3_lanes_t s_t3;
EXT_RAM_BSS_ATTR static t3_lanes_t s_history;
static uint32_t s_t3_version = 1;

static uint8_t t3_state_of(const cJSON *item)
{
    switch (text_of(item, "s")[0]) {
        case 'r': return DECK_T3_WORKING;
        case 'w': return DECK_T3_WAITING;
        case 'd': return DECK_T3_DONE;
        case 'f': return DECK_T3_FAILED;
        case 's': return DECK_T3_STOPPED;
        default: return DECK_T3_IDLE;
    }
}

static bool read_t3(const cJSON *json)
{
    const cJSON *list = list_of(json, "t3", DECK_T3_MAX), *item;
    if (!list) return false;
    t3_lanes_t next;
    memset(&next, 0, sizeof(next));
    cJSON_ArrayForEach(item, list) {
        if (!handle_is_safe(text_of(item, "id"))) return false;
        deck_t3_lane_t *lane = &next.items[next.count++];
        COPY_FIELD(lane->id, item, "id");
        COPY_FIELD(lane->name, item, "n");
        COPY_FIELD(lane->project, item, "p");
        COPY_FIELD(lane->text, item, "x");
        COPY_FIELD(lane->at, item, "at");
        lane->state = t3_state_of(item);
    }
    if (is_true(json, "history")) {
        next.prev = is_true(json, "prev");
        next.more = is_true(json, "more");
        LOCKED(s_history = next; ++s_t3_version);
        return true;
    }
    COPY_FIELD(next.problem, json, "e");
    next.auth = is_one(json, "auth");
    LOCKED(keep_if_changed(&s_t3, &next, sizeof(next), &s_t3_version));
    return true;
}

bool deck_model_t3_from_json(const char *json_text) { return read_json(json_text, read_t3); }

int deck_model_t3(deck_t3_lane_t *out, int max_out)
{
    return copy_list(out, max_out, s_t3.items, &s_t3.count, sizeof(s_t3.items[0]));
}

int deck_model_t3_history(deck_t3_lane_t *out, bool *prev, bool *more)
{
    model_lock();
    memcpy(out, s_history.items, sizeof(s_history.items));
    *prev = s_history.prev;
    *more = s_history.more;
    const int count = s_history.count;
    model_unlock();
    return count;
}

void deck_model_t3_problem(char *out, size_t size, bool *needs_sign_in)
{
    model_lock();
    copy_text(out, size, s_t3.problem);
    if (needs_sign_in) *needs_sign_in = s_t3.auth;
    model_unlock();
}

uint32_t deck_model_t3_version(void) { return LOCKED_GET(s_t3_version); }

/* ---- The opened thread -------------------------------------------------------------------------- */
EXT_RAM_BSS_ATTR static deck_t3_detail_t s_t3_detail;
static bool s_t3_open;
static uint32_t s_t3_detail_version = 1, s_t3_text_version = 1;

/* Its message as a picture: one compressed upload in flight, base64 of 3-byte runs (length, then two bytes of color).
 * The UI gets the buffer only when every run is present and the decoded length matches. A new detail drops a partial
 * upload. */
#define PICTURE_CHARS_MAX 1048576
#define PICTURE_PIECE_MAX 960
static struct {
    uint8_t *runs;
    int chars, received;  /* base64 characters: in all, so far */
    int width, height;
    int pixels;           /* decoded so far */
} s_picture;

static void discard_picture(void)
{
    heap_caps_free(s_picture.runs);
    s_picture.runs = NULL;
}

/* Decodes one piece at base64 position `offset`; false when it is not base64 or holds a wrong number of pixels. */
static bool add_picture_runs(const char *data, int offset, int size)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const int pixels = s_picture.width * s_picture.height;
    uint8_t *out = &s_picture.runs[offset / 4 * 3];
    for (int i = 0; i < size; i += 4) {
        unsigned run = 0;
        for (int j = 0; j < 4; ++j) {
            const char *digit = strchr(alphabet, data[i + j]);
            if (!digit) return false;
            run = (run << 6) | (unsigned)(digit - alphabet);
        }
        const int length = (int)(run >> 16);
        *out++ = (uint8_t)length;
        *out++ = (uint8_t)(run >> 8);
        *out++ = (uint8_t)run;
        s_picture.pixels += length;
        if (!length || s_picture.pixels > pixels) return false;
    }
    s_picture.received += size;
    return s_picture.received < s_picture.chars || s_picture.pixels == pixels;
}

static bool read_t3_tile(const cJSON *json)
{
    const char *data = text_of(json, "d");
    const int size = (int)strlen(data);
    int offset, chars, width, height;
    if (size < 1 || size > PICTURE_PIECE_MAX || size % 4 ||
        !whole_number(field(json, "n"), 1, PICTURE_CHARS_MAX, &chars) || chars % 4 ||
        !whole_number(field(json, "i"), 0, chars - size, &offset) ||
        !whole_number(field(json, "w"), 256, 1024, &width) || !whole_number(field(json, "h"), 1, 4800, &height))
        return false;
    model_lock();
    bool ok = s_t3_open && !strcmp(text_of(json, "id"), s_t3_detail.id);
    if (ok && !offset) {
        discard_picture();
        s_picture.runs = heap_caps_malloc((size_t)(chars / 4 * 3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_picture.chars = chars;
        s_picture.width = width;
        s_picture.height = height;
        s_picture.received = s_picture.pixels = 0;
    }
    ok = ok && s_picture.runs && offset == s_picture.received && chars == s_picture.chars &&
         width == s_picture.width && height == s_picture.height;
    if (ok && !add_picture_runs(data, offset, size)) {
        discard_picture();
        ok = false;
    }
    model_unlock();
    return ok;
}

bool deck_model_t3_tile_from_json(const char *line) { return read_json(line, read_t3_tile); }

uint8_t *deck_model_t3_take_picture(const char *id, int width, int *height)
{
    uint8_t *runs = NULL;
    model_lock();
    if (s_picture.runs && s_picture.received == s_picture.chars && width == s_picture.width &&
        !strcmp(id, s_t3_detail.id)) {
        runs = s_picture.runs;
        s_picture.runs = NULL;
        *height = s_picture.height;
    }
    model_unlock();
    return runs;
}

static bool question_from_json(const cJSON *item, deck_t3_question_t *question)
{
    COPY_FIELD(question->header, item, "h");
    COPY_FIELD(question->text, item, "t");
    question->multi = is_one(item, "m");
    const cJSON *options = list_of(item, "o", DECK_T3_OPTIONS_MAX), *option;
    cJSON_ArrayForEach(option, options) {
        if (!cJSON_IsString(option)) return false;
        COPY_TEXT(question->options[question->option_count++], option->valuestring);
    }
    return question->option_count > 0;
}

static bool detail_from_json(const cJSON *json, deck_t3_detail_t *out)
{
    COPY_FIELD(out->id, json, "id");
    COPY_FIELD(out->name, json, "n");
    COPY_FIELD(out->project, json, "p");
    out->state = t3_state_of(json);
    const char *key = text_of(json, "k");
    if (strlen(key) == 8 && strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == 8)
        COPY_TEXT(out->request_key, key);
    const cJSON *questions = field(json, "q"), *replies = field(json, "r"), *item;
    if ((questions && !is_list(questions, DECK_T3_QUESTIONS_MAX)) || (replies && !is_list(replies, DECK_T3_REPLIES_MAX)))
        return false;
    cJSON_ArrayForEach(item, questions)
        if (!question_from_json(item, &out->questions[out->question_count++])) return false;
    cJSON_ArrayForEach(item, replies) {
        if (!cJSON_IsString(item)) return false;
        COPY_TEXT(out->replies[out->reply_count++], item->valuestring);
    }
    return true;
}

static bool read_t3_detail(const cJSON *json)
{
    if (!cJSON_IsObject(json) || !handle_is_safe(text_of(json, "id"))) return false;
    deck_t3_detail_t *parsed = calloc(1, sizeof(*parsed));
    const bool valid = parsed && detail_from_json(json, parsed);
    if (valid) {
        model_lock();
        discard_picture();
        s_t3_detail = *parsed;
        s_t3_open = true;
        ++s_t3_detail_version;
        model_unlock();
    }
    free(parsed);
    return valid;
}

bool deck_model_t3_detail_from_json(const char *json_text) { return read_json(json_text, read_t3_detail); }

bool deck_model_t3_detail(deck_t3_detail_t *out)
{
    model_lock();
    const bool open = s_t3_open;
    if (open && out) *out = s_t3_detail;
    model_unlock();
    return open;
}

uint32_t deck_model_t3_detail_version(void) { return LOCKED_GET(s_t3_detail_version); }

/* Its message as text: the pieces arrive in order (the host sends them in one go). */
static struct {
    char *text;
    size_t used;
    int next, pieces;
    bool done;
    char id[HANDLE_LENGTH + 1];
} s_message;

void deck_model_t3_detail_clear(void)
{
    model_lock();
    discard_picture();
    s_t3_open = false;
    s_message.done = false;
    s_message.pieces = 0;
    ++s_t3_detail_version;
    ++s_t3_text_version;
    model_unlock();
}

static bool read_t3_text(const cJSON *json)
{
    const cJSON *text = field(json, "t");
    const char *id = text_of(json, "id");
    int index, pieces;
    if (!piece_of(json, 64, &index, &pieces) || !cJSON_IsString(text) || !handle_is_safe(id)) return false;
    model_lock();
    if (!s_message.text) s_message.text = malloc(DECK_T3_TEXT_MAX);  /* over the internal-RAM limit: lands in PSRAM */
    if (!s_message.text) {
        model_unlock();
        return false;
    }
    if (index == 0) {  /* a new message starts: the UI stops reading the old one until this one is whole */
        s_message.done = false;
        s_message.used = 0;
        s_message.next = 0;
        s_message.pieces = pieces;
        COPY_TEXT(s_message.id, id);
    }
    const bool ok = index == s_message.next && pieces == s_message.pieces && !strcmp(id, s_message.id);
    if (ok) {
        const size_t length = fitting_length(text->valuestring, DECK_T3_TEXT_MAX - 1 - s_message.used);
        char *out = s_message.text + s_message.used;
        for (size_t i = 0; i < length; ++i) {  /* keep line breaks for the reader; other control characters go */
            const char c = text->valuestring[i];
            out[i] = (unsigned char)c < 0x20 && c != '\n' ? ' ' : c;
        }
        out[length] = '\0';
        s_message.used += length;
        if (++s_message.next == s_message.pieces) {
            s_message.done = true;
            ++s_t3_text_version;
        }
    }
    model_unlock();
    return ok;
}

bool deck_model_t3_text_from_json(const char *json_text) { return read_json(json_text, read_t3_text); }

int deck_model_t3_text(const char *id, char *out, size_t size, uint32_t *version)
{
    int length = -1;
    model_lock();
    if (version) *version = s_t3_text_version;
    if (out && size && id && s_message.done && s_t3_open && !strcmp(s_message.id, id)) {
        length = (int)(s_message.used < size - 1 ? s_message.used : size - 1);
        memcpy(out, s_message.text, (size_t)length);
        out[length] = '\0';
    }
    model_unlock();
    return length;
}
