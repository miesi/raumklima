// Table layout of the detail pages (docs/plan.md, "Detail pages as tables"). Plain C without
// LVGL: the caller gives a function that measures the text width in pixels.
//
// Text of one table column: one line is one row, '\t' separates the cells.
//   "name\tnumber\tunit"  measured value, aligned at the decimal point
//   "name\ttext"          string, aligned left
//   "text"                text across the full table column
#pragma once

#include <stdbool.h>
#include <stddef.h>

#define UI_TABLE_ROWS 10   // rows in one table column
#define UI_TABLE_GAP 12    // pixels between the name and the value cells

typedef int (*ui_width_fn)(const char *s, size_t n, void *ctx);

typedef enum { UI_ROW_SPAN, UI_ROW_STRING, UI_ROW_VALUE } ui_row_kind_t;

typedef struct {
    ui_row_kind_t kind;
    const char *name;   // all cells point into the text, not terminated
    size_t name_len;
    const char *num;    // UI_ROW_VALUE: number up to the decimal point
    size_t num_len;
    const char *frac;   // UI_ROW_VALUE: decimal point and decimals, can be empty
    size_t frac_len;
    const char *text;   // unit (UI_ROW_VALUE), string (UI_ROW_STRING) or the full line (UI_ROW_SPAN)
    size_t text_len;
    int x_num;          // UI_ROW_VALUE: x of the number, relative to the table column
    int x_val;          // x of frac + unit, of the string or of the full line
} ui_row_t;

// Splits text[0..len) into rows and sets the positions. Returns the number of rows (at most
// max). If the text has more lines, the last row is the span "...".
int ui_table_layout(const char *text, size_t len, ui_row_t *rows, int max, ui_width_fn width, void *ctx);

// Sub-pages (docs/plan.md "Sub-pages"): the text of a page flows into table columns of at most
// `rows` rows. A line ends at '\n' or '\f'; '\f' also ends the table column, but never makes an
// empty one. Two table columns are one sub-page.
#define UI_TABLE_COLS_MAX 8   // 4 sub-pages

typedef struct {
    const char *text;   // into the text, not terminated; no '\f' in it
    size_t len;
    bool more;          // the text has more rows than the max table columns can show
} ui_col_t;

// Returns the number of table columns (at most max).
int ui_table_columns(const char *text, size_t len, int rows, ui_col_t *cols, int max);

// Name, number and unit of a metric. quantity = key without "<instance>.", for example
// "temperature_c" or "ow1.temperature_c". state = state value. Returns false for a state
// without a unit (counter, accuracy): show it as a string, not as a measured value.
bool ui_metric_format(const char *quantity, float value, bool state, char *name, size_t name_size, char *num,
                      size_t num_size, const char **unit);
