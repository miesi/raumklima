// Table layout of the detail pages, see ui_table.h and docs/plan.md.
#include "ui_table.h"

#include <stdio.h>
#include <string.h>

static void split_row(const char *p, size_t n, ui_row_t *r)
{
    memset(r, 0, sizeof(*r));
    const char *t1 = memchr(p, '\t', n);
    if (!t1) {
        r->kind = UI_ROW_SPAN;
        r->text = p;
        r->text_len = n;
        return;
    }
    r->name = p;
    r->name_len = (size_t)(t1 - p);
    const char *v = t1 + 1;
    size_t vn = n - r->name_len - 1;
    const char *t2 = memchr(v, '\t', vn);
    if (!t2) {
        r->kind = UI_ROW_STRING;
        r->text = v;
        r->text_len = vn;
        return;
    }
    r->kind = UI_ROW_VALUE;
    size_t numn = (size_t)(t2 - v);
    const char *dot = memchr(v, '.', numn);
    r->num = v;
    r->num_len = dot ? (size_t)(dot - v) : numn;
    r->frac = v + r->num_len;
    r->frac_len = numn - r->num_len;
    r->text = t2 + 1;
    r->text_len = vn - numn - 1;
}

int ui_table_layout(const char *text, size_t len, ui_row_t *rows, int max, ui_width_fn width, void *ctx)
{
    int n = 0;
    size_t i = 0;
    while (i < len && n < max) {
        const char *nl = memchr(text + i, '\n', len - i);
        size_t ln = nl ? (size_t)(nl - (text + i)) : len - i;
        split_row(text + i, ln, &rows[n++]);
        i += ln + (nl ? 1 : 0);
    }
    if (i < len && n == max) {
        // more lines than rows: the last row tells it
        memset(&rows[max - 1], 0, sizeof(rows[0]));
        rows[max - 1].kind = UI_ROW_SPAN;
        rows[max - 1].text = "...";
        rows[max - 1].text_len = 3;
    }

    int name_w = -1, num_w = 0;
    for (int k = 0; k < n; k++) {
        if (rows[k].kind == UI_ROW_SPAN) {
            continue;
        }
        int w = width(rows[k].name, rows[k].name_len, ctx);
        name_w = w > name_w ? w : name_w;
        if (rows[k].kind == UI_ROW_VALUE) {
            w = width(rows[k].num, rows[k].num_len, ctx);
            num_w = w > num_w ? w : num_w;
        }
    }
    int x_cells = name_w < 0 ? 0 : name_w + UI_TABLE_GAP;
    int x_dec = x_cells + num_w;
    for (int k = 0; k < n; k++) {
        if (rows[k].kind == UI_ROW_VALUE) {
            rows[k].x_num = x_dec - width(rows[k].num, rows[k].num_len, ctx);
            rows[k].x_val = x_dec;
        } else if (rows[k].kind == UI_ROW_STRING) {
            rows[k].x_val = x_cells;
        }
    }
    return n;
}

int ui_table_columns(const char *text, size_t len, int rows, ui_col_t *cols, int max)
{
    int n = 0, cur_rows = 0;
    size_t start = 0, end = 0, i = 0;
    while (i < len) {
        if (text[i] == '\f') {
            if (cur_rows > 0) {
                cols[n++] = (ui_col_t){text + start, end - start, false};
                cur_rows = 0;
            }
            i++;
            continue;
        }
        size_t e = i;
        while (e < len && text[e] != '\n' && text[e] != '\f') {
            e++;
        }
        if (cur_rows == rows) {
            cols[n++] = (ui_col_t){text + start, end - start, false};
            cur_rows = 0;
        }
        if (cur_rows == 0) {
            if (n == max) {
                if (n > 0) {
                    cols[n - 1].more = true;
                }
                return n;
            }
            start = i;
        }
        cur_rows++;
        end = e;
        i = e < len && text[e] == '\n' ? e + 1 : e;
    }
    if (cur_rows > 0) {
        cols[n++] = (ui_col_t){text + start, end - start, false};
    }
    return n;
}

typedef struct {
    const char *suffix;
    const char *unit;
    int decimals;
    float scale;
} unit_t;

static const unit_t k_units[] = {
    {"c", "\xc2\xb0" "C", 2, 1.0f},
    {"pct", "%", 1, 1.0f},
    {"hpa", "hPa", 1, 1.0f},
    {"ppm", "ppm", 0, 1.0f},
    {"ppb", "ppb", 0, 1.0f},
    {"v", "V", 2, 1.0f},
    {"ohm", "kOhm", 1, 0.001f},
    {"lx", "lx", 0, 1.0f},
    {"s", "s", 0, 1.0f},
    {"ms", "ms", 0, 1.0f},
};

bool ui_metric_format(const char *quantity, float value, bool state, char *name, size_t name_size, char *num,
                      size_t num_size, const char **unit)
{
    const unit_t *u = NULL;
    size_t qn = strlen(quantity);
    const char *us = strrchr(quantity, '_');
    if (us) {
        for (size_t i = 0; i < sizeof(k_units) / sizeof(k_units[0]); i++) {
            if (strcmp(us + 1, k_units[i].suffix) == 0) {
                u = &k_units[i];
                qn = (size_t)(us - quantity);
                break;
            }
        }
    }
    snprintf(name, name_size, "%.*s", (int)qn, quantity);
    for (char *c = name; *c; c++) {
        if (*c == '_' || *c == '.') {
            *c = ' ';
        }
    }
    if (u) {
        snprintf(num, num_size, "%.*f", u->decimals, (double)(value * u->scale));
        *unit = u->unit;
        return true;
    }
    snprintf(num, num_size, "%.*f", state ? 0 : 2, (double)value);
    *unit = "";
    return !state;
}
