/* Part of deck_model.c: the layout the host pushes, {"grid":[cols,rows],"buttons":[...]}. */

static bool grid_from_json(const cJSON *json, deck_grid_t *out)
{
    int cols, rows;
    if (!cJSON_IsArray(json) || cJSON_GetArraySize(json) != 2 ||
        !whole_number(cJSON_GetArrayItem(json, 0), 1, DECK_GRID_MAX_COLS, &cols) ||
        !whole_number(cJSON_GetArrayItem(json, 1), 1, DECK_GRID_MAX_ROWS, &rows))
        return false;
    *out = (deck_grid_t){(uint8_t)cols, (uint8_t)rows};
    return deck_grid_valid(*out);
}

static bool gauge_from_json(const cJSON *gauge, deck_button_t *out)
{
    if (!cJSON_IsObject(gauge)) return true;
    if (!cJSON_IsNumber(field(gauge, "p")) || !cJSON_IsString(field(gauge, "t"))) return false;
    out->has_gauge = true;
    out->gauge_percent = percent_of(gauge, "p");
    COPY_FIELD(out->gauge_text, gauge, "t");
    snprintf(out->gauge_badge, sizeof(out->gauge_badge), "%s", text_of(gauge, "b"));
    return true;
}

static bool title_from_json(const cJSON *title, deck_button_t *out)
{
    static const char *const positions[] = {"bottom", "top", "middle", "hidden"};  /* title_position */
    const cJSON *size = field(title, "size"), *position = field(title, "position");
    out->title_bold = is_true(title, "bold");
    if (cJSON_IsNumber(size)) {
        const int px = size->valueint;
        if (px != 16 && px != 20 && px != 24 && px != 28) return false;
        out->title_size = (uint8_t)px;
    }
    if (cJSON_IsString(position)) {
        const int found = INDEX_OF(position->valuestring, positions);
        if (found < 0) return false;
        out->title_position = (uint8_t)found;
    }
    return true;
}

/* A color that replaces a default: `bit` in the style says it is there. */
static bool style_from_json(const cJSON *item, const char *key, uint8_t bit, uint32_t *color, uint8_t *style)
{
    if (field(item, key)) *style |= bit;
    return color_of(item, key, color);
}

static bool button_from_json(const cJSON *item, int slots, deck_button_t *out)
{
    memset(out, 0, sizeof(*out));
    const char *label = text_of(item, "label"), *icon = text_of(item, "icon");
    if (!whole_number(field(item, "id"), 1, slots, &out->id) || !label[0]) return false;
    COPY_TEXT(out->label, label);
    snprintf(out->icon, sizeof(out->icon), "%s", icon[0] ? icon : "ok");
    out->color = COLOR_GREEN;
    out->span = 1;
    const cJSON *span = field(item, "span");
    if (span) {
        if (!cJSON_IsNumber(span) || span->valuedouble < 1 || span->valuedouble > 3) return false;
        out->span = (uint8_t)span->valueint;
    }
    COPY_FIELD(out->sub, item, "sub");
    out->has_progress = cJSON_IsNumber(field(item, "progress"));
    out->progress = percent_of(item, "progress");
    out->ring = is_true(item, "ring");
    out->has_hold = is_true(item, "hold");
    out->has_double = is_true(item, "double");
    out->confirm = is_true_or_one(item, "cf");
    out->live = is_true_or_one(item, "live");
    return color_of(item, "color", &out->color) &&
           style_from_json(item, "bg", DECK_STYLE_BG, &out->bg, &out->style) &&
           style_from_json(item, "text_color", DECK_STYLE_TEXT, &out->text, &out->style) &&
           style_from_json(item, "border", DECK_STYLE_BORDER, &out->border, &out->style) &&
           gauge_from_json(field(item, "gauge"), out) && title_from_json(field(item, "title"), out);
}

static deck_layout_result_t layout_from_json(const cJSON *json, const deck_grid_t *want, deck_button_t *out, int max_out,
                                             int *count, deck_grid_t *grid_out)
{
    const cJSON *buttons = field(json, "buttons"), *grid_json = field(json, "grid");
    deck_grid_t grid = GRID_DEFAULT;
    if (!cJSON_IsArray(buttons) || (grid_json && !grid_from_json(grid_json, &grid))) return DECK_LAYOUT_INVALID;
    if (want && !deck_grid_equal(*want, grid)) {
        if (grid_out) *grid_out = grid;
        return DECK_LAYOUT_OTHER_GRID;
    }
    const int slots = grid.cols * grid.rows;
    if (!is_list(buttons, max_out < slots ? max_out : slots)) return DECK_LAYOUT_INVALID;
    int parsed = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, buttons) {
        if (!button_from_json(item, slots, &out[parsed])) return DECK_LAYOUT_INVALID;
        for (int previous = 0; previous < parsed; ++previous)
            if (out[previous].id == out[parsed].id) return DECK_LAYOUT_INVALID;
        ++parsed;
    }
    *count = parsed;
    if (grid_out) *grid_out = grid;
    return DECK_LAYOUT_OK;
}

deck_layout_result_t deck_model_layout_from_json(const char *json_text, const deck_grid_t *want, deck_button_t *out,
                                                 int max_out, int *count, deck_grid_t *grid_out)
{
    if (!out || max_out <= 0 || !count) return DECK_LAYOUT_INVALID;
    cJSON *json = cJSON_Parse(json_text);
    const deck_layout_result_t result = layout_from_json(json, want, out, max_out, count, grid_out);
    cJSON_Delete(json);
    return result;
}

bool deck_model_buttons_from_json(const char *json_text, deck_button_t *out, int max_out, int *count)
{
    const deck_grid_t grid = deck_model_grid();
    return deck_model_layout_from_json(json_text, &grid, out, max_out, count, NULL) == DECK_LAYOUT_OK;
}
