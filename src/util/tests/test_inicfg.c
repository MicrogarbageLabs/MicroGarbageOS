/* ============================================================
 *  test_inicfg.c — tests for the INI parser.
 *
 *  These exercise the public API only. The parser is small
 *  enough that we don't need to peek at internals.
 *  Public domain (CC0). No warranty.
 * ============================================================ */

#include "util/inicfg.h"
#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "inicfg"
#include "hxtests.h"
#include "test_portable.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------
 *  Basic happy path
 * --------------------------------------------------------------- */

HXTEST(parse_empty) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("", &cfg, NULL));
    HXREQUIRE_EQ_INT(0, (int)cfg.count);
    inicfg_destroy(&cfg);
}

HXTEST(parse_single_key) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("foo = 42", &cfg, NULL));
    HXREQUIRE_EQ_INT(1, (int)cfg.count);
    HXREQUIRE_EQ_STR("", cfg.entries[0].section);
    HXREQUIRE_EQ_STR("foo", cfg.entries[0].key);
    HXREQUIRE_EQ_STR("42", cfg.entries[0].value);
    inicfg_destroy(&cfg);
}

HXTEST(parse_section_and_keys) {
    const char *text =
        "[memory]\n"
        "local_kb = 1536\n"
        "max_vms = 4\n";
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string(text, &cfg, NULL));
    HXREQUIRE_EQ_INT(2, (int)cfg.count);
    HXREQUIRE_EQ_STR("memory", cfg.entries[0].section);
    HXREQUIRE_EQ_STR("local_kb", cfg.entries[0].key);
    HXREQUIRE_EQ_STR("1536", cfg.entries[0].value);
    HXREQUIRE_EQ_STR("memory", cfg.entries[1].section);
    HXREQUIRE_EQ_STR("max_vms", cfg.entries[1].key);
    HXREQUIRE_EQ_STR("4", cfg.entries[1].value);
    inicfg_destroy(&cfg);
}

HXTEST(parse_dotted_section_and_key) {
    const char *text =
        "[memory.bins]\n"
        "five.point.zero = 1\n";
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string(text, &cfg, NULL));
    HXREQUIRE_EQ_INT(1, (int)cfg.count);
    HXREQUIRE_EQ_STR("memory.bins", cfg.entries[0].section);
    HXREQUIRE_EQ_STR("five.point.zero", cfg.entries[0].key);
    inicfg_destroy(&cfg);
}

HXTEST(parse_blank_lines_and_comments) {
    const char *text =
        "# top comment\n"
        "; also a comment\n"
        "\n"
        "[memory]\n"
        "  \n"           /* whitespace-only */
        "  local_kb = 1024  # inline comment\n"
        "  max_vms  = 2 ; another\n"
        "\n";
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string(text, &cfg, NULL));
    HXREQUIRE_EQ_INT(2, (int)cfg.count);
    HXREQUIRE_EQ_STR("local_kb", cfg.entries[0].key);
    HXREQUIRE_EQ_STR("1024", cfg.entries[0].value);
    HXREQUIRE_EQ_STR("max_vms", cfg.entries[1].key);
    HXREQUIRE_EQ_STR("2", cfg.entries[1].value);
    inicfg_destroy(&cfg);
}

HXTEST(parse_empty_value_is_allowed) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("foo =\n", &cfg, NULL));
    HXREQUIRE_EQ_INT(1, (int)cfg.count);
    HXREQUIRE_EQ_STR("foo", cfg.entries[0].key);
    HXREQUIRE_EQ_STR("", cfg.entries[0].value);
    inicfg_destroy(&cfg);
}

HXTEST(parse_value_with_spaces) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("greeting = hello world\n", &cfg, NULL));
    HXREQUIRE_EQ_INT(1, (int)cfg.count);
    HXREQUIRE_EQ_STR("hello world", cfg.entries[0].value);
    inicfg_destroy(&cfg);
}

HXTEST(parse_url_with_hash_is_preserved) {
    /* Inline comments require whitespace before # / ; — a
     * tight token like a URL fragment must survive intact. */
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("url = http://x#fragment\n", &cfg, NULL));
    HXREQUIRE_EQ_STR("http://x#fragment", cfg.entries[0].value);
    inicfg_destroy(&cfg);
}

HXTEST(parse_crlf_line_endings) {
    IniCfg cfg;
    const char *text = "[a]\r\nfoo = bar\r\n";
    HXREQUIRE(inicfg_parse_string(text, &cfg, NULL));
    HXREQUIRE_EQ_INT(1, (int)cfg.count);
    HXREQUIRE_EQ_STR("a", cfg.entries[0].section);
    HXREQUIRE_EQ_STR("foo", cfg.entries[0].key);
    HXREQUIRE_EQ_STR("bar", cfg.entries[0].value);
    inicfg_destroy(&cfg);
}

/* ---------------------------------------------------------------
 *  Error paths
 * --------------------------------------------------------------- */

HXTEST(parse_unterminated_section) {
    IniCfg cfg;
    IniCfgError err;
    HXREQUIRE(!inicfg_parse_string("[memory\nfoo = 1\n", &cfg, &err));
    HXREQUIRE_EQ_INT(1, (int)err.line);
    inicfg_destroy(&cfg);
}

HXTEST(parse_empty_section_name) {
    IniCfg cfg;
    IniCfgError err;
    HXREQUIRE(!inicfg_parse_string("[]\nfoo = 1\n", &cfg, &err));
    HXREQUIRE_EQ_INT(1, (int)err.line);
    inicfg_destroy(&cfg);
}

HXTEST(parse_missing_equals) {
    IniCfg cfg;
    IniCfgError err;
    HXREQUIRE(!inicfg_parse_string("foo bar\n", &cfg, &err));
    HXREQUIRE_EQ_INT(1, (int)err.line);
    inicfg_destroy(&cfg);
}

HXTEST(parse_empty_key) {
    IniCfg cfg;
    IniCfgError err;
    HXREQUIRE(!inicfg_parse_string("= 42\n", &cfg, &err));
    HXREQUIRE_EQ_INT(1, (int)err.line);
    inicfg_destroy(&cfg);
}

HXTEST(parse_error_line_number) {
    /* Error on line 4: should be reported as line 4 even if
     * earlier lines were comments/blank. */
    IniCfg cfg;
    IniCfgError err;
    const char *text =
        "# line 1\n"
        "\n"
        "[ok]\n"
        "bad line no equals\n";
    HXREQUIRE(!inicfg_parse_string(text, &cfg, &err));
    HXREQUIRE_EQ_INT(4, (int)err.line);
    inicfg_destroy(&cfg);
}

/* ---------------------------------------------------------------
 *  Lookup API
 * --------------------------------------------------------------- */

HXTEST(get_finds_existing) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[s]\nk = v\n", &cfg, NULL));
    const char *v = inicfg_get(&cfg, "s", "k");
    HXREQUIRE((v) != NULL);
    HXREQUIRE_EQ_STR("v", v);
    inicfg_destroy(&cfg);
}

HXTEST(get_returns_null_for_missing) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[s]\nk = v\n", &cfg, NULL));
    HXREQUIRE((inicfg_get(&cfg, "s", "missing")) == NULL);
    HXREQUIRE((inicfg_get(&cfg, "other", "k")) == NULL);
    inicfg_destroy(&cfg);
}

HXTEST(get_int_decimal) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[a]\nn = 42\n", &cfg, NULL));
    long n = 0;
    HXREQUIRE(inicfg_get_int(&cfg, "a", "n", &n));
    HXREQUIRE_EQ_INT(42, (int)n);
    inicfg_destroy(&cfg);
}

HXTEST(get_int_hex) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[a]\nn = 0x1F\n", &cfg, NULL));
    long n = 0;
    HXREQUIRE(inicfg_get_int(&cfg, "a", "n", &n));
    HXREQUIRE_EQ_INT(31, (int)n);
    inicfg_destroy(&cfg);
}

HXTEST(get_int_negative) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[a]\nn = -17\n", &cfg, NULL));
    long n = 0;
    HXREQUIRE(inicfg_get_int(&cfg, "a", "n", &n));
    HXREQUIRE_EQ_INT(-17, (int)n);
    inicfg_destroy(&cfg);
}

HXTEST(get_int_rejects_garbage) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[a]\nn = 42xyz\n", &cfg, NULL));
    long n = 999;
    HXREQUIRE(!inicfg_get_int(&cfg, "a", "n", &n));
    HXREQUIRE_EQ_INT(999, (int)n);  /* untouched on failure */
    inicfg_destroy(&cfg);
}

HXTEST(get_bool_variants) {
    IniCfg cfg;
    const char *text =
        "[b]\n"
        "t1 = true\n"
        "t2 = YES\n"
        "t3 = on\n"
        "t4 = 1\n"
        "f1 = false\n"
        "f2 = No\n"
        "f3 = off\n"
        "f4 = 0\n";
    HXREQUIRE(inicfg_parse_string(text, &cfg, NULL));
    bool b = false;
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "t1", &b)); HXREQUIRE(b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "t2", &b)); HXREQUIRE(b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "t3", &b)); HXREQUIRE(b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "t4", &b)); HXREQUIRE(b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "f1", &b)); HXREQUIRE(!b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "f2", &b)); HXREQUIRE(!b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "f3", &b)); HXREQUIRE(!b);
    HXREQUIRE(inicfg_get_bool(&cfg, "b", "f4", &b)); HXREQUIRE(!b);
    inicfg_destroy(&cfg);
}

HXTEST(get_bool_rejects_garbage) {
    IniCfg cfg;
    HXREQUIRE(inicfg_parse_string("[b]\nx = sometimes\n", &cfg, NULL));
    bool b = true;
    HXREQUIRE(!inicfg_get_bool(&cfg, "b", "x", &b));
    HXREQUIRE(b);   /* untouched on failure */
    inicfg_destroy(&cfg);
}

/* ---------------------------------------------------------------
 *  File-based parse
 * --------------------------------------------------------------- */

HXTEST(parse_file_roundtrip) {
    /* Write a temp file, parse it back, verify. */
    char pathbuf[256];
    const char *path = tp_path(pathbuf, sizeof pathbuf, "inicfg_test_001.ini");
    FILE *f = fopen(path, "wb");
    HXREQUIRE((f) != NULL);
    fputs("[mem]\nkb = 64\n", f);
    fclose(f);

    IniCfg cfg;
    IniCfgError err;
    HXREQUIRE(inicfg_parse_file(path, &cfg, &err));
    HXREQUIRE_EQ_INT(1, (int)cfg.count);
    HXREQUIRE_EQ_STR("mem", cfg.entries[0].section);
    HXREQUIRE_EQ_STR("kb", cfg.entries[0].key);
    HXREQUIRE_EQ_STR("64", cfg.entries[0].value);
    inicfg_destroy(&cfg);
    remove(path);
}

HXTEST(parse_file_missing_reports_error) {
    IniCfg cfg;
    IniCfgError err;
    char nbuf[256];
    HXREQUIRE(!inicfg_parse_file(tp_path(nbuf, sizeof nbuf,
                                      "inicfg_test_does_not_exist.ini"),
                              &cfg, &err));
    /* Doesn't matter what the message says exactly, just that
     * line==0 (it's a file-level error, not a parse error). */
    HXREQUIRE_EQ_INT(0, (int)err.line);
    inicfg_destroy(&cfg);
}

/* ---------------------------------------------------------------
 *  Lifecycle
 * --------------------------------------------------------------- */

HXTEST(destroy_is_safe_on_zero_init) {
    IniCfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    inicfg_destroy(&cfg);   /* must not crash */
    inicfg_destroy(&cfg);   /* idempotent */
}

HXTEST(destroy_after_failed_parse_is_safe) {
    IniCfg cfg;
    IniCfgError err;
    HXREQUIRE(!inicfg_parse_string("oops no equals\n", &cfg, &err));
    inicfg_destroy(&cfg);
}

HXTESTS_MAIN()
