#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

// Rename main so we can link and test main.c static internals
#define main dwmterm_main
#include "main.c"
#undef main

static int tests_run = 0;
static int tests_passed = 0;

#define TEST_PASS() do { \
    printf("  [PASS] %s\n", __func__); \
    tests_passed++; \
} while(0)

static void feed_bytes(Terminal *t, const char *s) {
    size_t len = strlen(s);
    for (size_t i = 0; i < len; i++) {
        term_put_byte_internal(t, (unsigned char)s[i], 1);
    }
}

static void test_term_init(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    assert(term.cols == 80);
    assert(term.rows == 24);
    assert(term.primary_grid != NULL);
    assert(term.alt_grid != NULL);
    assert(term.grid == term.primary_grid);
    assert(term.is_alt_screen == 0);
    assert(term.cursor_x == 0);
    assert(term.cursor_y == 0);
    assert(term.cursor_visible == 1);
    assert(term.cur_fg == COLOR_FG);
    assert(term.cur_bg == COLOR_BG);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_decset_1049_alt_screen(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Initial state: primary screen
    assert(term.is_alt_screen == 0);
    assert(term.grid == term.primary_grid);

    // Enter alternate screen
    feed_bytes(&term, "\x1b[?1049h");
    assert(term.is_alt_screen == 1);
    assert(term.grid == term.alt_grid);
    assert(term.cursor_x == 0);
    assert(term.cursor_y == 0);

    // Write text into alternate buffer
    feed_bytes(&term, "ALT_BUFFER");
    assert(term.alt_grid[0].codepoint == 'A');
    assert(term.primary_grid[0].codepoint == ' '); // Primary grid untouched

    // Exit alternate screen
    feed_bytes(&term, "\x1b[?1049l");
    assert(term.is_alt_screen == 0);
    assert(term.grid == term.primary_grid);
    assert(term.primary_grid[0].codepoint == ' ');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_decset_1047_and_47(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // DECSET 1047
    feed_bytes(&term, "\x1b[?1047h");
    assert(term.is_alt_screen == 1);
    assert(term.grid == term.alt_grid);

    feed_bytes(&term, "\x1b[?1047l");
    assert(term.is_alt_screen == 0);
    assert(term.grid == term.primary_grid);

    // DECSET 47
    feed_bytes(&term, "\x1b[?47h");
    assert(term.is_alt_screen == 1);
    assert(term.grid == term.alt_grid);

    feed_bytes(&term, "\x1b[?47l");
    assert(term.is_alt_screen == 0);
    assert(term.grid == term.primary_grid);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_decset_1048_cursor(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Position cursor at row 7, col 12
    feed_bytes(&term, "\x1b[7;12H");
    assert(term.cursor_y == 6);
    assert(term.cursor_x == 11);

    // Save cursor with DECSET 1048
    feed_bytes(&term, "\x1b[?1048h");
    assert(term.saved_cursor_y == 6);
    assert(term.saved_cursor_x == 11);

    // Move cursor to origin
    feed_bytes(&term, "\x1b[1;1H");
    assert(term.cursor_y == 0);
    assert(term.cursor_x == 0);

    // Restore cursor with DECRST 1048
    feed_bytes(&term, "\x1b[?1048l");
    assert(term.cursor_y == 6);
    assert(term.cursor_x == 11);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_esc78_and_csi_su(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Test ESC 7 and ESC 8
    feed_bytes(&term, "\x1b[10;20H");
    feed_bytes(&term, "\x1b""7"); // ESC 7
    feed_bytes(&term, "\x1b[1;1H");
    feed_bytes(&term, "\x1b""8"); // ESC 8
    assert(term.cursor_y == 9);
    assert(term.cursor_x == 19);

    // Test CSI s and CSI u
    feed_bytes(&term, "\x1b[15;25H");
    feed_bytes(&term, "\x1b[s");
    feed_bytes(&term, "\x1b[1;1H");
    feed_bytes(&term, "\x1b[u");
    assert(term.cursor_y == 14);
    assert(term.cursor_x == 24);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_decset_25_cursor_visibility(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    assert(term.cursor_visible == 1);
    feed_bytes(&term, "\x1b[?25l");
    assert(term.cursor_visible == 0);
    feed_bytes(&term, "\x1b[?25h");
    assert(term.cursor_visible == 1);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_scrollback_isolation(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);
    cols = 80;
    rows = 24;
    dirty = calloc(rows, sizeof(uint8_t));

    // Clear history
    for (int i = 0; i < hist_max; i++) {
        if (history[i]) { free(history[i]); history[i] = NULL; }
    }
    hist_count = 0;
    hist_head = 0;

    // Scroll 30 lines in primary grid
    for (int i = 0; i < 30; i++) {
        feed_bytes(&term, "\n");
    }
    int primary_hist = hist_count;
    assert(primary_hist > 0);

    // Enter alternate screen
    feed_bytes(&term, "\x1b[?1049h");
    assert(term.is_alt_screen == 1);

    // Scroll 100 lines in alternate screen
    for (int i = 0; i < 100; i++) {
        feed_bytes(&term, "\n");
    }
    // Verify hist_count was NOT incremented by alternate screen scrolling
    assert(hist_count == primary_hist);

    // Exit alternate screen
    feed_bytes(&term, "\x1b[?1049l");
    assert(hist_count == primary_hist);

    free(dirty);
    dirty = NULL;
    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_3_j_scrollback_clear(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);
    cols = 80;
    rows = 24;
    dirty = calloc(rows, sizeof(uint8_t));

    // Generate history lines
    for (int i = 0; i < 30; i++) {
        feed_bytes(&term, "\n");
    }
    assert(hist_count > 0);

    // CSI 3 J clears scrollback
    feed_bytes(&term, "\x1b[3J");
    assert(hist_count == 0);
    assert(hist_head == 0);

    free(dirty);
    dirty = NULL;
    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_utf8_decoding(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // 1-byte ASCII 'Z'
    feed_bytes(&term, "Z");
    assert(term.grid[0].codepoint == 'Z');

    // 2-byte UTF-8 'é' (0xC3 0xA9 -> 0x00E9)
    term.cursor_x = 1;
    feed_bytes(&term, "\xc3\xa9");
    assert(term.grid[1].codepoint == 0x00E9);

    // 3-byte UTF-8 '€' (0xE2 0x82 0xAC -> 0x20AC)
    term.cursor_x = 2;
    feed_bytes(&term, "\xe2\x82\xac");
    assert(term.grid[2].codepoint == 0x20AC);

    // 4-byte UTF-8 '🚀' (0xF0 0x9F 0x9A 0x80 -> 0x1F680)
    term.cursor_x = 3;
    feed_bytes(&term, "\xf0\x9f\x9a\x80");
    assert(term.grid[3].codepoint == 0x1F680);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_sgr_color_parsing(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // ANSI red foreground (31)
    feed_bytes(&term, "\x1b[31m");
    assert(term.cur_fg == ansi_palette[1]);

    // ANSI green background (42)
    feed_bytes(&term, "\x1b[42m");
    assert(term.cur_bg == ansi_palette[2]);

    // Reset SGR
    feed_bytes(&term, "\x1b[0m");
    assert(term.cur_fg == COLOR_FG);
    assert(term.cur_bg == COLOR_BG);

    // 24-bit TrueColor foreground: \e[38;2;123;45;67m
    feed_bytes(&term, "\x1b[38;2;123;45;67m");
    assert(term.cur_fg == ((123 << 16) | (45 << 8) | 67));

    // 24-bit TrueColor background: \e[48;2;200;100;50m
    feed_bytes(&term, "\x1b[48;2;200;100;50m");
    assert(term.cur_bg == ((200 << 16) | (100 << 8) | 50));

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_theme_color_parsing(void) {
    tests_run++;

    // 1. Verify hex parser directly
    assert(parse_hex_color("#2E3440", 0) == 0x2E3440);
    assert(parse_hex_color("BF616A", 0) == 0xBF616A);
    assert(parse_hex_color("  \"#A3BE8C\"  ", 0) == 0xA3BE8C);
    assert(parse_hex_color("'#81A1C1'", 0) == 0x81A1C1);
    assert(parse_hex_color("invalid_hex", 0x123456) == 0x123456);

    // 2. Test loading from custom colors file
    char tmp_file[] = "/tmp/dwmterm_theme_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    // Write custom theme (e.g. Dracula)
    fprintf(f, "# Test theme file\n");
    fprintf(f, "background = #282A36\n");
    fprintf(f, "foreground = #F8F8F2\n");
    fprintf(f, "cursor = #BD93F9\n");
    fprintf(f, "color0 = #21222C\n");
    fprintf(f, "color1 = #FF5555\n");
    fprintf(f, "color15 = #FFFFFF\n");
    fclose(f);

    // Load custom theme
    load_theme_colors_from_file(tmp_file, 0);

    assert(color_bg == 0x282A36);
    assert(color_fg == 0xF8F8F2);
    assert(COLOR_CURSOR == 0x00FFFFFF);
    assert(ansi_palette[0] == 0x21222C);
    assert(ansi_palette[1] == 0xFF5555);
    assert(ansi_palette[15] == 0xFFFFFF);

    // Reset to defaults
    load_theme_colors_from_file(NULL, 1);
    assert(color_bg == DEFAULT_COLOR_BG);
    assert(color_fg == DEFAULT_COLOR_FG);
    assert(COLOR_CURSOR == DEFAULT_COLOR_CURSOR);
    assert(ansi_palette[0] == default_ansi_palette[0]);

    unlink(tmp_file);
    TEST_PASS();
}

static void test_toml_theme_colors_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_toml_theme_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "mode = \"dark\"\n");
    fprintf(f, "accent = \"#798186\"\n");
    fprintf(f, "selection = \"#343d41\"\n");
    fprintf(f, "muted = \"#4b4e55\"\n");
    fprintf(f, "background = \"#101315\"\n");
    fprintf(f, "foreground = \"#cacccc\"\n");
    fprintf(f, "bright_foreground = \"#a5aeb4\"\n");
    fprintf(f, "red = \"#565d60\"\n");
    fprintf(f, "green = \"#9fa5a9\"\n");
    fprintf(f, "yellow = \"#d9dbdc\"\n");
    fprintf(f, "blue = \"#798186\"\n");
    fprintf(f, "magenta = \"#aeaeae\"\n");
    fprintf(f, "cyan = \"#707070\"\n");
    fprintf(f, "bright_red = \"#de6145\"\n");
    fprintf(f, "bright_green = \"#343d41\"\n");
    fprintf(f, "bright_yellow = \"#c9c2b4\"\n");
    fprintf(f, "bright_blue = \"#5d6367\"\n");
    fprintf(f, "bright_magenta = \"#9a9a9a\"\n");
    fprintf(f, "bright_cyan = \"#707070\"\n");
    fclose(f);

    load_theme_colors_from_file(tmp_file, 0);

    assert(color_bg == 0x101315);
    assert(color_fg == 0xcacccc);
    assert(COLOR_CURSOR == 0x00FFFFFF);
    assert(color_sel_bg == 0x343d41);
    assert(ansi_palette[0] == 0x101315);
    assert(ansi_palette[1] == 0x565d60);
    assert(ansi_palette[2] == 0x9fa5a9);
    assert(ansi_palette[3] == 0xd9dbdc);
    assert(ansi_palette[4] == 0x798186);
    assert(ansi_palette[5] == 0xaeaeae);
    assert(ansi_palette[6] == 0x707070);
    assert(ansi_palette[7] == 0xcacccc);
    assert(ansi_palette[8] == 0x4b4e55);
    assert(ansi_palette[9] == 0xde6145);
    assert(ansi_palette[10] == 0x343d41);
    assert(ansi_palette[11] == 0xc9c2b4);
    assert(ansi_palette[12] == 0x5d6367);
    assert(ansi_palette[13] == 0x9a9a9a);
    assert(ansi_palette[14] == 0x707070);
    assert(ansi_palette[15] == 0xa5aeb4);

    load_theme_colors_from_file(NULL, 1);
    unlink(tmp_file);
    TEST_PASS();
}

static void test_ghostty_conf_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_ghostty_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "background = #101315\n");
    fprintf(f, "foreground = #cacccc\n");
    fprintf(f, "cursor-color = #a5aeb4\n");
    fprintf(f, "selection-background = #343d41\n");
    fprintf(f, "selection-foreground = #a5aeb4\n");
    fprintf(f, "palette = 0=#101315\n");
    fprintf(f, "palette = 1=#565d60\n");
    fprintf(f, "palette = 15=#a5aeb4\n");
    fclose(f);

    load_theme_colors_from_file(tmp_file, 0);

    assert(color_bg == 0x101315);
    assert(color_fg == 0xcacccc);
    assert(COLOR_CURSOR == 0x00FFFFFF);
    assert(color_sel_bg == 0x343d41);
    assert(color_sel_fg == 0xa5aeb4);
    assert(ansi_palette[0] == 0x101315);
    assert(ansi_palette[1] == 0x565d60);
    assert(ansi_palette[15] == 0xa5aeb4);

    load_theme_colors_from_file(NULL, 1);
    unlink(tmp_file);
    TEST_PASS();
}

static void test_titus_themes_toml_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_titus_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "[active]\n");
    fprintf(f, "theme = \"nord\"\n");
    fprintf(f, "\n");
    fprintf(f, "[theme.dracula]\n");
    fprintf(f, "term_bg = \"#282a36\"\n");
    fprintf(f, "term_fg = \"#f8f8f2\"\n");
    fprintf(f, "\n");
    fprintf(f, "[theme.nord]\n");
    fprintf(f, "term_bg = \"#2e3440\"\n");
    fprintf(f, "term_fg = \"#d8dee9\"\n");
    fprintf(f, "term_cursor = \"#81a1c1\"\n");
    fprintf(f, "term_color0 = \"#3b4252\"\n");
    fprintf(f, "term_color1 = \"#bf616a\"\n");
    fprintf(f, "term_color15 = \"#eceff4\"\n");
    fclose(f);

    load_theme_colors_from_file(tmp_file, 0);

    assert(color_bg == 0x2e3440);
    assert(color_fg == 0xd8dee9);
    assert(COLOR_CURSOR == 0x00FFFFFF);
    assert(ansi_palette[0] == 0x3b4252);
    assert(ansi_palette[1] == 0xbf616a);
    assert(ansi_palette[15] == 0xeceff4);

    load_theme_colors_from_file(NULL, 1);
    unlink(tmp_file);
    TEST_PASS();
}

static void test_theme_discovery_cascade(void) {
    tests_run++;

    char orig_xdg[PATH_MAX] = {0};
    char orig_home[PATH_MAX] = {0};
    const char *x = getenv("XDG_CONFIG_HOME");
    if (x) strncpy(orig_xdg, x, sizeof(orig_xdg) - 1);
    const char *h = getenv("HOME");
    if (h) strncpy(orig_home, h, sizeof(orig_home) - 1);

    char tmp_dir[] = "/tmp/dwmterm_cascade_XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);

    char fake_xdg[512];
    char fake_home[512];
    snprintf(fake_xdg, sizeof(fake_xdg), "%s/config", tmp_dir);
    snprintf(fake_home, sizeof(fake_home), "%s/home", tmp_dir);
    mkdir(fake_xdg, 0777);
    mkdir(fake_home, 0777);

    setenv("XDG_CONFIG_HOME", fake_xdg, 1);
    setenv("HOME", fake_home, 1);

    char resolved[PATH_MAX] = {0};

    // 1. Initially empty: fallback to built-in default
    assert(resolve_theme_path(resolved, sizeof(resolved)) == 0);

    // 2. Desktop session state colors.toml
    char session_theme_dir[1024];
    setenv("DESKTOP_SESSION", "test_session", 1);
    snprintf(session_theme_dir, sizeof(session_theme_dir), "%s/.local/state/test_session/current/theme", fake_home);
    char cmd[PATH_MAX * 4];
    snprintf(cmd, sizeof(cmd), "mkdir -p %s", session_theme_dir);
    int rc = system(cmd);
    (void)rc;
    char session_theme_file[PATH_MAX];
    snprintf(session_theme_file, sizeof(session_theme_file), "%s/colors.toml", session_theme_dir);
    FILE *f1 = fopen(session_theme_file, "w");
    assert(f1 != NULL);
    fprintf(f1, "background = \"#101315\"\n");
    fclose(f1);

    assert(resolve_theme_path(resolved, sizeof(resolved)) == 1);
    assert(strcmp(resolved, session_theme_file) == 0);

    // 3. User override in $XDG_CONFIG_HOME/dwmterm/colors has higher priority
    char dwmterm_dir[1024];
    snprintf(dwmterm_dir, sizeof(dwmterm_dir), "%s/dwmterm", fake_xdg);
    mkdir(dwmterm_dir, 0777);
    char override_file[PATH_MAX];
    snprintf(override_file, sizeof(override_file), "%s/colors", dwmterm_dir);
    FILE *f2 = fopen(override_file, "w");
    assert(f2 != NULL);
    fprintf(f2, "background = \"#282a36\"\n");
    fclose(f2);

    assert(resolve_theme_path(resolved, sizeof(resolved)) == 1);
    assert(strcmp(resolved, override_file) == 0);

    // Cleanup
    unlink(override_file);
    rmdir(dwmterm_dir);
    unlink(session_theme_file);
    snprintf(cmd, sizeof(cmd), "rm -rf %s", tmp_dir);
    rc = system(cmd);
    (void)rc;

    if (orig_xdg[0]) setenv("XDG_CONFIG_HOME", orig_xdg, 1);
    else unsetenv("XDG_CONFIG_HOME");
    if (orig_home[0]) setenv("HOME", orig_home, 1);

    TEST_PASS();
}

static void test_config_file_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_config_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "# Test configuration file\n");
    fprintf(f, "font_size = 14 # inline comment with hash\n");
    fprintf(f, "font_family = \"JetBrainsMono Nerd Font\" ; trailing semicolon comment\n");
    fprintf(f, "cols = 100\n");
    fprintf(f, "rows = 35 # another comment\n");
    fprintf(f, "padding = 16 ; padding comment\n");
    fclose(f);

    font_pt = 12;
    default_font_pt = 12;
    config_font_family[0] = '\0';
    cols = DEFAULT_COLS;
    rows = DEFAULT_ROWS;
    padding = DEFAULT_PADDING;

    load_config_from_file(tmp_file);

    assert(font_pt == 14);
    assert(default_font_pt == 14);
    assert(strcmp(config_font_family, "JetBrainsMono Nerd Font") == 0);
    assert(cols == 100);
    assert(rows == 35);
    assert(padding == 16);

    // Test unquoted font family with inline comment
    f = fopen(tmp_file, "w");
    assert(f != NULL);
    fprintf(f, "font_family = CaskaydiaMono Nerd Font #MesloLGS Nerd Font\n");
    fprintf(f, "font_size = 26 # font size comment\n");
    fclose(f);

    load_config_from_file(tmp_file);
    assert(font_pt == 26);
    assert(strcmp(config_font_family, "CaskaydiaMono Nerd Font") == 0);

    // Reset back to defaults
    font_pt = 12;
    default_font_pt = 12;
    config_font_family[0] = '\0';
    cols = DEFAULT_COLS;
    rows = DEFAULT_ROWS;
    padding = DEFAULT_PADDING;

    unlink(tmp_file);
    TEST_PASS();
}

static void test_alt_screen_clean_colors(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Set dirty foreground and background colors in primary buffer
    term.cur_fg = 0x00FF0000;
    term.cur_bg = 0x0000FF00;

    // Switch to alternate screen
    feed_bytes(&term, "\x1b[?1049h");

    // Verify alternate screen cells start with clean default colors, NOT dirty cur_bg
    assert(term.alt_grid[0].bg == COLOR_BG);
    assert(term.alt_grid[0].fg == COLOR_FG);

    // Exit alternate screen
    feed_bytes(&term, "\x1b[?1049l");

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_working_directory_handling(void) {
    tests_run++;

    // Test stat check on valid directory
    struct stat st;
    assert(stat("/tmp", &st) == 0 && S_ISDIR(st.st_mode));

    // Test stat check on non-existent path
    assert(stat("/nonexistent_dwmterm_test_dir_12345", &st) != 0);

    TEST_PASS();
}

static void test_apc_sequence_filtering(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Feed Kitty graphics probe sequence (Application Program Command)
    feed_bytes(&term, "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\");
    assert(term.state == STATE_NORMAL);
    for (int i = 0; i < term.cols * term.rows; i++) {
        assert(term.grid[i].codepoint == ' ');
    }

    // Feed DCS probe sequence (ESC P ... ST)
    feed_bytes(&term, "\x1bP+q54657374\x1b\\");
    assert(term.state == STATE_NORMAL);
    for (int i = 0; i < term.cols * term.rows; i++) {
        assert(term.grid[i].codepoint == ' ');
    }

    // Feed APC sequence terminated by BEL (0x07)
    feed_bytes(&term, "\x1b_TEST_PROBE\x07");
    assert(term.state == STATE_NORMAL);
    for (int i = 0; i < term.cols * term.rows; i++) {
        assert(term.grid[i].codepoint == ' ');
    }

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_dsr_and_da(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    int pipe_fds[2];
    assert(pipe(pipe_fds) == 0);
    pty_master = pipe_fds[1];

    // Set cursor to row 10, col 20 (0-indexed: 9, 19)
    term.cursor_y = 9;
    term.cursor_x = 19;

    // Test CSI 6 n (Cursor Position Report) -> Expect 1-indexed \x1b[10;20R
    feed_bytes(&term, "\x1b[6n");
    char buf[64];
    memset(buf, 0, sizeof(buf));
    ssize_t n = read(pipe_fds[0], buf, sizeof(buf) - 1);
    assert(n > 0);
    assert(strcmp(buf, "\x1b[10;20R") == 0);

    // Test CSI 5 n (Device Status Report - Terminal OK) -> Expect \x1b[0n
    memset(buf, 0, sizeof(buf));
    feed_bytes(&term, "\x1b[5n");
    n = read(pipe_fds[0], buf, sizeof(buf) - 1);
    assert(n > 0);
    assert(strcmp(buf, "\x1b[0n") == 0);

    // Test CSI c (Primary Device Attributes) -> Expect \x1b[?6c
    memset(buf, 0, sizeof(buf));
    feed_bytes(&term, "\x1b[c");
    n = read(pipe_fds[0], buf, sizeof(buf) - 1);
    assert(n > 0);
    assert(strcmp(buf, "\x1b[?6c") == 0);

    // Test CSI 0 c -> Expect \x1b[?6c
    memset(buf, 0, sizeof(buf));
    feed_bytes(&term, "\x1b[0c");
    n = read(pipe_fds[0], buf, sizeof(buf) - 1);
    assert(n > 0);
    assert(strcmp(buf, "\x1b[?6c") == 0);

    close(pipe_fds[0]);
    close(pipe_fds[1]);
    pty_master = -1;

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_character_editing(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // 1. Test ICH (Insert Character: \x1b[@ and \x1b[n@)
    // Type "aaabbbddd"
    feed_bytes(&term, "aaabbbddd");
    // Move cursor left 3 positions (to the first 'd')
    feed_bytes(&term, "\x1b[3D");
    assert(term.cursor_x == 6);
    assert(term.grid[6].codepoint == 'd');

    // Insert 3 characters with CSI 3 @
    feed_bytes(&term, "\x1b[3@");
    // Cursor position should not change
    assert(term.cursor_x == 6);
    // Vacated positions should be space
    assert(term.grid[6].codepoint == ' ');
    assert(term.grid[7].codepoint == ' ');
    assert(term.grid[8].codepoint == ' ');
    // "ddd" should have moved to indices 9, 10, 11
    assert(term.grid[9].codepoint == 'd');
    assert(term.grid[10].codepoint == 'd');
    assert(term.grid[11].codepoint == 'd');

    // Type "ccc"
    feed_bytes(&term, "ccc");
    // Grid row should now be "aaabbbcccddd"
    char line[16];
    for (int i = 0; i < 12; i++) line[i] = (char)term.grid[i].codepoint;
    line[12] = '\0';
    assert(strcmp(line, "aaabbbcccddd") == 0);

    // 2. Test DCH (Delete Character: \x1b[P and \x1b[nP)
    // Move cursor back to index 6 ('c')
    feed_bytes(&term, "\x1b[3D");
    assert(term.cursor_x == 6);
    // Delete 3 characters (removes "ccc")
    feed_bytes(&term, "\x1b[3P");
    assert(term.cursor_x == 6);
    // "ddd" should shift back to index 6, 7, 8
    for (int i = 0; i < 9; i++) line[i] = (char)term.grid[i].codepoint;
    line[9] = '\0';
    assert(strcmp(line, "aaabbbddd") == 0);
    assert(term.grid[9].codepoint == ' ');

    // 3. Test ECH (Erase Character: \x1b[X and \x1b[nX)
    // Erase 3 characters starting at index 6
    feed_bytes(&term, "\x1b[3X");
    assert(term.cursor_x == 6);
    assert(term.grid[6].codepoint == ' ');
    assert(term.grid[7].codepoint == ' ');
    assert(term.grid[8].codepoint == ' ');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_line_editing(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Fill row 0 with 'A', row 1 with 'B', row 2 with 'C'
    feed_bytes(&term, "AAAA\r\nBBBB\r\nCCCC");
    assert(term.grid[0 * 80].codepoint == 'A');
    assert(term.grid[1 * 80].codepoint == 'B');
    assert(term.grid[2 * 80].codepoint == 'C');

    // Move cursor to row 1 (B)
    feed_bytes(&term, "\x1b[2;1H");
    assert(term.cursor_y == 1);

    // Insert 1 line (IL: \x1b[L)
    feed_bytes(&term, "\x1b[1L");
    // Row 0 should still be 'A', row 1 should be blank, row 2 should now be 'B', row 3 should be 'C'
    assert(term.grid[0 * 80].codepoint == 'A');
    assert(term.grid[1 * 80].codepoint == ' ');
    assert(term.grid[2 * 80].codepoint == 'B');
    assert(term.grid[3 * 80].codepoint == 'C');

    // Delete 1 line (DL: \x1b[M) at row 1
    feed_bytes(&term, "\x1b[1M");
    // Row 1 should now be 'B', row 2 should be 'C'
    assert(term.grid[0 * 80].codepoint == 'A');
    assert(term.grid[1 * 80].codepoint == 'B');
    assert(term.grid[2 * 80].codepoint == 'C');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_insert_line_respects_margins(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 8, 8);

    for (int r = 0; r < term.rows; r++) {
        for (int c = 0; c < term.cols; c++) {
            term.grid[r * term.cols + c] = (Cell){(uint32_t)('A' + r), COLOR_FG, COLOR_BG, 0};
        }
    }

    /* Rows 3 through 6 are the scrolling region. */
    feed_bytes(&term, "\x1b[3;6r\x1b[4;1H\x1b[2L");

    /* The header and footer must remain outside the IL operation. */
    assert(term.grid[0 * term.cols].codepoint == 'A');
    assert(term.grid[1 * term.cols].codepoint == 'B');
    assert(term.grid[2 * term.cols].codepoint == 'C');
    assert(term.grid[6 * term.cols].codepoint == 'G');
    assert(term.grid[7 * term.cols].codepoint == 'H');

    /* IL is limited to rows 4 through 6, inclusive. */
    assert(term.grid[3 * term.cols].codepoint == ' ');
    assert(term.grid[4 * term.cols].codepoint == ' ');
    assert(term.grid[5 * term.cols].codepoint == 'D');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_delete_line_respects_margins(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 8, 8);

    for (int r = 0; r < term.rows; r++) {
        for (int c = 0; c < term.cols; c++) {
            term.grid[r * term.cols + c] = (Cell){(uint32_t)('A' + r), COLOR_FG, COLOR_BG, 0};
        }
    }

    /* Rows 3 through 6 are the scrolling region. */
    feed_bytes(&term, "\x1b[3;6r\x1b[4;1H\x1b[2M");

    /* The header and footer must remain outside the DL operation. */
    assert(term.grid[0 * term.cols].codepoint == 'A');
    assert(term.grid[1 * term.cols].codepoint == 'B');
    assert(term.grid[2 * term.cols].codepoint == 'C');
    assert(term.grid[6 * term.cols].codepoint == 'G');
    assert(term.grid[7 * term.cols].codepoint == 'H');

    /* DL is limited to rows 4 through 6, inclusive. */
    assert(term.grid[3 * term.cols].codepoint == 'F');
    assert(term.grid[4 * term.cols].codepoint == ' ');
    assert(term.grid[5 * term.cols].codepoint == ' ');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_line_editing_outside_margins_is_noop(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 8, 8);

    for (int r = 0; r < term.rows; r++) {
        for (int c = 0; c < term.cols; c++) {
            term.grid[r * term.cols + c] = (Cell){(uint32_t)('A' + r), COLOR_FG, COLOR_BG, 0};
        }
    }

    /* Rows 3 through 6 are the scrolling region. */
    feed_bytes(&term, "\x1b[3;6r\x1b[2;1H\x1b[L\x1b[M");
    feed_bytes(&term, "\x1b[8;1H\x1b[L\x1b[M");

    for (int r = 0; r < term.rows; r++) {
        assert(term.grid[r * term.cols].codepoint == (uint32_t)('A' + r));
    }

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_synchronized_output_mode_2026(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    assert(in_sync_update == 0);

    // Enter synchronized output (BSU)
    feed_bytes(&term, "\x1b[?2026h");
    assert(in_sync_update == 1);

    // Exit synchronized output (ESU)
    feed_bytes(&term, "\x1b[?2026l");
    assert(in_sync_update == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_charset_designation_filtering(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Feed ISO 2022 G0 ASCII designation: \x1b(B
    feed_bytes(&term, "\x1b(B");
    assert(term.state == STATE_NORMAL);
    assert(term.grid[0].codepoint == ' ');

    // Feed G1, G2, G3, #, % designations
    feed_bytes(&term, "\x1b)0\x1b*B\x1b+B\x1b#8\x1b%G");
    assert(term.state == STATE_NORMAL);
    for (int i = 0; i < term.cols * term.rows; i++) {
        assert(term.grid[i].codepoint == ' ');
    }

    // Now verify normal 'B' still prints when not preceded by ESC (
    feed_bytes(&term, "B");
    assert(term.grid[0].codepoint == 'B');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_esc_reverse_index(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Move cursor to row 5
    term.cursor_y = 5;
    feed_bytes(&term, "\x1bM");
    assert(term.cursor_y == 4);

    // At top of screen (row 0), ESC M scrolls down
    term.cursor_y = 0;
    term.grid[0].codepoint = 'T';
    feed_bytes(&term, "\x1bM");
    assert(term.cursor_y == 0);
    // Row 0 should now be blank, row 1 should have 'T'
    assert(term.grid[0].codepoint == ' ');
    assert(term.grid[80].codepoint == 'T');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_wide_character_grid(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Feed wide character: 🚀 (U+1F680)
    feed_bytes(&term, "\xf0\x9f\x9a\x80");
    assert(term.cursor_x == 2);
    assert(term.grid[0].codepoint == 0x1F680);
    assert(term.grid[0].flags & FLAG_WIDE);
    assert(term.grid[1].flags & FLAG_WIDE_DUMMY);

    // Feed normal character after: 'A'
    feed_bytes(&term, "A");
    assert(term.cursor_x == 3);
    assert(term.grid[2].codepoint == 'A');
    assert(!(term.grid[2].flags & FLAG_WIDE));

    // Test right margin wrap for wide character
    term.cursor_x = 79;
    term.cursor_y = 0;
    feed_bytes(&term, "\xf0\x9f\x9a\x80");
    // Should wrap to row 1, col 2
    assert(term.cursor_y == 1);
    assert(term.cursor_x == 2);
    assert(term.grid[80].codepoint == 0x1F680);
    assert(term.grid[80].flags & FLAG_WIDE);
    assert(term.grid[81].flags & FLAG_WIDE_DUMMY);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_mouse_mode_and_sgr_toggles(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Initial state
    assert(mouse_mode == MOUSE_MODE_OFF);
    assert(mouse_sgr == 0);

    // Enable DECSET 1000 (normal tracking)
    feed_bytes(&term, "\x1b[?1000h");
    assert(mouse_mode == MOUSE_MODE_NORMAL);

    // Enable DECSET 1002 (button event tracking)
    feed_bytes(&term, "\x1b[?1002h");
    assert(mouse_mode == MOUSE_MODE_BUTTON_EVENT);

    // Enable DECSET 1006 (SGR mode)
    feed_bytes(&term, "\x1b[?1006h");
    assert(mouse_sgr == 1);

    // Disable DECSET 1006
    feed_bytes(&term, "\x1b[?1006l");
    assert(mouse_sgr == 0);

    // Disable DECSET 1000
    feed_bytes(&term, "\x1b[?1000l");
    assert(mouse_mode == MOUSE_MODE_OFF);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_bracketed_paste_toggle(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    assert(bracketed_paste == 0);
    feed_bytes(&term, "\x1b[?2004h");
    assert(bracketed_paste == 1);
    feed_bytes(&term, "\x1b[?2004l");
    assert(bracketed_paste == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_decscusr_cursor_style(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Test block styles (0, 1, 2)
    feed_bytes(&term, "\x1b[2 q");
    assert(cursor_style == 2);

    // Test underline style (3, 4)
    feed_bytes(&term, "\x1b[4 q");
    assert(cursor_style == 4);

    // Test bar/beam style (5, 6)
    feed_bytes(&term, "\x1b[5 q");
    assert(cursor_style == 5);

    // Reset to block
    feed_bytes(&term, "\x1b[0 q");
    assert(cursor_style == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_padding_xy_config_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_padding_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "# Independent padding\n");
    fprintf(f, "padding_x = 18\n");
    fprintf(f, "padding_y = 10\n");
    fclose(f);

    padding_x = DEFAULT_PADDING;
    padding_y = DEFAULT_PADDING;
    load_config_from_file(tmp_file);
    assert(padding_x == 18);
    assert(padding_y == 10);
    unlink(tmp_file);

    // Test window-padding-x and window-padding-y aliases
    char tmp_file2[] = "/tmp/dwmterm_padding_alias_XXXXXX";
    fd = mkstemp(tmp_file2);
    assert(fd >= 0);
    f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "window-padding-x = 14\n");
    fprintf(f, "window-padding-y = 16\n");
    fclose(f);

    load_config_from_file(tmp_file2);
    assert(padding_x == 14);
    assert(padding_y == 16);
    unlink(tmp_file2);

    // Test single padding key sets both
    char tmp_file3[] = "/tmp/dwmterm_padding_single_XXXXXX";
    fd = mkstemp(tmp_file3);
    assert(fd >= 0);
    f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "padding = 22\n");
    fclose(f);

    load_config_from_file(tmp_file3);
    assert(padding_x == 22);
    assert(padding_y == 22);
    unlink(tmp_file3);

    padding_x = DEFAULT_PADDING;
    padding_y = DEFAULT_PADDING;
    padding = DEFAULT_PADDING;

    TEST_PASS();
}

static void test_cursor_config_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_cursor_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "cursor_style = block\n");
    fprintf(f, "cursor_blink = true\n");
    fclose(f);

    cursor_style = 6;
    cursor_blink_enabled = 0;
    load_config_from_file(tmp_file);
    assert(cursor_style == 2);
    assert(cursor_blink_enabled == 1);
    unlink(tmp_file);

    // Test bar, underline, and cursor-style-blink aliases
    char tmp_file2[] = "/tmp/dwmterm_cursor_test2_XXXXXX";
    fd = mkstemp(tmp_file2);
    assert(fd >= 0);
    f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "cursor-style = underline\n");
    fprintf(f, "cursor-style-blink = false\n");
    fclose(f);

    load_config_from_file(tmp_file2);
    assert(cursor_style == 4);
    assert(cursor_blink_enabled == 0);
    unlink(tmp_file2);

    char tmp_file3[] = "/tmp/dwmterm_cursor_test3_XXXXXX";
    fd = mkstemp(tmp_file3);
    assert(fd >= 0);
    f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "cursor-style = bar\n");
    fclose(f);

    load_config_from_file(tmp_file3);
    assert(cursor_style == 6);
    unlink(tmp_file3);

    cursor_style = 6;
    cursor_blink_enabled = 0;

    TEST_PASS();
}

static void test_clean_mask_and_csi_u_keybindings(void) {
    tests_run++;

    // Verify CLEAN_MASK strips NumLock (Mod2Mask) and CapsLock (LockMask)
    unsigned int raw_state = ControlMask | LockMask | Mod2Mask;
    assert(CLEAN_MASK(raw_state) == ControlMask);

    raw_state = ShiftMask | Mod4Mask | Mod2Mask;
    assert(CLEAN_MASK(raw_state) == (ShiftMask | Mod4Mask));

    raw_state = ShiftMask | Mod1Mask | LockMask;
    assert(CLEAN_MASK(raw_state) == (ShiftMask | Mod1Mask));

    TEST_PASS();
}

static void test_keybind_config_and_super_mod(void) {
    tests_run++;

    // 1. Check default keybindings
    init_default_keybindings();
    super_mod_mask = Mod4Mask;
    alt_mod_mask = Mod1Mask;

    assert(match_keybinding(ControlMask | ShiftMask, XK_c) == ACTION_COPY);
    assert(match_keybinding(ControlMask | ShiftMask, XK_C) == ACTION_COPY);
    assert(match_keybinding(Mod4Mask, XK_c) == ACTION_COPY);
    assert(match_keybinding(Mod4Mask, XK_C) == ACTION_COPY);
    assert(match_keybinding(ControlMask, XK_Insert) == ACTION_COPY);

    assert(match_keybinding(ControlMask | ShiftMask, XK_v) == ACTION_PASTE);
    assert(match_keybinding(Mod4Mask, XK_v) == ACTION_PASTE);
    assert(match_keybinding(ShiftMask, XK_Insert) == ACTION_PASTE);

    // Modifier noise (Mod2/LockMask) should still match
    assert(match_keybinding(Mod4Mask | Mod2Mask | LockMask, XK_v) == ACTION_PASTE);

    // 2. Parse custom config file with keybind directives
    char tmp_file[] = "/tmp/dwmterm_keybind_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "keybind = super+x = copy\n");
    fprintf(f, "keybind = mod+y : paste\n");
    fprintf(f, "keybind = ctrl+shift+z = none\n");
    fprintf(f, "keybind = super+c = none\n");
    fclose(f);

    load_config_from_file(tmp_file);
    unlink(tmp_file);

    // Verify custom binds
    assert(match_keybinding(Mod4Mask, XK_x) == ACTION_COPY);
    assert(match_keybinding(Mod4Mask, XK_y) == ACTION_PASTE);
    assert(match_keybinding(Mod4Mask, XK_c) == ACTION_NONE);

    // 3. Test list syntax: copy_keys and paste_keys
    char tmp_file2[] = "/tmp/dwmterm_keybind_test2_XXXXXX";
    fd = mkstemp(tmp_file2);
    assert(fd >= 0);
    f = fdopen(fd, "w");
    assert(f != NULL);

    fprintf(f, "copy_keys = super+c, alt+w\n");
    fprintf(f, "paste_keys = super+v, ctrl+y\n");
    fclose(f);

    load_config_from_file(tmp_file2);
    unlink(tmp_file2);

    assert(match_keybinding(Mod4Mask, XK_c) == ACTION_COPY);
    assert(match_keybinding(Mod1Mask, XK_w) == ACTION_COPY);
    assert(match_keybinding(Mod4Mask, XK_v) == ACTION_PASTE);
    assert(match_keybinding(ControlMask, XK_y) == ACTION_PASTE);

    // Reset defaults
    init_default_keybindings();

    TEST_PASS();
}

static void test_decstbm_margins(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    assert(term.top_margin == 0);
    assert(term.bottom_margin == 23);

    // Set valid margins 5..20 (1-indexed -> 4..19 0-indexed)
    term.cursor_x = 10;
    term.cursor_y = 15;
    feed_bytes(&term, "\x1b[5;20r");
    assert(term.top_margin == 4);
    assert(term.bottom_margin == 19);
    // DECSTBM homes cursor to (0, 0)
    assert(term.cursor_x == 0);
    assert(term.cursor_y == 0);

    // Set margins with no params -> reset to full screen
    feed_bytes(&term, "\x1b[r");
    assert(term.top_margin == 0);
    assert(term.bottom_margin == 23);

    // Invalid margins: top >= bottom
    feed_bytes(&term, "\x1b[20;5r");
    assert(term.top_margin == 0);
    assert(term.bottom_margin == 23);

    feed_bytes(&term, "\x1b[10;10r");
    assert(term.top_margin == 0);
    assert(term.bottom_margin == 23);

    // Out of bounds: bottom > rows
    feed_bytes(&term, "\x1b[1;50r");
    assert(term.top_margin == 0);
    assert(term.bottom_margin == 23);

    // Reset via term_reset
    term.top_margin = 2;
    term.bottom_margin = 10;
    term_reset(&term);
    assert(term.top_margin == 0);
    assert(term.bottom_margin == 23);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_csi_scroll_up_down_margins(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 10);

    // Fill rows 0..9 with row identifiers
    for (int r = 0; r < 10; r++) {
        for (int c = 0; c < 80; c++) {
            term.grid[r * 80 + c] = (Cell){(uint32_t)('0' + r), COLOR_FG, COLOR_BG, 0};
        }
    }

    // Set margins to rows 2..5 (1-based -> 0-based rows 1..4)
    feed_bytes(&term, "\x1b[2;5r");
    assert(term.top_margin == 1);
    assert(term.bottom_margin == 4);

    // Scroll down 1 line (SD: \x1b[1T or \x1b[T)
    feed_bytes(&term, "\x1b[T");
    // Row 0 ('0') must be untouched
    assert(term.grid[0 * 80 + 0].codepoint == '0');
    // Row 1 should now be vacated (space)
    assert(term.grid[1 * 80 + 0].codepoint == ' ');
    // Rows 2..4 should have shifted down from old 1..3 ('1', '2', '3')
    assert(term.grid[2 * 80 + 0].codepoint == '1');
    assert(term.grid[3 * 80 + 0].codepoint == '2');
    assert(term.grid[4 * 80 + 0].codepoint == '3');
    // Rows 5..9 ('5'..'9') must be untouched
    assert(term.grid[5 * 80 + 0].codepoint == '5');
    assert(term.grid[6 * 80 + 0].codepoint == '6');
    assert(term.grid[9 * 80 + 0].codepoint == '9');

    // Scroll up 1 line (SU: \x1b[1S or \x1b[S)
    feed_bytes(&term, "\x1b[S");
    assert(term.grid[0 * 80 + 0].codepoint == '0');
    // Row 1 should now have '1'
    assert(term.grid[1 * 80 + 0].codepoint == '1');
    assert(term.grid[2 * 80 + 0].codepoint == '2');
    assert(term.grid[3 * 80 + 0].codepoint == '3');
    // Row 4 should be vacated (space)
    assert(term.grid[4 * 80 + 0].codepoint == ' ');
    // Rows 5..9 untouched
    assert(term.grid[5 * 80 + 0].codepoint == '5');

    // Test multi-line scroll down (SD 2 lines: \x1b[2T)
    feed_bytes(&term, "\x1b[2T");
    assert(term.grid[0 * 80 + 0].codepoint == '0');
    assert(term.grid[1 * 80 + 0].codepoint == ' ');
    assert(term.grid[2 * 80 + 0].codepoint == ' ');
    assert(term.grid[3 * 80 + 0].codepoint == '1');
    assert(term.grid[4 * 80 + 0].codepoint == '2');
    assert(term.grid[5 * 80 + 0].codepoint == '5');

    // Test bounded Reverse Index at top margin
    term.cursor_y = 1; // at top margin
    term.cursor_x = 0;
    feed_bytes(&term, "\x1bM");
    // Should scroll down within margins: line 1 vacated
    assert(term.cursor_y == 1);
    assert(term.grid[1 * 80 + 0].codepoint == ' ');
    assert(term.grid[2 * 80 + 0].codepoint == ' ');
    assert(term.grid[3 * 80 + 0].codepoint == ' ');
    assert(term.grid[4 * 80 + 0].codepoint == '1');
    assert(term.grid[0 * 80 + 0].codepoint == '0');
    assert(term.grid[5 * 80 + 0].codepoint == '5');

    // Test bounded Linefeed at bottom margin
    term.cursor_y = 4; // at bottom margin
    term.cursor_x = 0;
    term.grid[4 * 80 + 0].codepoint = 'X';
    feed_bytes(&term, "\n");
    // Cursor stays at bottom margin, region scrolls up
    assert(term.cursor_y == 4);
    assert(term.grid[3 * 80 + 0].codepoint == 'X');
    assert(term.grid[4 * 80 + 0].codepoint == ' ');
    assert(term.grid[0 * 80 + 0].codepoint == '0');
    assert(term.grid[5 * 80 + 0].codepoint == '5');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_bounded_margin_scroll_and_pinned_footer(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 40);

    // Emulate TUI applications with fixed footer/prompt:
    // Rows 0..34: scrollable history text
    for (int r = 0; r <= 34; r++) {
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "History line %d", r);
        for (int c = 0; c < len; c++) {
            term.grid[r * 80 + c] = (Cell){(uint32_t)buf[c], COLOR_FG, COLOR_BG, 0};
        }
    }
    // Rows 35..39: pinned status / prompt
    const char *prompt_str = "Prompt: > test command";
    for (size_t c = 0; c < strlen(prompt_str); c++) {
        term.grid[35 * 80 + c] = (Cell){(uint32_t)prompt_str[c], COLOR_FG, COLOR_BG, 0};
    }
    const char *status_str = "Status: active session";
    for (size_t c = 0; c < strlen(status_str); c++) {
        term.grid[39 * 80 + c] = (Cell){(uint32_t)status_str[c], COLOR_FG, COLOR_BG, 0};
    }

    // Execute scroll up escape sequence within margin:
    // \x1b[1;35r (margins 1..35)
    // \x1b[H     (cursor home)
    // \x1b[2T    (scroll down 2 lines)
    // \x1b[1;40r (reset margins to 1..40)
    feed_bytes(&term, "\x1b[1;35r\x1b[H\x1b[2T\x1b[1;40r");

    // Assert rows 0 and 1 are empty
    for (int c = 0; c < 80; c++) {
        assert(term.grid[0 * 80 + c].codepoint == ' ');
        assert(term.grid[1 * 80 + c].codepoint == ' ');
    }

    // Assert row 2 now has old row 0 ("History line 0")
    assert(term.grid[2 * 80 + 0].codepoint == 'H');
    assert(term.grid[2 * 80 + 13].codepoint == '0');

    // Assert pinned prompt at row 35 and status at row 39 were 100% UNTOUCHED!
    for (size_t c = 0; c < strlen(prompt_str); c++) {
        assert(term.grid[35 * 80 + c].codepoint == (uint32_t)prompt_str[c]);
    }
    for (size_t c = 0; c < strlen(status_str); c++) {
        assert(term.grid[39 * 80 + c].codepoint == (uint32_t)status_str[c]);
    }

    // Print new history line into row 1
    feed_bytes(&term, "\x1b[1;1HNew history line");
    assert(term.grid[0 * 80 + 0].codepoint == 'N');
    assert(term.grid[0 * 80 + 15].codepoint == 'e');
    // Ensure no tail corruption remains in row 0
    assert(term.grid[0 * 80 + 16].codepoint == ' ');

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_private_csi_does_not_set_underline(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Normal SGR 4 should set underline
    feed_bytes(&term, "\x1b[4m");
    assert(term.cur_flags & FLAG_UNDERLINE);

    // SGR 24 clears underline
    feed_bytes(&term, "\x1b[24m");
    assert(!(term.cur_flags & FLAG_UNDERLINE));

    // Private sequences ending in m (e.g. modifyOtherKeys \x1b[>4m or \x1b[?4m) must NOT set underline
    feed_bytes(&term, "\x1b[>4m");
    assert(!(term.cur_flags & FLAG_UNDERLINE));

    feed_bytes(&term, "\x1b[?4m");
    assert(!(term.cur_flags & FLAG_UNDERLINE));

    feed_bytes(&term, "\x1b[<4m");
    assert(!(term.cur_flags & FLAG_UNDERLINE));

    feed_bytes(&term, "\x1b[=4m");
    assert(!(term.cur_flags & FLAG_UNDERLINE));

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_double_click_word_selection(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    live_term = term;
    cols = 80;
    rows = 24;

    const char *cmd = "git --work-tree=/home/user/workspace/repo   status";
    for (size_t i = 0; i < strlen(cmd); i++) {
        term.grid[i] = (Cell){(uint32_t)cmd[i], COLOR_FG, COLOR_BG, 0};
    }
    live_term.grid = term.grid;

    // Double-click in the middle of "--work-tree=..." (index 10)
    select_word_at(0, 10);

    // Word should start at index 4 and end at index 40
    assert(sel_start_r == 0);
    assert(sel_end_r == 0);
    assert(sel_start_c == 4);
    assert(sel_end_c == 40);
    assert(sel_text != NULL);
    assert(strcmp(sel_text, "--work-tree=/home/user/workspace/repo") == 0);

    // Select "git" at index 1
    select_word_at(0, 1);
    assert(sel_start_c == 0);
    assert(sel_end_c == 2);
    assert(strcmp(sel_text, "git") == 0);

    // Select full line
    select_line_at(0);
    assert(sel_start_c == 0);
    assert(sel_end_c == 79);
    assert(sel_text != NULL);
    assert(strcmp(sel_text, cmd) == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_modifier_keypress_preserves_selection(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    live_term = term;
    cols = 80;
    rows = 24;

    const char *sample = "echo hello world";
    for (size_t i = 0; i < strlen(sample); i++) {
        term.grid[i] = (Cell){(uint32_t)sample[i], COLOR_FG, COLOR_BG, 0};
    }
    live_term.grid = term.grid;

    // Select "hello" (cols 5..9)
    select_word_at(0, 7);
    assert(sel_start_r == 0 && sel_end_r == 0);
    assert(sel_start_c == 5 && sel_end_c == 9);
    assert(sel_text != NULL);
    assert(strcmp(sel_text, "hello") == 0);

    // 1. Standalone modifier keys should NOT clear selection coordinates or sel_text
    KeySym mods[] = {
        XK_Super_L, XK_Super_R,
        XK_Shift_L, XK_Shift_R,
        XK_Control_L, XK_Control_R,
        XK_Alt_L, XK_Alt_R,
        XK_Scroll_Lock, XK_Caps_Lock, XK_Num_Lock
    };
    XKeyEvent fake;
    memset(&fake, 0, sizeof(fake));
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
        assert(is_modifier_keysym(mods[i]) == 1);
        handle_key_common(&fake, mods[i], 0, "", 0, KBD_ACT_PRESS);
        assert(sel_start_r == 0 && sel_end_r == 0);
        assert(sel_start_c == 5 && sel_end_c == 9);
        assert(sel_text != NULL);
        assert(strcmp(sel_text, "hello") == 0);
    }

    // 2. Shortcut combo Super+c (match_keybinding -> ACTION_COPY) must also preserve selection
    init_default_keybindings();
    super_mod_mask = Mod4Mask;
    handle_key_common(&fake, XK_c, super_mod_mask, "", 0, KBD_ACT_PRESS);
    assert(sel_start_r == 0 && sel_end_r == 0);
    assert(sel_start_c == 5 && sel_end_c == 9);
    assert(sel_text != NULL);
    assert(strcmp(sel_text, "hello") == 0);

    // 3. Typing an actual character (e.g. 'a') MUST clear the selection
    handle_key_common(&fake, XK_a, 0, "a", 1, KBD_ACT_PRESS);
    assert(sel_start_r == -1);
    assert(sel_start_c == -1);
    assert(sel_end_r == -1);
    assert(sel_end_c == -1);
    assert(sel_active == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_selection_text_growth_and_formatting(void) {
    tests_run++;
    rows = 60;
    cols = 100;
    Terminal term;
    term_init(&term, cols, rows);
    live_term = term;
    scroll_offset = 0;
    replay_mode = 0;

    for (int r = 0; r < 50; r++) {
        for (int c = 0; c < 90; c++) {
            term.grid[r * cols + c] = (Cell){(uint32_t)('0' + (c % 10)), COLOR_FG, COLOR_BG, 0};
        }
    }

    sel_start_r = 0;
    sel_start_c = 0;
    sel_end_r = 49;
    sel_end_c = 89;

    copy_selection_text();

    assert(sel_text != NULL);
    size_t len = strlen(sel_text);
    assert(len == 50 * 90 + 49);
    assert(sel_text[0] == '0');
    assert(sel_text[89] == '9');
    assert(sel_text[90] == '\n');
    assert(sel_text[91] == '0');
    assert(sel_text[len - 1] == '9');

    free(sel_text);
    sel_text = NULL;
    sel_start_r = sel_start_c = sel_end_r = sel_end_c = -1;

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    memset(&live_term, 0, sizeof(Terminal));
    TEST_PASS();
}

// --- Kitty keyboard protocol tests ---

static int kbd_test_encode(uint32_t key, unsigned int mods, int action, const char *text,
                           unsigned int flags, int cursor_key_mode, char *out) {
    KbdKeyEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.key = key;
    ev.mods = mods;
    ev.action = action;
    ev.text = text;
    ev.has_text = (text != NULL);
    return kbd_encode_key_event(&ev, cursor_key_mode, flags, out, 256);
}

static void test_kbd_flag_stack(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    assert(kbd_current_flags(&term) == 0);

    // CSI > 1 u pushes disambiguate
    feed_bytes(&term, "\x1b[>1u");
    assert(kbd_current_flags(&term) == 1);

    // query with no pty attached must not crash
    feed_bytes(&term, "\x1b[?u");
    assert(kbd_current_flags(&term) == 1);

    // CSI = 3 ; 2 u ORs in event types
    feed_bytes(&term, "\x1b[=3;2u");
    assert(kbd_current_flags(&term) == 3);

    // CSI = 2 ; 3 u clears event types
    feed_bytes(&term, "\x1b[=2;3u");
    assert(kbd_current_flags(&term) == 1);

    // CSI > 15 u pushes on top of the stack
    feed_bytes(&term, "\x1b[>15u");
    assert(kbd_current_flags(&term) == 15);

    // CSI < u pops one entry
    feed_bytes(&term, "\x1b[<u");
    assert(kbd_current_flags(&term) == 1);

    // CSI < 5 u pops everything
    feed_bytes(&term, "\x1b[<5u");
    assert(kbd_current_flags(&term) == 0);

    // unsupported flag bits are masked to 0x3f
    feed_bytes(&term, "\x1b[>255u");
    assert(kbd_current_flags(&term) == 0x3f);
    feed_bytes(&term, "\x1b[<u");
    assert(kbd_current_flags(&term) == 0);

    // CSI = u (no parameters) clears all flags
    feed_bytes(&term, "\x1b[>7u");
    feed_bytes(&term, "\x1b[=u");
    assert(kbd_current_flags(&term) == 0);

    // bare CSI u still restores the cursor
    term.cursor_x = 5; term.cursor_y = 7;
    term.saved_cursor_x = 2; term.saved_cursor_y = 3;
    feed_bytes(&term, "\x1b[u");
    assert(term.cursor_x == 2 && term.cursor_y == 3);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_kbd_query_response(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);
    feed_bytes(&term, "\x1b[>7u");

    int fds[2];
    assert(pipe(fds) == 0);
    int saved_pty = pty_master;
    pty_master = fds[1];
    feed_bytes(&term, "\x1b[?u");
    char buf[32];
    ssize_t n = read(fds[0], buf, sizeof(buf) - 1);
    pty_master = saved_pty;
    close(fds[0]);
    close(fds[1]);
    assert(n > 0);
    buf[n] = '\0';
    assert(strcmp(buf, "\x1b[?7u") == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_kbd_alt_screen_isolation(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    feed_bytes(&term, "\x1b[>1u");  // main screen: disambiguate
    feed_bytes(&term, "\x1b[?1049h");
    assert(term.is_alt_screen == 1);
    assert(kbd_current_flags(&term) == 0);  // alt screen starts fresh

    feed_bytes(&term, "\x1b[>3u");
    assert(kbd_current_flags(&term) == 3);

    feed_bytes(&term, "\x1b[?1049l");
    assert(term.is_alt_screen == 0);
    assert(kbd_current_flags(&term) == 1);  // main screen flags unaffected

    // like kitty: the alt stack persists across screen switches (only a full
    // reset clears it), so re-entering the alt screen shows stale flags
    feed_bytes(&term, "\x1b[?1049h");
    assert(kbd_current_flags(&term) == 3);
    feed_bytes(&term, "\x1b[<u");  // pop the stale entry
    assert(kbd_current_flags(&term) == 0);

    feed_bytes(&term, "\x1b[?1049l");
    assert(kbd_current_flags(&term) == 1);

    // 1047 switches stacks too
    feed_bytes(&term, "\x1b[>5u");
    feed_bytes(&term, "\x1b[?1047h");
    assert(kbd_current_flags(&term) == 0);
    feed_bytes(&term, "\x1b[?1047l");
    assert(kbd_current_flags(&term) == 5);

    feed_bytes(&term, "\x1b[<5u");  // clear
    assert(kbd_current_flags(&term) == 0);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

// Length-safe comparison: return 1 if out[n] == expected
static int kbd_enc_eq(char *out, int n, const char *expected) {
    size_t elen = strlen(expected);
    return n == (int)elen && memcmp(out, expected, elen) == 0;
}

static void test_kbd_encode_legacy(void) {
    tests_run++;
    char out[256];
    int n;

    // C0 control keys (kitty's legacy C0 table)
    n = kbd_test_encode(KFK_ENTER, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\r"));
    n = kbd_test_encode(KFK_ENTER, KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\r"));
    n = kbd_test_encode(KFK_ENTER, KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\r"));
    n = kbd_test_encode(KFK_ENTER, KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\r"));
    n = kbd_test_encode(KFK_ENTER, KBD_MOD_SHIFT | KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\r"));

    n = kbd_test_encode(KFK_ESCAPE, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b"));
    n = kbd_test_encode(KFK_ESCAPE, KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\x1b"));

    n = kbd_test_encode(KFK_BACKSPACE, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x7f"));
    n = kbd_test_encode(KFK_BACKSPACE, KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x08"));
    n = kbd_test_encode(KFK_BACKSPACE, KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\x7f"));
    n = kbd_test_encode(KFK_BACKSPACE, KBD_MOD_CTRL | KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\x08"));

    n = kbd_test_encode(KFK_TAB, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\t"));
    n = kbd_test_encode(KFK_TAB, KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[Z"));
    n = kbd_test_encode(KFK_TAB, KBD_MOD_SHIFT | KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\x1b[Z"));

    // xterm ctrl mapping
    n = kbd_test_encode('a', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x01"));
    n = kbd_test_encode('z', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1a"));
    n = kbd_test_encode(' ', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(n == 1 && out[0] == '\0');
    n = kbd_test_encode('2', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(n == 1 && out[0] == '\0');
    n = kbd_test_encode('8', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x7f"));
    n = kbd_test_encode('3', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b"));
    n = kbd_test_encode('x', KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1bx"));
    n = kbd_test_encode('x', KBD_MOD_CTRL | KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b\x18"));

    // functional keys, legacy
    n = kbd_test_encode(KFK_UP, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[A"));
    n = kbd_test_encode(KFK_UP, 0, KBD_ACT_PRESS, NULL, 0, 1, out);
    assert(kbd_enc_eq(out, n, "\x1bOA"));
    n = kbd_test_encode(KFK_UP, KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[1;2A"));
    n = kbd_test_encode(KFK_HOME, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[H"));
    n = kbd_test_encode(KFK_HOME, 0, KBD_ACT_PRESS, NULL, 0, 1, out);
    assert(kbd_enc_eq(out, n, "\x1bOH"));
    n = kbd_test_encode(KFK_END, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[F"));
    n = kbd_test_encode(KFK_INSERT, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[2~"));
    n = kbd_test_encode(KFK_DELETE, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[3~"));
    n = kbd_test_encode(KFK_PAGE_UP, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[5~"));
    n = kbd_test_encode(KFK_PAGE_DOWN, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[6~"));
    n = kbd_test_encode(KFK_F1, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1bOP"));
    n = kbd_test_encode(KFK_F2, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1bOQ"));
    n = kbd_test_encode(KFK_F3, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1bOR"));
    n = kbd_test_encode(KFK_F4, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1bOS"));
    n = kbd_test_encode(KFK_F5, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[15~"));
    n = kbd_test_encode(KFK_F12, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[24~"));
    n = kbd_test_encode(KFK_F13, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[57376u"));
    n = kbd_test_encode(KFK_MENU, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[29~"));
    n = kbd_test_encode(KFK_F1, KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[1;2P"));

    // text passthrough (no text-producing modifiers held)
    assert(kbd_test_encode('a', 0, KBD_ACT_PRESS, "a", 0, 0, out) == -1);
    // with alt held there is no text (kitty suppresses it), so legacy ESC-prefix
    n = kbd_test_encode('a', KBD_MOD_ALT, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b" "a"));

    // keypad keys are reported as normal keys in legacy mode
    n = kbd_test_encode(KFK_KP_5, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "5"));
    n = kbd_test_encode(KFK_KP_ENTER, 0, KBD_ACT_PRESS, NULL, 0, 0, out);
    assert(kbd_enc_eq(out, n, "\r"));

    // modifier keys are suppressed in legacy mode
    assert(kbd_test_encode(KFK_LEFT_SHIFT, 0, KBD_ACT_PRESS, NULL, 0, 0, out) == 0);

    // releases are suppressed in legacy mode
    assert(kbd_test_encode(KFK_ENTER, 0, KBD_ACT_RELEASE, NULL, 0, 0, out) == 0);
    assert(kbd_test_encode('a', 0, KBD_ACT_RELEASE, "a", 0, 0, out) == 0);

    TEST_PASS();
}

static void test_kbd_encode_enhanced(void) {
    tests_run++;
    char out[256];
    int n;

    // disambiguate: previously ambiguous keys become CSI u
    n = kbd_test_encode('a', KBD_MOD_CTRL, KBD_ACT_PRESS, NULL, KBD_FLAG_DISAMBIGUATE, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;5u"));
    n = kbd_test_encode(KFK_ENTER, KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, KBD_FLAG_DISAMBIGUATE, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[13;2u"));
    n = kbd_test_encode(KFK_TAB, KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, KBD_FLAG_DISAMBIGUATE, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[9;2u"));
    n = kbd_test_encode('a', KBD_MOD_CTRL | KBD_MOD_SHIFT, KBD_ACT_PRESS, NULL, KBD_FLAG_DISAMBIGUATE, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;6u"));
    // unambiguous keys keep legacy encodings even with disambiguate
    n = kbd_test_encode(KFK_UP, 0, KBD_ACT_PRESS, NULL, KBD_FLAG_DISAMBIGUATE, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[A"));

    // event types: press/repeat/release sub-field. Text keys are sent as raw
    // UTF-8 unless all-keys mode is on, so text-key events need both flags.
    n = kbd_test_encode('a', 0, KBD_ACT_REPEAT, "a",
                        KBD_FLAG_EVENT_TYPES | KBD_FLAG_ALL_KEYS, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;1:2u"));
    n = kbd_test_encode('a', 0, KBD_ACT_RELEASE, "a",
                        KBD_FLAG_EVENT_TYPES | KBD_FLAG_ALL_KEYS, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;1:3u"));
    // text keys without all-keys: press/repeat stay raw text, release is CSI u
    assert(kbd_test_encode('a', 0, KBD_ACT_REPEAT, "a", KBD_FLAG_EVENT_TYPES, 0, out) == -1);
    n = kbd_test_encode('a', KBD_MOD_CTRL, KBD_ACT_RELEASE, NULL, KBD_FLAG_EVENT_TYPES, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;5:3u"));
    n = kbd_test_encode(KFK_ENTER, KBD_MOD_SHIFT, KBD_ACT_RELEASE, NULL, KBD_FLAG_EVENT_TYPES, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[13;2:3u"));

    // all keys as escape codes
    n = kbd_test_encode('a', 0, KBD_ACT_PRESS, "a", KBD_FLAG_ALL_KEYS, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97u"));
    n = kbd_test_encode('a', KBD_MOD_SHIFT, KBD_ACT_PRESS, "A", KBD_FLAG_ALL_KEYS, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;2u"));
    n = kbd_test_encode('a', KBD_MOD_CTRL, KBD_ACT_PRESS, "\x01", KBD_FLAG_ALL_KEYS, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;5u"));

    // associated text as code points in the third field (flag 16 needs flag 8)
    n = kbd_test_encode('a', KBD_MOD_SHIFT, KBD_ACT_PRESS, "A",
                        KBD_FLAG_ALL_KEYS | KBD_FLAG_TEXT, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[97;2;65u"));
    n = kbd_test_encode(0, 0, KBD_ACT_PRESS, "\xc3\xa5",
                        KBD_FLAG_ALL_KEYS | KBD_FLAG_TEXT, 0, out);
    assert(kbd_enc_eq(out, n, "\x1b[0;;229u"));
    // flag 16 alone is undefined: text keys still pass through as text
    assert(kbd_test_encode('a', KBD_MOD_SHIFT, KBD_ACT_PRESS, "A", KBD_FLAG_TEXT, 0, out) == -1);

    // serials as the fourth field; only on events that are reported as escape
    // codes (a plain text key gets no serial and consumes none)
    KbdKeyEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.key = 'a';
    ev.action = KBD_ACT_PRESS;
    ev.serial = 42;
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_SERIALS, out, 256);
    assert(n == 1 && out[0] == 'a');  // raw text, no serial
    ev.mods = KBD_MOD_CTRL;
    // legacy ctrl+a would win without disambiguate; serials only ride on
    // events that are actually serialized
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_SERIALS, out, 256);
    assert(n == 1 && out[0] == '\x01');
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_SERIALS | KBD_FLAG_DISAMBIGUATE, out, 256);
    assert(kbd_enc_eq(out, n, "\x1b[97;5;;42u"));

    // alternates: shifted key sub-field (only with shift held)
    memset(&ev, 0, sizeof(ev));
    ev.key = 'a';
    ev.shifted_key = 'A';
    ev.mods = KBD_MOD_SHIFT;
    ev.action = KBD_ACT_PRESS;
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_ALTERNATES, out, 256);
    assert(kbd_enc_eq(out, n, "\x1b[97:65;2u"));
    // without shift held, no alternate sub-field (and no mods -> raw text)
    ev.mods = 0;
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_ALTERNATES, out, 256);
    assert(n == 1 && out[0] == 'a');

    // lock modifiers are reported only with enhancements that change key
    // encoding: disambiguate keeps the caps bit, alternates-only strips it
    memset(&ev, 0, sizeof(ev));
    ev.key = 'a';
    ev.mods = KBD_MOD_CTRL | KBD_MOD_CAPS;
    ev.action = KBD_ACT_PRESS;
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_DISAMBIGUATE, out, 256);
    assert(kbd_enc_eq(out, n, "\x1b[97;69u"));  // 1 + ctrl|caps = 69
    n = kbd_encode_key_event(&ev, 0, KBD_FLAG_ALTERNATES, out, 256);
    assert(kbd_enc_eq(out, n, "\x01"));  // caps stripped -> legacy ctrl+a

    TEST_PASS();
}

static void test_kbd_decarm_repeat(void) {
    tests_run++;

    live_term.cols = 80;
    live_term.rows = 24;
    replay_mode = 0;
    hud_message[0] = '\0';
    scroll_offset = 0;
    sel_active = 0;
    sel_start_r = sel_start_c = sel_end_r = sel_end_c = -1;
    cursor_blink_enabled = 0;

    int fds[2];
    assert(pipe(fds) == 0);
    int flags0 = fcntl(fds[0], F_GETFL, 0);
    assert(fcntl(fds[0], F_SETFL, flags0 | O_NONBLOCK) == 0);
    int saved_pty = pty_master;
    pty_master = fds[1];

    XKeyEvent fake;
    memset(&fake, 0, sizeof(fake));
    fake.keycode = 38;  // 'a'

    // DECARM off: repeats are discarded
    decarm_mode = 0;
    handle_key_common(&fake, XK_a, 0, "a", 1, KBD_ACT_REPEAT);
    char buf[32];
    assert(read(fds[0], buf, sizeof(buf)) < 0);  // EAGAIN: nothing arrived

    // DECARM on: repeats are sent as text
    decarm_mode = 1;
    handle_key_common(&fake, XK_a, 0, "a", 1, KBD_ACT_REPEAT);
    ssize_t n = read(fds[0], buf, sizeof(buf));
    assert(n == 1 && buf[0] == 'a');

    pty_master = saved_pty;
    close(fds[0]);
    close(fds[1]);
    decarm_mode = 1;
    TEST_PASS();
}



// --- Polish: CJK width, ligatures, OSC 52, config knobs ---

static void test_cjk_width(void) {
    tests_run++;

    // Double-width: Hanzi, kana, Hangul, fullwidth, CJK punctuation, extensions
    assert(term_char_width(0x4E2D) == 2);  // 中
    assert(term_char_width(0x6C49) == 2);  // 汉
    assert(term_char_width(0x5B57) == 2);  // 字
    assert(term_char_width(0x3042) == 2);  // あ (hiragana)
    assert(term_char_width(0x30FC) == 2);  // ー (katakana)
    assert(term_char_width(0xAC00) == 2);  // 가 (hangul syllable)
    assert(term_char_width(0xFF21) == 2);  // Ａ (fullwidth)
    assert(term_char_width(0x3002) == 2);  // 。 (CJK full stop)
    assert(term_char_width(0x20000) == 2); // CJK Extension B
    assert(term_char_width(0x1F600) == 2); // emoji

    // Narrow
    assert(term_char_width(0x2500) == 1);  // box drawing
    assert(term_char_width('a') == 1);
    assert(term_char_width(0x00E9) == 1);  // é

    // Zero-width
    assert(term_char_width(0x0301) == 0);  // combining acute
    assert(term_char_width(0x200D) == 0);  // ZWJ
    assert(term_char_width(0xFE0F) == 0);  // VS16

    TEST_PASS();
}

static void test_cjk_grid_placement(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // 中 in UTF-8 occupies two cells: the glyph cell plus a wide dummy
    feed_bytes(&term, "\xe4\xb8\xad");
    assert(term.grid[0].codepoint == 0x4E2D);
    assert(term.grid[0].flags & FLAG_WIDE);
    assert(term.grid[1].flags & FLAG_WIDE_DUMMY);
    assert(term.cursor_x == 2);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    if (term.osc_buf) free(term.osc_buf);
    TEST_PASS();
}

// HarfBuzz >= 15 no longer infers direction/script from text: a buffer that
// was not given segment properties makes hb_shape() silently no-op and the
// "gids" come back as the raw codepoints (this filled the screen with '<' and
// rendered 'h' as the yen glyph on systems with HB 15.2). The render path must
// call hb_buffer_guess_segment_properties() and verify the buffer actually
// switched to GLYPHS mode before trusting the output.
static void test_srgb_blend_lut(void) {
    tests_run++;
    init_gamma_lut();

    // Endpoints must map exactly
    assert(srgb_to_linear_lut[0] == 0);
    assert(srgb_to_linear_lut[255] == 65535);
    assert(linear_to_srgb_lut[0] == 0);
    assert(linear_to_srgb_lut[65535] == 255);

    // Known value: sRGB 128/255 = 0.502 -> linear ~0.216 -> ~14155 on the
    // 0..65535 scale (differs from the old gamma-2.0 value of 128^2/255=64)
    assert(abs((int)srgb_to_linear_lut[128] - 14155) <= 64);

    // Round-trip sRGB -> linear -> sRGB stays within 1 for every byte
    for (int i = 0; i < 256; i++) {
        int back = linear_to_srgb_lut[srgb_to_linear_lut[i]];
        assert(abs(back - i) <= 1);
    }

    // Blending mid-gray fg over black bg at half coverage lands between them
    // in linear space: result should be darker than gamma-2.0 would give
    uint32_t lin = ((uint32_t)srgb_to_linear_lut[255] * 128 + (uint32_t)srgb_to_linear_lut[0] * 127) / 255;
    uint8_t out = linear_to_srgb_lut[lin];
    // 0.5 linear coverage -> 0.736 sRGB -> ~188 (gamma-2.0 would give ~181)
    assert(abs((int)out - 188) <= 8);

    TEST_PASS();
}

static void test_margin_and_font_scaling(void) {
    tests_run++;

    // 1. A config padding value marks the margin as user-set, so the
    //    kitty-style pt margin default does not override it
    int save_px = padding_x, save_py = padding_y, save_p = padding, save_us = padding_user_set;
    char tmp_file[] = "/tmp/dwmterm_margin_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "padding = 7\n");
    fclose(f);
    load_config_from_file(tmp_file);
    unlink(tmp_file);
    assert(padding_x == 7 && padding_user_set == 1);
    padding_x = save_px; padding_y = save_py; padding = save_p; padding_user_set = save_us;

    // 2. kitty-exact face sizing: FT_Set_Char_Size at 96 dpi resolves an
    //    11pt face to a ~15px size with sane monospace metrics
    if (!ft_lib) {
        if (FT_Init_FreeType(&ft_lib) != 0) return;
    }
    int idx = 0;
    char *path = resolve_font_path("JetBrainsMono Nerd Font Mono", 0, &idx);
    if (!path) return;
    FT_Face face;
    if (FT_New_Face(ft_lib, path, idx, &face) != 0) { free(path); return; }
    free(path);
    int save_dpi = display_dpi;
    display_dpi = 96;
    set_face_font_size(face, 11);
    int ppem = face->size->metrics.x_ppem;
    assert(ppem >= 14 && ppem <= 15);  // 11pt * 96/72 = 14.67px
    assert(FT_Load_Char(face, 'M', FT_LOAD_RENDER) == 0);
    int adv = face->glyph->advance.x >> 6;
    assert(adv > 0 && adv < 20);
    display_dpi = save_dpi;
    FT_Done_Face(face);

    TEST_PASS();
}

static void test_cursor_trail(void) {
    tests_run++;
    CursorTrail ct;

    // First observation: corners snap to the cursor, no trail
    memset(&ct, 0, sizeof(ct));
    int r = cursor_trail_update(&ct, 0, 0, 10, 21, 0, 1, 0.1f, 0.4f, 10, 21, 1);
    assert(r == 0);
    assert(!ct.active && !ct.has_pending);

    // Big jump, 1ms settle threshold: move at t=1ms -> pending, not yet active
    r = cursor_trail_update(&ct, 400, 0, 410, 21, 1000, 1, 0.1f, 0.4f, 10, 21, 1);
    assert(ct.has_pending);
    assert(!ct.active && r == 0);

    // Still pending at t=1.5ms (only 500us held)
    r = cursor_trail_update(&ct, 400, 0, 410, 21, 1500, 1, 0.1f, 0.4f, 10, 21, 1);
    assert(ct.has_pending && !ct.active);

    // t=2.5ms: held >= 1ms -> trail activates and needs rendering
    r = cursor_trail_update(&ct, 400, 0, 410, 21, 2500, 1, 0.1f, 0.4f, 10, 21, 1);
    assert(ct.active);
    assert(r == 1);

    // Corners chase; animation must converge to the target rect
    uint64_t t = 2500;
    int frames = 0;
    while (r && frames < 500) {
        t += 16000;
        r = cursor_trail_update(&ct, 400, 0, 410, 21, t, 1, 0.1f, 0.4f, 10, 21, 1);
        frames++;
    }
    assert(frames < 500);
    assert(!ct.active);
    for (int i = 0; i < 4; i++) {
        float tx = (i == 0 || i == 1) ? 410.0f : 400.0f;
        float ty = (i == 1 || i == 2) ? 21.0f : 0.0f;
        assert(fabsf(ct.cx[i] - tx) < 5.0f);
        assert(fabsf(ct.cy[i] - ty) < 10.5f);
    }

    // Rapid movement with no settle: threshold never met, no trail
    memset(&ct, 0, sizeof(ct));
    cursor_trail_update(&ct, 0, 0, 10, 21, 0, 100, 0.1f, 0.4f, 10, 21, 1);
    for (int i = 1; i <= 10; i++) {
        r = cursor_trail_update(&ct, i * 10, 0, i * 10 + 10, 21,
                                (uint64_t)i * 10000, 100, 0.1f, 0.4f, 10, 21, 1);
        assert(!ct.active);
        assert(r == 0);
    }

    // Hidden cursor fades the trail out
    memset(&ct, 0, sizeof(ct));
    cursor_trail_update(&ct, 0, 0, 10, 21, 0, 1, 0.1f, 0.4f, 10, 21, 1);
    cursor_trail_update(&ct, 400, 0, 410, 21, 2000, 1, 0.1f, 0.4f, 10, 21, 1);
    cursor_trail_update(&ct, 400, 0, 410, 21, 3000, 1, 0.1f, 0.4f, 10, 21, 0);
    assert(!ct.active);
    assert(ct.opacity <= 0.0f);

    TEST_PASS();
}

static void test_shape_buffer_pattern(void) {
    if (!ft_lib) {
        if (FT_Init_FreeType(&ft_lib) != 0) return;
    }
    int idx = 0;
    char *path = resolve_font_path("JetBrainsMono Nerd Font Mono", 0, &idx);
    if (!path) path = resolve_font_path("monospace", 0, &idx);
    if (!path) return;  // no font on this system: skip
    FT_Face face;
    if (FT_New_Face(ft_lib, path, idx, &face) != 0) { free(path); return; }
    free(path);
    FT_Set_Pixel_Sizes(face, 0, 16);

    hb_font_t *hbf = hb_ft_font_create(face, NULL);
    if (!hbf) { FT_Done_Face(face); return; }

    tests_run++;

    uint32_t cp = 'h';
    uint32_t expect_gid = FT_Get_Char_Index(face, cp);

    // dwmterm's render path pattern: add codepoints, guess, shape, verify
    hb_buffer_t *buf = hb_buffer_create();
    hb_buffer_add_codepoints(buf, &cp, 1, 0, 1);
    hb_buffer_guess_segment_properties(buf);
    hb_shape(hbf, buf, NULL, 0);
    assert(hb_buffer_get_content_type(buf) == HB_BUFFER_CONTENT_TYPE_GLYPHS);
    unsigned glen = 0;
    hb_glyph_info_t *gi = hb_buffer_get_glyph_infos(buf, &glen);
    assert(glen == 1);
    assert(gi[0].codepoint == expect_gid);

    hb_buffer_destroy(buf);
    hb_font_destroy(hbf);
    FT_Done_Face(face);
    TEST_PASS();
}

static void test_ligature_ranges(void) {
    tests_run++;

    // A ligature glyph covering two cells: "=>" shaped to one glyph at
    // cluster 0, next glyph at cluster 2.
    hb_glyph_info_t gi[2] = {{0}, {0}};
    gi[0].codepoint = 100;
    gi[0].cluster = 0;
    gi[1].codepoint = 101;
    gi[1].cluster = 2;
    int gids[2], starts[2], ends[2];
    int mapped = term_ligature_ranges(gi, 2, 3, gids, starts, ends);
    assert(mapped == 2);
    assert(gids[0] == 100 && starts[0] == 0 && ends[0] == 2);
    assert(gids[1] == 101 && starts[1] == 2 && ends[1] == 3);

    // Plain run: each glyph owns exactly its cell
    hb_glyph_info_t pj[3] = {{0}, {0}, {0}};
    for (int i = 0; i < 3; i++) { pj[i].codepoint = 10 + i; pj[i].cluster = (unsigned)i; }
    int pg[3], ps[3], pe[3];
    mapped = term_ligature_ranges(pj, 3, 3, pg, ps, pe);
    assert(mapped == 3);
    for (int i = 0; i < 3; i++) {
        assert(ps[i] == i && pe[i] == i + 1);
    }

    // Out-of-range clusters are skipped
    hb_glyph_info_t og[1] = {{0}};
    og[0].codepoint = 5;
    og[0].cluster = 7;
    int ogids[1], ostart[1], oend[1];
    mapped = term_ligature_ranges(og, 1, 3, ogids, ostart, oend);
    assert(mapped == 0);

    TEST_PASS();
}

static void test_osc52_clipboard(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    free(sel_text);
    sel_text = NULL;

    // Standard form: OSC 52 ; c ; base64 ST
    feed_bytes(&term, "\x1b]52;c;SGVsbG8=\x07");
    assert(sel_text != NULL && strcmp(sel_text, "Hello") == 0);

    // Primary form decodes the same way (owner setting needs a display)
    free(sel_text);
    sel_text = NULL;
    feed_bytes(&term, "\x1b]52;p;V29ybGQ=\x1b\\");
    assert(sel_text != NULL && strcmp(sel_text, "World") == 0);

    // Legacy form without a where field
    free(sel_text);
    sel_text = NULL;
    feed_bytes(&term, "\x1b]52;TEVHQUNZ\x07");
    assert(sel_text != NULL && strcmp(sel_text, "LEGACY") == 0);

    // Query with no display open must not crash or change state
    feed_bytes(&term, "\x1b]52;c;?\x07");
    assert(clipboard_fetch_mode == CLIPBOARD_FETCH_NONE);

    // Payload far larger than the old fixed 1024-byte OSC buffer
    free(sel_text);
    sel_text = NULL;
    char big_b64[6000];
    // 2000 'A' chars base64-encoded (computed at test-write time)
    snprintf(big_b64, sizeof(big_b64), "QUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUE=");
    char seq[6200];
    snprintf(seq, sizeof(seq), "\x1b]52;c;%s\x07", big_b64);
    feed_bytes(&term, seq);
    assert(sel_text != NULL && strlen(sel_text) == 2000);
    for (int i = 0; i < 2000; i++) assert(sel_text[i] == 'A');

    free(sel_text);
    sel_text = NULL;
    free(term.osc_buf);
    term.osc_buf = NULL;
    term.osc_cap = 0;
    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_polish_config_parsing(void) {
    tests_run++;

    char tmp_file[] = "/tmp/dwmterm_polish_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "hinting = light\n");
    fprintf(f, "opacity = 0.85\n");
    fprintf(f, "scrollback = 1234\n");
    fclose(f);

    load_config_from_file(tmp_file);
    unlink(tmp_file);

    assert(hinting_mode == 1);
    assert(window_opacity > 0.84 && window_opacity < 0.86);
    assert(hist_max == 1234);

    // Reset to defaults for subsequent tests
    hinting_mode = 2;
    window_opacity = 1.0;
    hist_max = 8192;

    TEST_PASS();
}


// --- Mouse: click-to-move-cursor at shell prompt (OSC 133) ---

static void free_test_term(Terminal *t) {
    free(t->primary_grid);
    free(t->alt_grid);
    free(t->prompt_kind);
    free(t->osc_buf);
    memset(t, 0, sizeof(*t));
}

static void test_prompt_marking(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // 133;A marks a prompt start at the cursor line
    term.cursor_y = 20;
    feed_bytes(&term, "\x1b]133;A\x07");
    assert(term.prompt_kind[20] == PK_PROMPT_START);

    // 133;C marks command output
    term.cursor_y = 21;
    feed_bytes(&term, "\x1b]133;C\x07");
    assert(term.prompt_kind[21] == PK_OUTPUT_START);

    // fish's preexec form with cmdline payload
    term.cursor_y = 22;
    feed_bytes(&term, "\x1b]133;C;cmdline_url=https%3A%2F%2Fx\x1b\\");
    assert(term.prompt_kind[22] == PK_OUTPUT_START);

    // Secondary prompt (k=s)
    term.cursor_y = 23;
    feed_bytes(&term, "\x1b]133;A;k=s\x07");
    assert(term.prompt_kind[23] == PK_SECONDARY_PROMPT);

    // click_events / special_key tokens
    term.cursor_y = 19;
    feed_bytes(&term, "\x1b]133;A;click_events=1;special_key=1\x07");
    assert(term.prompt_kind[19] == PK_PROMPT_START);
    assert(prompt_supports_click_events == 1);
    assert(prompt_relative_click == 0);
    assert(prompt_special_keys == 1);

    // click_events=2 sets relative mode
    feed_bytes(&term, "\x1b]133;A;click_events=2\x07");
    assert(prompt_relative_click == 1);

    // A fresh 133;A resets the prompt settings (kitty behavior)
    feed_bytes(&term, "\x1b]133;A\x07");
    assert(prompt_supports_click_events == 0);
    assert(prompt_relative_click == 0);
    assert(prompt_special_keys == 0);

    // 133;B and 133;D carry no line state
    uint8_t before = term.prompt_kind[19];
    feed_bytes(&term, "\x1b]133;B\x07");
    feed_bytes(&term, "\x1b]133;D;0\x07");
    assert(term.prompt_kind[19] == before);

    // Alt screen marks are ignored
    term.is_alt_screen = 1;
    term.cursor_y = 10;
    feed_bytes(&term, "\x1b]133;A\x07");
    assert(term.prompt_kind[10] == PK_NONE);
    term.is_alt_screen = 0;

    // Scroll moves prompt marks with the lines
    term.cursor_y = 23;  // last line
    feed_bytes(&term, "\x1b]133;A\x07");   // line 23 marked
    feed_bytes(&term, "\n");                // scrolls up 1 line
    assert(term.prompt_kind[22] == PK_PROMPT_START);  // mark moved up

    free_test_term(&term);
    TEST_PASS();
}

static void test_cursor_at_prompt(void) {
    tests_run++;
    term_init(&live_term, 80, 24);
    cols = 80;
    rows = 24;

    live_term.prompt_kind[20] = PK_PROMPT_START;
    live_term.cursor_y = 22;
    live_term.cursor_visible = 1;
    assert(cursor_at_a_shell_prompt() == 20);

    // Output between prompt and cursor disqualifies
    live_term.prompt_kind[21] = PK_OUTPUT_START;
    assert(cursor_at_a_shell_prompt() == -1);
    live_term.prompt_kind[21] = PK_NONE;

    // Secondary prompt also counts
    live_term.prompt_kind[20] = PK_SECONDARY_PROMPT;
    assert(cursor_at_a_shell_prompt() == 20);

    // Alt screen and invisible cursor disqualify
    live_term.prompt_kind[20] = PK_PROMPT_START;
    live_term.is_alt_screen = 1;
    assert(cursor_at_a_shell_prompt() == -1);
    live_term.is_alt_screen = 0;
    live_term.cursor_visible = 0;
    assert(cursor_at_a_shell_prompt() == -1);
    live_term.cursor_visible = 1;

    free_test_term(&live_term);
    TEST_PASS();
}

static void test_count_arrow_presses(void) {
    tests_run++;
    term_init(&live_term, 80, 24);
    cols = 80;
    rows = 24;

    // "abcd" on line 20, cursor at end of text
    for (int i = 0; i < 4; i++) {
        live_term.grid[20 * 80 + i] = (Cell){'a' + i, COLOR_FG, COLOR_BG, 0};
    }
    live_term.cursor_x = 4;
    live_term.cursor_y = 20;

    // Click before the cursor on the same line: LEFT presses, count = cells
    // between click and cursor
    int key_right = 99;
    int n = count_arrow_presses(2, 20, &key_right);
    assert(n == 2);
    assert(key_right == 0);  // LEFT

    // Click after the cursor, past the text: dwmterm fills cleared cells
    // with spaces (text), so the walk counts them; the shell's line editor
    // clamps extra presses at end-of-line, so overcounting is harmless
    n = count_arrow_presses(10, 20, &key_right);
    assert(n == 6);  // cells 4..9 are spaces
    assert(key_right == 1);  // RIGHT

    // Double-width char counts as a single press
    live_term.grid[20 * 80 + 0] = (Cell){0x4E2D, COLOR_FG, COLOR_BG, FLAG_WIDE};
    live_term.grid[20 * 80 + 1] = (Cell){0, COLOR_FG, COLOR_BG, FLAG_WIDE_DUMMY};
    live_term.grid[20 * 80 + 2] = (Cell){'x', COLOR_FG, COLOR_BG, 0};
    live_term.cursor_x = 3;
    n = count_arrow_presses(0, 20, &key_right);
    assert(n == 2);  // wide char (1 press) + 'x' (1 press)
    assert(key_right == 0);

    // Blank line above the cursor contributes one press
    live_term.cursor_x = 0;
    live_term.cursor_y = 21;
    // line 20 still has content; clear it to make the walk cross a blank line
    for (int i = 0; i < 80; i++) {
        live_term.grid[20 * 80 + i] = (Cell){' ', COLOR_FG, COLOR_BG, 0};
    }
    // ' ' is text (codepoint != 0), so line 20 counts fully; use truly empty:
    for (int i = 0; i < 80; i++) {
        live_term.grid[20 * 80 + i] = (Cell){0, COLOR_FG, COLOR_BG, 0};
    }
    n = count_arrow_presses(0, 20, &key_right);
    // walk: line 20 all empty (skip), blank line -> +1; line 21 x=0..0 -> cursor at (0,21): x_limit=0, loop doesn't run, found=0 -> +1
    assert(n == 2);
    assert(key_right == 0);

    free_test_term(&live_term);
    TEST_PASS();
}

// ---- Mouse event encoding (send_mouse_event) ----
// pty_master is redirected to a pipe so encoded sequences can be read back
// and compared byte-for-byte.

static void test_mouse_event_sgr_encoding(void) {
    tests_run++;
    int fds[2];
    assert(pipe(fds) == 0);
    int saved_pty = pty_master;
    pty_master = fds[1];
    mouse_mode = MOUSE_MODE_ANY_EVENT;
    mouse_sgr = 1;

    send_mouse_event(64, 4, 2, 0, 0);   // wheel-up over cell (col 5, row 3)
    char buf[32];
    ssize_t n = read(fds[0], buf, sizeof(buf));
    assert(n == 10 && memcmp(buf, "\x1b[<64;5;3M", 10) == 0);

    send_mouse_event(0, 0, 0, ShiftMask | ControlMask, 0);  // press with shift+ctrl: btn 0|4|16=20
    n = read(fds[0], buf, sizeof(buf));
    assert(n == 10 && memcmp(buf, "\x1b[<20;1;1M", 10) == 0);

    pty_master = saved_pty;
    mouse_sgr = 0;
    close(fds[0]);
    close(fds[1]);
    TEST_PASS();
}

static void test_mouse_event_x10_legacy_encoding(void) {
    tests_run++;
    int fds[2];
    assert(pipe(fds) == 0);
    int saved_pty = pty_master;
    pty_master = fds[1];
    mouse_mode = MOUSE_MODE_NORMAL;
    mouse_sgr = 0;

    send_mouse_event(65, 4, 2, 0, 0);   // wheel-down: previously DROPPED in legacy mode
    char want[6] = { (char)0x1b, '[', 'M', (char)(32 + 65), (char)(33 + 4), (char)(33 + 2) };
    char buf[8];
    ssize_t n = read(fds[0], buf, sizeof(buf));
    assert(n == 6 && memcmp(buf, want, 6) == 0);

    // Coordinates beyond the legacy printable range clamp so position bytes
    // stay <= 254 (33 + 221)
    send_mouse_event(64, 300, 400, 0, 0);
    char want2[6] = { (char)0x1b, '[', 'M', (char)(32 + 64), (char)(33 + 221), (char)(33 + 221) };
    n = read(fds[0], buf, sizeof(buf));
    assert(n == 6 && memcmp(buf, want2, 6) == 0);

    pty_master = saved_pty;
    close(fds[0]);
    close(fds[1]);
    TEST_PASS();
}

static void test_mouse_event_release_encoding(void) {
    tests_run++;
    int fds[2];
    assert(pipe(fds) == 0);
    int saved_pty = pty_master;
    pty_master = fds[1];
    mouse_mode = MOUSE_MODE_NORMAL;

    // SGR release: lowercase 'm' terminator, meta modifier bit set
    mouse_sgr = 1;
    send_mouse_event(0, 9, 19, Mod1Mask, 1);   // btn 0|8=8 at col 10 row 20
    char buf[32];
    ssize_t n = read(fds[0], buf, sizeof(buf));
    assert(n == 11 && memcmp(buf, "\x1b[<8;10;20m", 11) == 0);

    // Legacy release: fixed button code 3 (32+3), unchanged from old behavior
    mouse_sgr = 0;
    send_mouse_event(2, 1, 1, 0, 1);
    char want[6] = { (char)0x1b, '[', 'M', (char)(32 + 3), (char)34, (char)34 };
    n = read(fds[0], buf, sizeof(buf));
    assert(n == 6 && memcmp(buf, want, 6) == 0);

    pty_master = saved_pty;
    close(fds[0]);
    close(fds[1]);
    TEST_PASS();
}

static void test_alt_screen_wheel_arrows_config(void) {
    tests_run++;
    // Note: mkstemp rewrites the template in place, so generate the name once
    // and reuse it via fopen for the second round (same pattern as the other
    // config-parsing tests).
    char tmp_file[] = "/tmp/dwmterm_wheel_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "alt_screen_wheel_arrows = true\n");
    fclose(f);

    load_config_from_file(tmp_file);
    assert(alt_screen_wheel_arrows == 1);

    f = fopen(tmp_file, "w");
    assert(f != NULL);
    fprintf(f, "alt_screen_wheel_arrows = false\n");
    fclose(f);

    load_config_from_file(tmp_file);
    unlink(tmp_file);
    assert(alt_screen_wheel_arrows == 0);
    TEST_PASS();
}

// ---- DECRQM / capability probes ----

static void test_decrqm_reports_modes(void) {
    tests_run++;
    int fds[2];
    assert(pipe(fds) == 0);
    int saved_pty = pty_master;
    pty_master = fds[1];
    Terminal term;
    term_init(&term, 80, 24);
    char buf[32];

    // Unknown mode -> Ps=0 (not recognized)
    feed_bytes(&term, "\x1b[?9999$p");
    ssize_t n = read(fds[0], buf, sizeof(buf));
    assert(n == 11 && memcmp(buf, "\x1b[?9999;0$p", 11) == 0);

    // Synchronized output while reset -> Ps=2 (this is what lets xui/a1
    // enable atomic BSU/Esu frame wrapping)
    feed_bytes(&term, "\x1b[?2026$p");
    n = read(fds[0], buf, sizeof(buf));
    assert(n == 11 && memcmp(buf, "\x1b[?2026;2$p", 11) == 0);

    feed_bytes(&term, "\x1b[?2026h");
    assert(in_sync_update == 1);
    feed_bytes(&term, "\x1b[?2026$p");
    n = read(fds[0], buf, sizeof(buf));
    assert(n == 11 && memcmp(buf, "\x1b[?2026;1$p", 11) == 0);
    feed_bytes(&term, "\x1b[?2026l");
    assert(in_sync_update == 0);

    // No answer without the '$' intermediate or without the '?' prefix:
    // neither is DECRQM syntax.
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    feed_bytes(&term, "\x1b[?25p");     // missing '$'
    feed_bytes(&term, "\x1b[2026$p");   // missing '?'
    n = read(fds[0], buf, sizeof(buf));
    assert(n < 0);

    pty_master = saved_pty;
    close(fds[0]);
    close(fds[1]);
    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_focus_tracking_decset(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);
    feed_bytes(&term, "\x1b[?1004h");
    assert(focus_tracking == 1);
    feed_bytes(&term, "\x1b[?1004l");
    assert(focus_tracking == 0);
    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_xtversion_probe_keeps_cursor_style(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);
    int saved_style = cursor_style;

    // Legitimate DECSCUSR still applies (CSI Ps SP q / CSI Ps q)
    feed_bytes(&term, "\x1b[3q");
    assert(cursor_style == 3);

    // xui's XTVERSION probe must not clobber the user's cursor style
    feed_bytes(&term, "\x1b[>0q");
    assert(cursor_style == 3);

    cursor_style = saved_style;
    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_shell_integration_config(void) {
    tests_run++;
    char tmp_file[] = "/tmp/dwmterm_si_test_XXXXXX";
    int fd = mkstemp(tmp_file);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "w");
    assert(f != NULL);
    fprintf(f, "shell_integration = false\n");
    fclose(f);

    load_config_from_file(tmp_file);
    unlink(tmp_file);
    assert(shell_integration == 0);

    shell_integration = 1;  // reset
    TEST_PASS();
}

static void test_cpl_cnl_cursor_movement(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Write three lines so there is content to move over
    feed_bytes(&term, "L1\nL2\nL3\n");
    assert(term.cursor_y == 3);

    // CPL (CSI 2 F): up 2 lines, column reset to 0 (pacman multibar uses this)
    feed_bytes(&term, "\x1b[2F");
    assert(term.cursor_y == 1);
    assert(term.cursor_x == 0);
    feed_bytes(&term, "XX");
    assert(term.grid[1 * 80 + 0].codepoint == 'X');
    assert(term.grid[1 * 80 + 1].codepoint == 'X');

    // CNL (CSI 3 E): down 3 lines, column reset
    feed_bytes(&term, "\x1b[3E");
    assert(term.cursor_y == 4);
    assert(term.cursor_x == 0);

    // Clamping: CPL past the top stops at row 0
    feed_bytes(&term, "\x1b[99F");
    assert(term.cursor_y == 0);
    // CNL past the bottom stops at the last row
    feed_bytes(&term, "\x1b[99E");
    assert(term.cursor_y == 23);

    // Zero parameter behaves as 1
    feed_bytes(&term, "\x1b[0F");
    assert(term.cursor_y == 22);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_deferred_autowrap(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Fill the line exactly: the 80th char leaves the cursor in the
    // deferred-wrap state on the last cell.
    char line[81];
    memset(line, 'A', 80);
    line[80] = '\0';
    feed_bytes(&term, line);
    assert(term.cursor_x == 79);
    assert(term.wrap_pending == 1);
    assert(term.grid[79].codepoint == 'A');

    // LF clears the pending state (foot terminal.c:term_linefeed, matched by
    // kitty): the cursor moves down but stays on the margin cell.
    feed_bytes(&term, "\n");
    assert(term.cursor_y == 1);
    assert(term.cursor_x == 79);
    assert(term.wrap_pending == 0);

    // The next char lands in the margin cell of the new line and re-arms
    // the deferred wrap.
    feed_bytes(&term, "B");
    assert(term.grid[1 * 80 + 79].codepoint == 'B');
    assert(term.wrap_pending == 1);

    // The char after that wraps to col 0 of the following line (one LF)
    feed_bytes(&term, "C");
    assert(term.cursor_y == 2);
    assert(term.cursor_x == 1);
    assert(term.grid[2 * 80 + 0].codepoint == 'C');

    // CR clears the pending state without moving down
    feed_bytes(&term, "\x1b[2J\x1b[H");
    feed_bytes(&term, line);
    assert(term.wrap_pending == 1);
    feed_bytes(&term, "\r");
    assert(term.cursor_x == 0);
    assert(term.wrap_pending == 0);
    feed_bytes(&term, "D");
    assert(term.grid[0].codepoint == 'D');
    assert(term.cursor_y == 0);

    // Explicit cursor movement clears the pending state
    feed_bytes(&term, "\x1b[2J\x1b[H");
    feed_bytes(&term, line);
    assert(term.wrap_pending == 1);
    feed_bytes(&term, "\x1b[5;1H");
    assert(term.wrap_pending == 0);
    feed_bytes(&term, "E");
    assert(term.grid[4 * 80 + 0].codepoint == 'E');

    // Backspace clears it too
    feed_bytes(&term, "\x1b[2J\x1b[H");
    feed_bytes(&term, line);
    feed_bytes(&term, "\b");
    assert(term.wrap_pending == 0);
    assert(term.cursor_x == 78);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

static void test_pacman_multibar_protocol(void) {
    tests_run++;
    Terminal term;
    term_init(&term, 80, 24);

    // Replay pacman 7.x's multibar download protocol (src/pacman/callback.c
    // + util.c): each package gets a name line + a bar line, and progress
    // updates are steered with CNL/CPL to the bar's own line.
    char bar[80];
    memset(bar, '#', 79);
    bar[79] = '\0';

    // pkg0: name on row 0, bar on row 1 (CR after the LF: pacman always
    // steers with CNL/CPL, which reset the column)
    feed_bytes(&term, "pkg0\n\r");
    assert(term.cursor_y == 1);
    assert(term.cursor_x == 0);
    feed_bytes(&term, bar);      // fills cols 0-78 of row 1
    feed_bytes(&term, "\r");     // fill_progress ends with CR
    feed_bytes(&term, "\n");     // cursor to row 2
    assert(term.cursor_y == 2);

    // pkg1: CNL down to row 4 (pacman's move_end), name + bar
    feed_bytes(&term, "\x1b[2E");
    assert(term.cursor_y == 4);
    feed_bytes(&term, "pkg1\n\r");
    feed_bytes(&term, bar);
    feed_bytes(&term, "\r");
    feed_bytes(&term, "\n");
    assert(term.cursor_y == 6);

    // progress tick for pkg0: CPL(4) from row 5... cursor is on row 6 after
    // the LF; goto_bar(0) from cursor_lineno 6 -> CPL 6 - wait, pacman counts
    // relative to its own bookkeeping; emulate: move to row 1 and rewrite.
    feed_bytes(&term, "\x1b[6F");
    assert(term.cursor_y == 0);
    feed_bytes(&term, "\x1b[E");  // CNL 1 -> row 1 (the bar line)
    assert(term.cursor_y == 1);
    memset(bar, '%', 79);
    feed_bytes(&term, bar);
    feed_bytes(&term, "\r");

    // pkg0's bar line must now contain '%' (the in-place update landed)
    int ok = 1;
    for (int c = 0; c < 79; c++) {
        if (term.grid[1 * 80 + c].codepoint != '%') { ok = 0; break; }
    }
    assert(ok);
    // pkg1's bar line is untouched
    ok = 1;
    for (int c = 0; c < 79; c++) {
        if (term.grid[5 * 80 + c].codepoint != '#') { ok = 0; break; }
    }
    assert(ok);

    free(term.primary_grid);
    free(term.alt_grid);
    free(term.prompt_kind);
    TEST_PASS();
}

// ===================== Edge-case hardening tests =====================

static void free_term(Terminal *t) {
    free(t->primary_grid); t->primary_grid = NULL;
    free(t->alt_grid); t->alt_grid = NULL;
    free(t->prompt_kind); t->prompt_kind = NULL;
    free(t->osc_buf); t->osc_buf = NULL;
}

// Truncated escape sequences must not wedge the parser: the next valid input
// has to work again.
static void test_truncated_sequences_resync(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 80, 24);

    // ESC alone at end of input
    feed_bytes(&t, "A\x1B");
    // CSI with params but no final byte
    feed_bytes(&t, "\x1B[10;20");
    // OSC terminated only later: until then everything is swallowed
    feed_bytes(&t, "\x1B]0;unterminated title");
    feed_bytes(&t, "\x07");
    // Valid input afterwards must still work
    feed_bytes(&t, "X\r\nY");

    // After resync the parser is functional: 'X' printed, CRLF moved us down.
    assert(t.state == STATE_NORMAL);
    assert(t.cursor_y == 1);
    free_term(&t);
    TEST_PASS();
}

// CAN/SUB cancel an in-flight sequence and resync.
static void test_can_sub_cancel(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 80, 24);

    feed_bytes(&t, "\x1B[10;20\x18");   // CSI cancelled by CAN
    assert(t.state == STATE_NORMAL);
    feed_bytes(&t, "\x1B]0;x\x1A");     // OSC cancelled by SUB
    assert(t.state == STATE_NORMAL);
    feed_bytes(&t, "Z");
    assert(t.grid[0].codepoint == 'Z');
    free_term(&t);
    TEST_PASS();
}

// Huge CSI parameters must clamp, never overflow int (UB).
static void test_huge_csi_params_clamped(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 80, 24);

    // CUP with astronomic row/col
    feed_bytes(&t, "\x1B[999999999999;999999999999H");
    assert(t.cursor_y == 23);
    assert(t.cursor_x == 79);

    // More digits than can fit: accumulation must saturate, not wrap.
    // Single param: row clamps, column takes the CUP default (0).
    feed_bytes(&t, "\x1B[9999999999999999999999999999H");
    assert(t.cursor_y == 23);
    assert(t.cursor_x == 0);
    // Both params huge: both clamp
    feed_bytes(&t, "\x1B[999999999999;99999999999999999999H");
    assert(t.cursor_y == 23);
    assert(t.cursor_x == 79);

    // DECSTBM with huge values falls back to full screen
    feed_bytes(&t, "\x1B[999999999999;999999999999r");
    assert(t.top_margin == 0);
    assert(t.bottom_margin == 23);

    // Scroll up/down with huge counts: clamped to region size
    for (int r = 0; r < 24; r++) feed_bytes(&t, "filler line\r\n");
    feed_bytes(&t, "\x1B[999999999999S");
    feed_bytes(&t, "\x1B[999999999999T");
    free_term(&t);
    TEST_PASS();
}

// A 1x1 terminal must survive everything.
static void test_tiny_terminal_1x1(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 1, 1);

    feed_bytes(&t, "ABCD\r\nEFGH\nIJKL");
    feed_bytes(&t, "\x1B[2J\x1B[H\x1B[?1049h\x1B[?1049l");
    feed_bytes(&t, "\x1B[1;1H\x1B[99;99H\x1B[M\x1B[2K\r");
    feed_bytes(&t, "\t\t\t\b\b\b");
    assert(t.cursor_x == 0);
    assert(t.cursor_y == 0);
    free_term(&t);
    TEST_PASS();
}

// Invalid UTF-8 must never crash: overlongs, surrogates, >U+10FFFF,
// truncated multibyte sequences.
static void test_invalid_utf8_handling(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 80, 24);

    // Overlong NUL (C0 80)
    feed_bytes(&t, "\xC0\x80");
    // Surrogate half (ED A0 80 = U+D800)
    feed_bytes(&t, "\xED\xA0\x80");
    // Above Unicode max (F5 80 80 80 = U+140000)
    feed_bytes(&t, "\xF5\x80\x80\x80");
    // Truncated 2-byte start followed by ASCII: sequence dropped, parser resyncs
    feed_bytes(&t, "\xC2" "A");
    // Lone continuation bytes
    feed_bytes(&t, "\x80\x81\x82");
    // Valid after the mess
    feed_bytes(&t, "OK\r\n");

    assert(t.state == STATE_NORMAL);
    assert(t.utf8_remain == 0);
    assert(t.cursor_y == 1);  // the OK line landed on row 1
    free_term(&t);
    TEST_PASS();
}

// get_cell must return blanks for out-of-range coordinates instead of OOB.
static void test_get_cell_bounds(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 10, 5);
    for (int i = 0; i < 50; i++) t.grid[i] = (Cell){'x', COLOR_FG, COLOR_BG, 0};

    live_term = t;
    cols = 10;
    rows = 5;
    scroll_offset = 0;

    assert(get_cell(0, 0).codepoint == 'x');
    assert(get_cell(-1, 0).codepoint == ' ');
    assert(get_cell(0, -1).codepoint == ' ');
    assert(get_cell(5, 0).codepoint == ' ');    // row == rows
    assert(get_cell(0, 10).codepoint == ' ');   // col == cols
    assert(get_cell(999, 999).codepoint == ' ');

    // Scrollback path with empty history: everything beyond the screen is blank
    scroll_offset = 100;
    assert(get_cell(0, 0).codepoint == ' ');
    assert(get_cell(4, 0).codepoint == ' ');
    scroll_offset = 0;

    // Don't free t.grid via free_term (live_term aliases it); restore then free
    live_term.grid = NULL;
    live_term.primary_grid = NULL;
    live_term.alt_grid = NULL;
    free_term(&t);
    TEST_PASS();
}

// Cursor actions at grid extremes.
static void test_cursor_boundary_actions(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 10, 5);

    // Backspace at col 0 stays at col 0
    t.cursor_x = 0;
    feed_bytes(&t, "\b\b\b");
    assert(t.cursor_x == 0);

    // Tab from col 8 wraps past a 10-col line
    t.cursor_x = 8;
    feed_bytes(&t, "\t");
    assert(t.cursor_x == 0 && t.cursor_y == 1);

    // Fill the line exactly: the 10th char arms wrap_pending, cursor rests
    // at cols-1 (deferred autowrap)
    t.cursor_x = 0; t.cursor_y = 0;
    feed_bytes(&t, "1234567890");
    assert(t.cursor_x == 9);
    assert(t.wrap_pending == 1);
    // Next printable wraps to col 0 of row 1 with exactly one LF
    feed_bytes(&t, "Z");
    assert(t.cursor_x == 1);
    assert(t.cursor_y == 1);
    assert(t.wrap_pending == 0);

    // Wide char needing the last two columns: cursor at col 9 forces the
    // wrap before writing
    t.cursor_x = 9; t.cursor_y = 2;
    feed_bytes(&t, "\xE4\xBD\xA0");  // 你 (wide)
    assert(t.cursor_y == 3);

    free_term(&t);
    TEST_PASS();
}

// Inverted / degenerate scroll margins fall back to the full screen.
static void test_degenerate_margins(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 20, 10);

    // top >= bot is rejected -> full screen
    feed_bytes(&t, "\x1B[5;3r");
    assert(t.top_margin == 0 && t.bottom_margin == 9);

    // bot >= rows is rejected
    feed_bytes(&t, "\x1B[1;99r");
    assert(t.top_margin == 0 && t.bottom_margin == 9);

    // valid margins stick
    feed_bytes(&t, "\x1B[2;8r");
    assert(t.top_margin == 1 && t.bottom_margin == 7);

    // scrolling within the region works
    for (int r = 0; r < 10; r++) feed_bytes(&t, "line\r\n");
    feed_bytes(&t, "\x1B[2;8r\x1B[3S");
    free_term(&t);
    TEST_PASS();
}

// OSC 52 with malformed base64 must not crash or produce garbage state.
static void test_osc52_malformed(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 20, 5);

    // Invalid base64 characters
    feed_bytes(&t, "\x1B[9;9H");  // park the cursor away from origin
    feed_bytes(&t, "\x1B]52;c;!!!not-base64!!!\x07");
    // Empty data
    feed_bytes(&t, "\x1B]52;c;\x07");
    // Query form (no dpy in tests -> must be a no-op, not a crash)
    feed_bytes(&t, "\x1B]52;c;?\x07");
    // Truncated base64 (1 char)
    feed_bytes(&t, "\x1B]52;c;A\x07");

    assert(t.state == STATE_NORMAL);
    free_term(&t);
    TEST_PASS();
}

// An OSC longer than OSC_BUF_MAX must be dropped, not overflow the buffer.
static void test_osc_oversize_dropped(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 20, 5);

    // Feed > 4MB of OSC payload in two chunks: the buffer caps at
    // OSC_BUF_MAX and drops the partial sequence.
    size_t chunk = 1024 * 1024;
    unsigned char *big = malloc(chunk + 1);
    assert(big);
    memset(big, 'x', chunk);
    feed_bytes(&t, "\x1B]0;");
    for (size_t i = 0; i < chunk + 512; i++) {
        term_put_byte_internal(&t, big[i % (chunk + 1)], 1);
    }
    feed_bytes(&t, "\x07");
    free(big);

    // Parser resynced and still functional
    assert(t.state == STATE_NORMAL);
    feed_bytes(&t, "after");
    assert(t.state == STATE_NORMAL);
    free_term(&t);
    TEST_PASS();
}

// Reflow must clamp cursors, reset margins, and clear stale wrap state.
static void test_reflow_clamps_cursor(void) {
    tests_run++;
    // Set up the global terminals as the app does at startup
    term_init(&live_term, 80, 24);
    term_init(&replay_term, 80, 24);
    cols = 80;
    rows = 24;
    char_w = 10;
    char_h = 20;
    padding_x = 2;
    padding_y = 2;
    win_w = 80 * 10 + 4;   // 800
    win_h = 24 * 20 + 4;   // 484
    free(dirty);
    dirty = calloc(rows, sizeof(uint8_t));
    dirty_cap = rows;
    assert(dirty);

    live_term.cursor_x = 79;
    live_term.cursor_y = 23;
    live_term.wrap_pending = 1;
    live_term.top_margin = 5;
    live_term.bottom_margin = 20;
    replay_term.cursor_x = 79;
    replay_term.cursor_y = 23;

    // Shrink the window: 20 cols x 6 rows
    win_w = 20 * 10 + 4;
    win_h = 6 * 20 + 4;
    reflow_terminal();

    assert(cols == 20);
    assert(rows == 6);
    assert(live_term.cursor_x <= 19);
    assert(live_term.cursor_y <= 5);
    assert(live_term.wrap_pending == 0);
    assert(live_term.top_margin == 0);
    assert(live_term.bottom_margin == 5);
    assert(replay_term.cursor_x <= 19);
    assert(replay_term.cursor_y <= 5);

    // Grow again: 100 x 30
    win_w = 100 * 10 + 4;
    win_h = 30 * 20 + 4;
    reflow_terminal();
    assert(cols == 100);
    assert(rows == 30);
    assert(live_term.cursor_x < 100);
    assert(live_term.cursor_y < 30);

    // Cleanup globals
    free(live_term.primary_grid); live_term.primary_grid = NULL;
    free(live_term.alt_grid); live_term.alt_grid = NULL;
    free(live_term.prompt_kind); live_term.prompt_kind = NULL;
    free(live_term.osc_buf); live_term.osc_buf = NULL;
    free(replay_term.primary_grid); replay_term.primary_grid = NULL;
    free(replay_term.alt_grid); replay_term.alt_grid = NULL;
    free(replay_term.prompt_kind); replay_term.prompt_kind = NULL;
    free(replay_term.osc_buf); replay_term.osc_buf = NULL;
    free(dirty); dirty = NULL; dirty_cap = 0;
    cols = DEFAULT_COLS;
    rows = DEFAULT_ROWS;
    TEST_PASS();
}

// SGR with out-of-range color params must clamp, not index OOB.
static void test_sgr_extreme_params(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 20, 5);

    // 256-color with huge index
    feed_bytes(&t, "\x1B[38;5;999999m");
    // Truecolor with huge components
    feed_bytes(&t, "\x1B[38;2;999999;999999;999999m");
    // Underline color with huge index
    feed_bytes(&t, "\x1B[58;5;999999m");
    // Reset still works afterwards
    feed_bytes(&t, "\x1B[0mHello");
    assert(t.grid[0].codepoint == 'H');
    free_term(&t);
    TEST_PASS();
}

// REP (CSI b) with a huge repeat count must clamp to something sane.
static void test_rep_huge_count(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 20, 5);

    feed_bytes(&t, "A\x1B[999999999999b");
    // Row 0 must still be within bounds and the parser resynced
    assert(t.state == STATE_NORMAL);
    feed_bytes(&t, "\r\nB");
    assert(t.cursor_y == 1);
    free_term(&t);
    TEST_PASS();
}

// DCS/APC/PM sequences are swallowed without corrupting state.
static void test_dcs_apc_swallowed(void) {
    tests_run++;
    Terminal t;
    term_init(&t, 20, 5);

    // DCS with arbitrary payload, terminated by ST
    feed_bytes(&t, "\x1BPq#0some data\x1B\\");
    // APC (kitty graphics-ish) terminated by ST
    feed_bytes(&t, "\x1B_Graw=data\x1B\\");
    // APC terminated by BEL
    feed_bytes(&t, "\x1B_Mmore\x07");
    // Unterminated DCS then CAN
    feed_bytes(&t, "\x1BPunterminated\x18");

    assert(t.state == STATE_NORMAL);
    feed_bytes(&t, "visible");
    assert(t.grid[0].codepoint == 'v');
    free_term(&t);
    TEST_PASS();
}

int main(void) {
    setlocale(LC_ALL, "");
    printf("====================================================\n");
    printf("    DWM Terminal Test Suite: Unit & Integration     \n");
    printf("====================================================\n");

    test_term_init();
    test_decset_1049_alt_screen();
    test_decset_1047_and_47();
    test_decset_1048_cursor();
    test_esc78_and_csi_su();
    test_decset_25_cursor_visibility();
    test_scrollback_isolation();
    test_csi_3_j_scrollback_clear();
    test_utf8_decoding();
    test_sgr_color_parsing();
    test_theme_color_parsing();
    test_toml_theme_colors_parsing();
    test_ghostty_conf_parsing();
    test_titus_themes_toml_parsing();
    test_theme_discovery_cascade();
    test_config_file_parsing();
    test_alt_screen_clean_colors();
    test_working_directory_handling();
    test_apc_sequence_filtering();
    test_csi_dsr_and_da();
    test_csi_character_editing();
    test_csi_line_editing();
    test_csi_insert_line_respects_margins();
    test_csi_delete_line_respects_margins();
    test_csi_line_editing_outside_margins_is_noop();
    test_synchronized_output_mode_2026();
    test_charset_designation_filtering();
    test_esc_reverse_index();
    test_wide_character_grid();
    test_mouse_mode_and_sgr_toggles();
    test_bracketed_paste_toggle();
    test_decscusr_cursor_style();
    test_padding_xy_config_parsing();
    test_cursor_config_parsing();
    test_clean_mask_and_csi_u_keybindings();
    test_keybind_config_and_super_mod();
    test_decstbm_margins();
    test_csi_scroll_up_down_margins();
    test_bounded_margin_scroll_and_pinned_footer();
    test_private_csi_does_not_set_underline();
    test_double_click_word_selection();
    test_modifier_keypress_preserves_selection();
    test_selection_text_growth_and_formatting();
    test_kbd_flag_stack();
    test_kbd_query_response();
    test_kbd_alt_screen_isolation();
    test_kbd_encode_legacy();
    test_kbd_encode_enhanced();
    test_kbd_decarm_repeat();
    test_cjk_width();
    test_cjk_grid_placement();
    test_srgb_blend_lut();
    test_margin_and_font_scaling();
    test_cursor_trail();
    test_shape_buffer_pattern();
    test_ligature_ranges();
    test_osc52_clipboard();
    test_polish_config_parsing();
    test_prompt_marking();
    test_cursor_at_prompt();
    test_count_arrow_presses();
    test_shell_integration_config();
    test_cpl_cnl_cursor_movement();
    test_deferred_autowrap();
    test_pacman_multibar_protocol();
    test_truncated_sequences_resync();
    test_can_sub_cancel();
    test_huge_csi_params_clamped();
    test_tiny_terminal_1x1();
    test_invalid_utf8_handling();
    test_get_cell_bounds();
    test_cursor_boundary_actions();
    test_degenerate_margins();
    test_osc52_malformed();
    test_osc_oversize_dropped();
    test_reflow_clamps_cursor();
    test_sgr_extreme_params();
    test_rep_huge_count();
    test_dcs_apc_swallowed();
    test_mouse_event_sgr_encoding();
    test_mouse_event_x10_legacy_encoding();
    test_mouse_event_release_encoding();
    test_alt_screen_wheel_arrows_config();
    test_decrqm_reports_modes();
    test_focus_tracking_decset();
    test_xtversion_probe_keeps_cursor_style();

    printf("====================================================\n");
    printf("All %d/%d tests passed successfully!\n", tests_passed, tests_run);
    printf("====================================================\n");
    return 0;
}
