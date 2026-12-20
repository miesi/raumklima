// Host test of ui_table.c: rows, positions, metric units. Run: tools/test_host.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_table.h"

static int s_fail;

#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
            s_fail++;                                                  \
        }                                                              \
    } while (0)

// test font: each byte is 10 px wide
static int width(const char *s, size_t n, void *ctx)
{
    (void)s;
    (void)ctx;
    return (int)n * 10;
}

static int eq(const char *p, size_t n, const char *s)
{
    return n == strlen(s) && memcmp(p, s, n) == 0;
}

static void test_kinds(void)
{
    const char *t = "Temperature\t23.45\t\xc2\xb0" "C\nMAC\taa:bb\nexplanation text\nCO2\t1884\tppm (estimate)\n";
    ui_row_t r[UI_TABLE_ROWS];
    int n = ui_table_layout(t, strlen(t), r, UI_TABLE_ROWS, width, NULL);
    CHECK(n == 4);
    CHECK(r[0].kind == UI_ROW_VALUE);
    CHECK(eq(r[0].name, r[0].name_len, "Temperature"));
    CHECK(eq(r[0].num, r[0].num_len, "23"));
    CHECK(eq(r[0].frac, r[0].frac_len, ".45"));
    CHECK(eq(r[0].text, r[0].text_len, "\xc2\xb0" "C"));
    CHECK(r[1].kind == UI_ROW_STRING);
    CHECK(eq(r[1].text, r[1].text_len, "aa:bb"));
    CHECK(r[2].kind == UI_ROW_SPAN);
    CHECK(eq(r[2].text, r[2].text_len, "explanation text"));
    CHECK(r[2].x_val == 0);
    CHECK(r[3].kind == UI_ROW_VALUE);
    CHECK(eq(r[3].num, r[3].num_len, "1884"));
    CHECK(r[3].frac_len == 0);
    CHECK(eq(r[3].text, r[3].text_len, "ppm (estimate)"));
}

static void test_positions(void)
{
    // names 3 and 11 bytes: value cells at 110 + 12 = 122; widest number "1884" (40 px):
    // decimal point at 162
    const char *t = "CO2\t1884\tppm\nTemperature\t-0.50\tC\nState\tok";
    ui_row_t r[UI_TABLE_ROWS];
    int n = ui_table_layout(t, strlen(t), r, UI_TABLE_ROWS, width, NULL);
    CHECK(n == 3);
    CHECK(r[0].x_num == 122);
    CHECK(r[0].x_val == 162);
    CHECK(r[1].x_num == 162 - 20);   // "-0"
    CHECK(r[1].x_val == 162);
    CHECK(r[2].x_val == 122);        // string: left at the value cells
}

static void test_no_values(void)
{
    // only strings: no number column
    const char *t = "A\tx\nLonger\ty";
    ui_row_t r[UI_TABLE_ROWS];
    int n = ui_table_layout(t, strlen(t), r, UI_TABLE_ROWS, width, NULL);
    CHECK(n == 2);
    CHECK(r[0].x_val == 60 + UI_TABLE_GAP);
    CHECK(r[1].x_val == 60 + UI_TABLE_GAP);
}

static void test_empty_lines(void)
{
    const char *t = "A\tx\n\nB\ty\n";
    ui_row_t r[UI_TABLE_ROWS];
    int n = ui_table_layout(t, strlen(t), r, UI_TABLE_ROWS, width, NULL);
    CHECK(n == 3);   // the empty line is a row, the last '\n' is not
    CHECK(r[1].kind == UI_ROW_SPAN && r[1].text_len == 0);
    CHECK(ui_table_layout("", 0, r, UI_TABLE_ROWS, width, NULL) == 0);
}

static void test_overflow(void)
{
    char t[256] = "";
    for (int i = 0; i < 12; i++) {
        snprintf(t + strlen(t), sizeof(t) - strlen(t), "R%d\t%d\n", i, i);
    }
    ui_row_t r[UI_TABLE_ROWS];
    int n = ui_table_layout(t, strlen(t), r, UI_TABLE_ROWS, width, NULL);
    CHECK(n == UI_TABLE_ROWS);
    CHECK(r[8].kind == UI_ROW_STRING && eq(r[8].name, r[8].name_len, "R8"));
    CHECK(r[9].kind == UI_ROW_SPAN && eq(r[9].text, r[9].text_len, "..."));
    // exactly 10 lines: no "..."
    t[0] = '\0';
    for (int i = 0; i < 10; i++) {
        snprintf(t + strlen(t), sizeof(t) - strlen(t), "R%d\t%d\n", i, i);
    }
    n = ui_table_layout(t, strlen(t), r, UI_TABLE_ROWS, width, NULL);
    CHECK(n == UI_TABLE_ROWS);
    CHECK(r[9].kind == UI_ROW_STRING);
}

// sub-pages (docs/plan.md "Sub-pages"): text flows into table columns of `rows` rows
static void test_columns(void)
{
    ui_col_t c[UI_TABLE_COLS_MAX];
    const char *t = "a\nb\fc";
    int n = ui_table_columns(t, strlen(t), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 2 && eq(c[0].text, c[0].len, "a\nb") && eq(c[1].text, c[1].len, "c") && !c[1].more);
    // a line ends at \n or \f; a trailing \n gives no row
    t = "a\fb\n";
    n = ui_table_columns(t, strlen(t), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 2 && eq(c[0].text, c[0].len, "a") && eq(c[1].text, c[1].len, "b"));
    // \f at the start of an empty column does nothing
    t = "\f\fa";
    n = ui_table_columns(t, strlen(t), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 1 && eq(c[0].text, c[0].len, "a"));
    // empty lines in the text are rows
    t = "a\n\nb";
    n = ui_table_columns(t, strlen(t), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 1 && c[0].len == 4);
    CHECK(ui_table_columns("", 0, UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX) == 0);

    // 12 lines: 10 + 2
    char b[2048] = "";
    for (int i = 0; i < 12; i++) {
        snprintf(b + strlen(b), sizeof(b) - strlen(b), "R%d\t%d\n", i, i);
    }
    n = ui_table_columns(b, strlen(b), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 2 && eq(c[1].text, c[1].len, "R10\t10\nR11\t11"));
    ui_row_t r[UI_TABLE_ROWS];
    CHECK(ui_table_layout(c[0].text, c[0].len, r, UI_TABLE_ROWS, width, NULL) == UI_TABLE_ROWS &&
          r[9].kind == UI_ROW_STRING);
    // exactly 10 lines, then \f: the \f does not make an empty column
    b[0] = '\0';
    for (int i = 0; i < 10; i++) {
        snprintf(b + strlen(b), sizeof(b) - strlen(b), "R%d\t%d\n", i, i);
    }
    strcat(b, "\fstate\tok");
    n = ui_table_columns(b, strlen(b), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 2 && eq(c[1].text, c[1].len, "state\tok"));
    // 13 metrics, \f, 14 state rows: metrics in columns 0 and 1, state in columns 2 and 3
    b[0] = '\0';
    for (int i = 0; i < 13; i++) {
        snprintf(b + strlen(b), sizeof(b) - strlen(b), "M%d\t%d\n", i, i);
    }
    strcat(b, "\f");
    for (int i = 0; i < 14; i++) {
        snprintf(b + strlen(b), sizeof(b) - strlen(b), "S%d\tx\n", i);
    }
    n = ui_table_columns(b, strlen(b), UI_TABLE_ROWS, c, UI_TABLE_COLS_MAX);
    CHECK(n == 4 && eq(c[1].text, 3, "M10") && eq(c[2].text, 2, "S0") && eq(c[3].text, 3, "S10"));
    // more rows than max columns: the last column is full and has "more"
    b[0] = '\0';
    for (int i = 0; i < 25; i++) {
        snprintf(b + strlen(b), sizeof(b) - strlen(b), "R%d\n", i);
    }
    n = ui_table_columns(b, strlen(b), UI_TABLE_ROWS, c, 2);
    CHECK(n == 2 && c[1].more && !c[0].more && eq(c[1].text, 3, "R10"));
    n = ui_table_columns(b, strlen(b), UI_TABLE_ROWS, c, 3);
    CHECK(n == 3 && !c[2].more);
}

static void metric(const char *q, float v, int state, const char *name, const char *num, const char *unit)
{
    char n[40], d[24];
    const char *u = NULL;
    bool value = ui_metric_format(q, v, state, n, sizeof(n), d, sizeof(d), &u);
    // only a state without a unit is a string
    if (strcmp(n, name) || strcmp(d, num) || strcmp(u, unit) || value != !(state && !unit[0])) {
        printf("FAIL metric %s: got \"%s\" \"%s\" \"%s\"\n", q, n, d, u);
        s_fail++;
    }
}

static void test_metrics(void)
{
    metric("temperature_c", 23.456f, 0, "temperature", "23.46", "\xc2\xb0" "C");
    metric("ow1.temperature_c", -1.5f, 0, "ow1 temperature", "-1.50", "\xc2\xb0" "C");
    metric("humidity_pct", 45.26f, 0, "humidity", "45.3", "%");
    metric("pressure_hpa", 1019.04f, 0, "pressure", "1019.0", "hPa");
    metric("pressure_comp_hpa", 1019.04f, 0, "pressure comp", "1019.0", "hPa");
    metric("co2_ppm", 1884.4f, 0, "co2", "1884", "ppm");
    metric("tvoc_ppb", 120.6f, 0, "tvoc", "121", "ppb");
    metric("voltage_v", 3.712f, 0, "voltage", "3.71", "V");
    metric("gas_ohm", 123456.0f, 0, "gas", "123.5", "kOhm");
    metric("light_lx", 300.4f, 0, "light", "300", "lx");
    metric("read_ms", 12.0f, 0, "read", "12", "ms");
    metric("disp_s", 60.0f, 1, "disp", "60", "s");
    metric("battery_pct", 87.0f, 0, "battery", "87.0", "%");
    metric("static_iaq", 51.234f, 0, "static iaq", "51.23", "");
    metric("iaq_accuracy", 3.0f, 1, "iaq accuracy", "3", "");
    metric("read_errors", 0.0f, 1, "read errors", "0", "");
}

int main(void)
{
    test_kinds();
    test_positions();
    test_no_values();
    test_empty_lines();
    test_overflow();
    test_columns();
    test_metrics();
    if (s_fail) {
        printf("test_ui_table: %d failure(s)\n", s_fail);
        return 1;
    }
    printf("test_ui_table: ok\n");
    return 0;
}
