/* Part of deck_model.c: the to-do screen (host/todo_service.py). */

#define TODO_PIECES_MAX 16

typedef struct {
    uint32_t seq;
    char kind;    /* 'd' done, 'u' not done, 'c' clear the done ones */
    char id[HANDLE_LENGTH + 1];
} todo_op_t;
EXT_RAM_BSS_ATTR static deck_todo_t s_todo[DECK_TODO_MAX];
EXT_RAM_BSS_ATTR static deck_todo_t s_todo_stage[DECK_TODO_MAX];  /* the pieces of the next list as they arrive */
EXT_RAM_BSS_ATTR static deck_todo_t s_todo_scratch[DECK_TODO_MAX];  /* used only under the lock */
static int s_todo_count, s_todo_stage_count, s_todo_stage_next = -1, s_todo_stage_pieces;
static todo_op_t s_todo_ops[DECK_TODO_OPS_MAX];
static int s_todo_op_count;
static uint32_t s_todo_seq;       /* the last op's number; kept in the file, so numbers only grow */
static uint32_t s_todo_sent;      /* ops up to this number went to the PC since it last said what it has */
static uint32_t s_todo_version = 1;
static char s_todo_problem[96], s_todo_synced[8];
static bool s_todo_auth;

static int32_t todo_due_of(const cJSON *item)
{
    const cJSON *value = field(item, "d");
    if (!cJSON_IsNumber(value) || value->valuedouble < 19700101 || value->valuedouble > 99991231) return 0;
    const int32_t due = (int32_t)value->valuedouble;
    const int day = due % 100, month = due / 100 % 100;
    return month >= 1 && month <= 12 && day >= 1 && day <= 31 ? due : 0;
}

/* Items of a list or of the saved file into `out`; -1 when one is not an item. */
static int todo_items_of(const cJSON *json, deck_todo_t *out, int room)
{
    const cJSON *list = list_of(json, "items", room), *item;
    if (!list) return -1;
    int count = 0;
    cJSON_ArrayForEach(item, list) {
        if (!handle_is_safe(text_of(item, "id"))) return -1;
        deck_todo_t *todo = &out[count++];
        memset(todo, 0, sizeof(*todo));
        COPY_FIELD(todo->id, item, "id");
        COPY_FIELD(todo->title, item, "t");
        todo->due = todo_due_of(item);
        todo->important = is_true_or_one(item, "s");
        todo->done = is_true_or_one(item, "x");
    }
    return count;
}

/* What the PC says beside the list. Ops up to its "ack" reached Google: they go. The rest are sent again, from the
 * first. */
static void todo_take_status(const cJSON *json)
{
    const cJSON *ack = field(json, "ack");
    const uint32_t seen = ack && ack->valuedouble > 0 ? (uint32_t)ack->valuedouble : 0;
    int kept = 0;
    for (int i = 0; i < s_todo_op_count; ++i)
        if (s_todo_ops[i].seq > seen) s_todo_ops[kept++] = s_todo_ops[i];
    s_todo_op_count = kept;
    s_todo_sent = seen;
    COPY_FIELD(s_todo_problem, json, "e");
    s_todo_auth = is_true_or_one(json, "auth");
    ++s_todo_version;
}

/* Called with the lock held. */
static bool todo_take_piece(const cJSON *json)
{
    const cJSON *ack = field(json, "ack");
    int index, pieces;
    if (!piece_of(json, TODO_PIECES_MAX, &index, &pieces) || (ack && !cJSON_IsNumber(ack))) return false;
    if (is_true_or_one(json, "keep") && pieces == 1) {
        /* The PC has no list from Google (no sign-in, or Google unreachable): the panel keeps its own, and hears why. */
        todo_take_status(json);
        return true;
    }
    if (index == 0) {
        s_todo_stage_count = 0;
        s_todo_stage_pieces = pieces;
        s_todo_stage_next = 0;
    }
    if (index != s_todo_stage_next || pieces != s_todo_stage_pieces) return false;
    const int got = todo_items_of(json, &s_todo_stage[s_todo_stage_count], DECK_TODO_MAX - s_todo_stage_count);
    if (got < 0) return false;
    s_todo_stage_count += got;
    if (++s_todo_stage_next == s_todo_stage_pieces) {
        memcpy(s_todo, s_todo_stage, sizeof(deck_todo_t) * (size_t)s_todo_stage_count);
        s_todo_count = s_todo_stage_count;
        s_todo_stage_next = -1;
        COPY_FIELD(s_todo_synced, json, "at");
        todo_take_status(json);
    }
    return true;
}

static bool read_todo(const cJSON *json)
{
    model_lock();
    const bool ok = todo_take_piece(json);
    if (!ok) s_todo_stage_next = -1;  /* a piece was lost or wrong: the whole list waits for the PC's next one */
    model_unlock();
    return ok;
}

bool deck_model_todo_from_json(const char *json_text) { return read_json(json_text, read_todo); }

/* The next tick the PC has not seen, as a line for it. Called with the lock held. */
static bool todo_next_resend(char *out, size_t size)
{
    for (int i = 0; i < s_todo_op_count; ++i) {
        const todo_op_t *op = &s_todo_ops[i];
        const unsigned long seq = op->seq;
        if (seq <= s_todo_sent) continue;
        s_todo_sent = op->seq;
        if (op->kind == 'c') snprintf(out, size, "{\"type\":\"todo\",\"do\":\"clear\",\"n\":%lu}", seq);
        else snprintf(out, size, "{\"type\":\"todo\",\"do\":\"%s\",\"id\":\"%s\",\"n\":%lu}",
                      op->kind == 'd' ? "done" : "undo", op->id, seq);
        return true;
    }
    return false;
}

/* The PC's list with the waiting ops applied in order. Called with the lock held. */
static int todo_shown(deck_todo_t *out, int max_out)
{
    int count = s_todo_count < max_out ? s_todo_count : max_out;
    memcpy(out, s_todo, sizeof(deck_todo_t) * (size_t)count);
    for (int k = 0; k < s_todo_op_count; ++k) {
        const todo_op_t *op = &s_todo_ops[k];
        if (op->kind == 'c') {
            int kept = 0;
            for (int i = 0; i < count; ++i)
                if (!out[i].done) out[kept++] = out[i];
            count = kept;
            continue;
        }
        for (int i = 0; i < count; ++i)
            if (!strcmp(out[i].id, op->id)) {
                out[i].done = op->kind == 'd';
                out[i].waiting = true;
            }
    }
    return count;
}

int deck_model_todo(deck_todo_t *out, int max_out)
{
    if (!out || max_out <= 0) return 0;
    model_lock();
    const int count = todo_shown(out, max_out);
    model_unlock();
    return count;
}

void deck_model_todo_status(char *problem, size_t problem_size, bool *needs_sign_in, char *synced, size_t synced_size)
{
    model_lock();
    copy_text(problem, problem_size, s_todo_problem);
    copy_text(synced, synced_size, s_todo_synced);
    if (needs_sign_in) *needs_sign_in = s_todo_auth;
    model_unlock();
}

int deck_model_todo_waiting(void) { return LOCKED_GET(s_todo_op_count); }
uint32_t deck_model_todo_version(void) { return LOCKED_GET(s_todo_version); }

/* Called with the lock held; false when the log is full. An op for the same item since the last clear is replaced: only
 * where it ends up matters. */
static bool todo_add_op(char kind, const char *id)
{
    for (int i = s_todo_op_count - 1; kind != 'c' && i >= 0 && s_todo_ops[i].kind != 'c'; --i) {
        if (strcmp(s_todo_ops[i].id, id)) continue;
        memmove(&s_todo_ops[i], &s_todo_ops[i + 1], sizeof(todo_op_t) * (size_t)(s_todo_op_count - i - 1));
        --s_todo_op_count;
        break;
    }
    if (s_todo_op_count == DECK_TODO_OPS_MAX) return false;
    todo_op_t *op = &s_todo_ops[s_todo_op_count++];
    *op = (todo_op_t){.seq = ++s_todo_seq, .kind = kind};
    COPY_TEXT(op->id, id);
    ++s_todo_version;
    return true;
}

bool deck_model_todo_toggle(const char *id)
{
    if (!id || !handle_is_safe(id)) return false;
    model_lock();
    const int count = todo_shown(s_todo_scratch, DECK_TODO_MAX);
    int i = 0;
    while (i < count && strcmp(s_todo_scratch[i].id, id)) ++i;
    const bool ok = i < count && todo_add_op(s_todo_scratch[i].done ? 'u' : 'd', id);
    model_unlock();
    return ok;
}

bool deck_model_todo_clear_done(void)
{
    model_lock();
    const int count = todo_shown(s_todo_scratch, DECK_TODO_MAX);
    bool any = false;
    for (int i = 0; i < count; ++i) any = any || s_todo_scratch[i].done;
    const bool ok = any && todo_add_op('c', "");
    model_unlock();
    return ok;
}

char *deck_model_todo_save_json(uint32_t *version)
{
    cJSON *json = cJSON_CreateObject();
    if (!json) return NULL;
    model_lock();
    if (version) *version = s_todo_version;
    cJSON *items = cJSON_AddArrayToObject(json, "items");
    for (int i = 0; i < s_todo_count; ++i) {
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", s_todo[i].id);
        cJSON_AddStringToObject(item, "t", s_todo[i].title);
        if (s_todo[i].due) cJSON_AddNumberToObject(item, "d", s_todo[i].due);
        if (s_todo[i].important) cJSON_AddNumberToObject(item, "s", 1);
        if (s_todo[i].done) cJSON_AddNumberToObject(item, "x", 1);
        cJSON_AddItemToArray(items, item);
    }
    cJSON *ops = cJSON_AddArrayToObject(json, "ops");
    for (int i = 0; i < s_todo_op_count; ++i) {
        cJSON *op = cJSON_CreateObject();
        cJSON_AddNumberToObject(op, "n", s_todo_ops[i].seq);
        const char kind[2] = {s_todo_ops[i].kind, 0};
        cJSON_AddStringToObject(op, "do", kind);
        if (s_todo_ops[i].kind != 'c') cJSON_AddStringToObject(op, "id", s_todo_ops[i].id);
        cJSON_AddItemToArray(ops, op);
    }
    cJSON_AddNumberToObject(json, "seq", s_todo_seq);
    cJSON_AddStringToObject(json, "at", s_todo_synced);
    model_unlock();
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    return text;
}

static bool todo_op_from_json(const cJSON *item, double last_seq, todo_op_t *out)
{
    const cJSON *seq = field(item, "n");
    const char *kind = text_of(item, "do"), *id = text_of(item, "id");
    if (!cJSON_IsNumber(seq) || seq->valuedouble < 1 || seq->valuedouble > last_seq || strlen(kind) != 1 ||
        !strchr("cdu", kind[0]) || (kind[0] != 'c' && !handle_is_safe(id)))
        return false;
    *out = (todo_op_t){.seq = (uint32_t)seq->valuedouble, .kind = kind[0]};
    if (kind[0] != 'c') COPY_TEXT(out->id, id);
    return true;
}

/* Called with the lock held. */
static bool todo_take_saved(const cJSON *json)
{
    const int count = todo_items_of(json, s_todo_scratch, DECK_TODO_MAX);
    const cJSON *ops = list_of(json, "ops", DECK_TODO_OPS_MAX), *seq = field(json, "seq"), *item;
    if (count < 0 || !ops || !cJSON_IsNumber(seq) || seq->valuedouble < 0) return false;
    todo_op_t parsed[DECK_TODO_OPS_MAX];
    int op_count = 0;
    cJSON_ArrayForEach(item, ops)
        if (!todo_op_from_json(item, seq->valuedouble, &parsed[op_count++])) return false;
    memcpy(s_todo, s_todo_scratch, sizeof(deck_todo_t) * (size_t)count);
    s_todo_count = count;
    memcpy(s_todo_ops, parsed, sizeof(todo_op_t) * (size_t)op_count);
    s_todo_op_count = op_count;
    s_todo_seq = (uint32_t)seq->valuedouble;
    s_todo_sent = 0;
    COPY_FIELD(s_todo_synced, json, "at");
    ++s_todo_version;
    return true;
}

static bool read_saved_todo(const cJSON *json)
{
    model_lock();
    const bool ok = todo_take_saved(json);
    model_unlock();
    return ok;
}

bool deck_model_todo_restore(const char *json_text) { return read_json(json_text, read_saved_todo); }
