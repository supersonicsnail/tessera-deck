/* Part of deck_model.c: lines waiting to go to the host, and the host's short messages for the panel. */

#define DECK_LINE_QUEUE 8
#define DECK_LINE_MAX 96
static char s_lines[DECK_LINE_QUEUE][DECK_LINE_MAX];
static queue_t s_line_queue;  /* when full the oldest goes: the newest touch matters most */

void deck_model_queue_line(const char *line)
{
    if (!line || strlen(line) >= DECK_LINE_MAX) return;
    LOCKED(strcpy(s_lines[queue_push(&s_line_queue, DECK_LINE_QUEUE)], line));
}

bool deck_model_take_line(char *out, size_t size)
{
    if (!out || size < DECK_LINE_MAX) return false;
    bool found = true;
    model_lock();
    /* To-do ticks the PC has not seen go out one at a time behind the touches, so a long list of them made
     * while the PC was off never pushes a touch out of the queue. */
    if (s_line_queue.count) strcpy(out, s_lines[queue_pop(&s_line_queue, DECK_LINE_QUEUE)]);
    else found = todo_next_resend(out, size);
    model_unlock();
    return found;
}

/* Bursts can arrive between display ticks. Keep the most recent history window. */
typedef struct {
    char text[DECK_NOTICE_MAX + 1];
    int level, seconds;
} notice_t;
EXT_RAM_BSS_ATTR static notice_t s_notices[DECK_NOTICE_HISTORY];
static queue_t s_notice_queue;

bool deck_model_notice_from_line(const char *args)
{
    static const char *const levels[] = {"info", "ok", "warn", "error"};  /* deck_notice_level_t */
    char name[6];  /* the longest level and its end */
    const size_t name_length = args ? strcspn(args, " ") : 0;
    if (!name_length || name_length >= sizeof(name) || args[name_length] != ' ') return false;
    memcpy(name, args, name_length);
    name[name_length] = '\0';
    const int level = INDEX_OF(name, levels);
    const char *at = args + name_length + 1;
    int seconds = 0;
    for (; *at >= '0' && *at <= '9' && seconds <= DECK_NOTICE_SECONDS_MAX; ++at) seconds = seconds * 10 + (*at - '0');
    if (level < 0 || *at != ' ' || seconds < 1 || seconds > DECK_NOTICE_SECONDS_MAX || !at[1]) return false;
    model_lock();
    notice_t *notice = &s_notices[queue_push(&s_notice_queue, DECK_NOTICE_HISTORY)];
    COPY_TEXT(notice->text, at + 1);
    notice->level = level;
    notice->seconds = seconds;
    model_unlock();
    return true;
}

bool deck_model_take_notice(char *text, size_t size, int *level, int *seconds)
{
    if (!text || !size) return false;
    model_lock();
    const bool fresh = s_notice_queue.count > 0;
    if (fresh) {
        const notice_t *notice = &s_notices[queue_pop(&s_notice_queue, DECK_NOTICE_HISTORY)];
        copy_text(text, size, notice->text);
        if (level) *level = notice->level;
        if (seconds) *seconds = notice->seconds;
    }
    model_unlock();
    return fresh;
}
