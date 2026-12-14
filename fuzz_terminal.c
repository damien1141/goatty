// Fuzz harness for the goatty VT parser.
// Builds against main.c (same include trick as test_terminal.c) and feeds
// random + structured escape sequences through term_put_byte_internal at
// random terminal sizes, with random reflows in between. Run under
// ASan+UBSan: any OOB access, use-after-free, or UB aborts with a report.
//
//   gcc -O1 -g -fsanitize=address,undefined ... fuzz_terminal.c -o fuzz_terminal
//   ./fuzz_terminal [iterations] [seed]

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define main dwmterm_main
#include "main.c"
#undef main

// --- xorshift64* PRNG (seedable, reproducible) ---
static uint64_t rng_state = 88172645463325252ull;
static inline uint64_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ull;
}
static inline uint32_t rng_below(uint32_t n) {
    return n ? (uint32_t)(rng_next() % n) : 0;
}

// Emit a random byte into the stream buffer
static size_t fbuf;
static unsigned char fstream[65536];
static inline void fb(unsigned char c) {
    if (fbuf < sizeof(fstream)) fstream[fbuf++] = c;
}

// Random printable/control mix
static void fuzz_random_bytes(int n) {
    for (int i = 0; i < n; i++) {
        uint32_t r = rng_next() % 100;
        if (r < 40) fb((unsigned char)(32 + rng_below(95)));        // printable ASCII
        else if (r < 55) fb((unsigned char)(1 + rng_below(31)));    // control chars
        else if (r < 70) fb(0x1B);                                  // ESC (start seqs)
        else if (r < 80) fb((unsigned char)(0x80 + rng_below(0x80))); // high bytes (UTF-8 starts/continuations)
        else if (r < 90) fb((unsigned char)rng_below(256));         // anything
        else {                                                       // UTF-8-ish multibyte
            int len = 2 + (int)rng_below(3);
            fb((unsigned char)(0xC0 | (1 << len) | rng_below(15)));
            for (int j = 1; j < len; j++) fb((unsigned char)(0x80 + rng_below(64)));
        }
    }
}

// Random CSI: ESC [ <params> <final 0x40-0x7E>
static void fuzz_csi(void) {
    fb(0x1B); fb('[');
    if (rng_below(4) == 0) fb((unsigned char)"?>=<"[rng_below(4)]);  // private marker
    int nparams = (int)rng_below(6);
    for (int i = 0; i < nparams; i++) {
        if (i) fb(';');
        uint32_t style = rng_next() % 10;
        if (style < 4) {                                  // small numbers
            char tmp[8]; int tl = snprintf(tmp, sizeof(tmp), "%u", rng_below(100));
            for (int j = 0; j < tl; j++) fb((unsigned char)tmp[j]);
        } else if (style < 7) {                           // big numbers (overflow probes)
            const char *big[] = {"99999999999", "2147483648", "4294967296", "99999999999999999999"};
            const char *b = big[rng_below(4)];
            for (const char *p = b; *p; p++) fb((unsigned char)*p);
        } else if (style < 9) {                           // empty param (default)
            // nothing
        } else {                                          // subparams (colons)
            fb((unsigned char)('0' + rng_below(10)));
            fb(':');
            fb((unsigned char)('0' + rng_below(10)));
        }
    }
    fb((unsigned char)(0x40 + rng_below(0x3F)));          // final byte
}

// Random OSC: ESC ] <text> (BEL|ST)
static void fuzz_osc(void) {
    fb(0x1B); fb(']');
    int n = (int)rng_below(40);
    const char *prefixes[] = {"0;", "2;", "52;", "133;", "4;", "10;", "11;", "q;", ""};
    const char *pre = prefixes[rng_below(8)];
    for (const char *p = pre; *p; p++) fb((unsigned char)*p);
    for (int i = 0; i < n; i++) {
        uint32_t r = rng_next() % 10;
        if (r < 5) fb((unsigned char)(32 + rng_below(95)));
        else if (r < 7) fb((unsigned char)(0x80 + rng_below(0x80)));
        else fb((unsigned char)rng_below(256));
    }
    if (rng_below(2)) fb(0x07); else { fb(0x1B); fb('\\'); }
}

// Random 2/3-byte escape sequence
static void fuzz_esc(void) {
    fb(0x1B);
    uint32_t r = rng_next() % 12;
    if (r < 4) { fb('('); fb((unsigned char)('0' + rng_below(8))); }       // charset designators
    else if (r < 6) { fb('0' + rng_below(8)); }                            // DEC special graphics
    else if (r < 8) { fb((unsigned char)"78DEFM=" [rng_below(7)]); }       // save/restore etc
    else fb((unsigned char)(0x40 + rng_below(0x3F)));
}

int main(int argc, char **argv) {
    int iters = (argc > 1) ? atoi(argv[1]) : 20000;
    if (argc > 2) rng_state = (uint64_t)strtoull(argv[2], NULL, 0) * 2685821657736338717ull + 1;
    if (rng_state == 0) rng_state = 12345;

    // Globals the parser/reflow touch
    win_w = 800; win_h = 600;
    char_w = 10; char_h = 20;
    padding_x = 2; padding_y = 2;
    dirty = calloc(win_h / 2 + 64, 1);
    dirty_all = 1;

    for (int iter = 0; iter < iters; iter++) {
        // Random terminal size, including extremes
        int tc = 1 + (int)rng_below(200);
        int tr = 1 + (int)rng_below(60);
        if (rng_below(10) == 0) { tc = 1 + (int)rng_below(4); tr = 1 + (int)rng_below(3); } // tiny

        Terminal t;
        term_init(&t, tc, tr);
        t.cur_fg = COLOR_FG; t.cur_bg = COLOR_BG;

        fbuf = 0;
        int chunks = 1 + (int)rng_below(6);
        for (int ch = 0; ch < chunks; ch++) {
            uint32_t kind = rng_next() % 10;
            if (kind < 4) fuzz_random_bytes(1 + (int)rng_below(200));
            else if (kind < 7) { int n = 1 + (int)rng_below(8); while (n--) fuzz_csi(); }
            else if (kind < 9) { int n = 1 + (int)rng_below(3); while (n--) fuzz_osc(); }
            else fuzz_esc();
        }

        for (size_t i = 0; i < fbuf; i++) {
            term_put_byte_internal(&t, fstream[i], 1);
        }

        free(t.primary_grid);
        free(t.alt_grid);
        free(t.prompt_kind);
        free(t.osc_buf);

        // Occasionally exercise the global-terminal reflow path too
        if (rng_below(20) == 0) {
            win_w = 40 + (int)rng_below(2000);
            win_h = 40 + (int)rng_below(1600);
            reflow_terminal();
        }
    }

    // Free the globals reflow_terminal() touched, so LSan stays quiet
    free(live_term.primary_grid); free(live_term.alt_grid);
    free(live_term.prompt_kind); free(live_term.osc_buf);
    free(replay_term.primary_grid); free(replay_term.alt_grid);
    free(replay_term.prompt_kind); free(replay_term.osc_buf);
    free(dirty);

    printf("fuzz: %d iterations completed cleanly\n", iters);
    return 0;
}