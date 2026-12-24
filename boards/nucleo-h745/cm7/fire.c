/* ============================================================
 *  fire.c — see fire.h. The same fire as examples/05_shell's guest:
 *  a heat field seeded along the bottom row, cooled and carried up a
 *  row each frame, drawn with shade glyphs from dark red to white.
 *
 *  The guest draws through the VM's TUI host. Here it writes ANSI
 *  escapes itself: the alternate screen, SGR colours, UTF-8 shade
 *  glyphs, and only the cells that changed since the last frame. The
 *  mouse comes in as xterm's SGR reports (modes 1002 and 1006), which
 *  PuTTY, xterm, GNOME Terminal and Windows Terminal all send.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "fire.h"
#include "board.h"
#include "h745.h"
#include "usb_cdc.h"
#include "vm/host_platform.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { MAX_ROWS = 80, MAX_COLS = 240, LEVELS = 7 };

/* The guest's knobs, the same values. */
#define COOL_MAX          3      /* most heat a cell loses a frame */
#define CUT_SPEED         3      /* cells between two drag reports that cut instead of burn */
#define BURN_RADIUS       2
#define SEED_MIN          180    /* least heat seeded along the bottom */
#define BURN_IDLE_RADIUS  1      /* a held, still button smoulders */
#define BURN_IDLE_FLOOR   200
#define FRAME_MS          20     /* 50 fps, unless f takes the cap off */
#define ESC_MS            50     /* a lone Esc: no [ within this long */

static uint8_t  g_heat[MAX_ROWS][MAX_COLS];
static uint8_t  g_shown[MAX_ROWS][MAX_COLS];   /* the level on screen */
static uint8_t  g_level[256];                  /* heat to level */
static int      g_rows, g_cols;                /* the fire's: the terminal less the status line */
static uint32_t g_rand = 2463534242u;

static const uint8_t k_floor[LEVELS] = { 0, 24, 64, 110, 150, 190, 230 };
static const char *const k_glyph[LEVELS] = {
    " ", "\xE2\x96\x91", "\xE2\x96\x92", "\xE2\x96\x93",   /* space ░ ▒ ▓ */
    "\xE2\x96\x88", "\xE2\x96\x88", "\xE2\x96\x88",        /* █ */
};
static const uint8_t k_fg[LEVELS] = { 0, 31, 31, 91, 33, 93, 97 };   /* SGR colours */

static inline uint32_t rnd(void) {         /* xorshift32 */
    uint32_t x = g_rand;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return g_rand = x;
}
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int absi(int v) { return v < 0 ? -v : v; }

/* ---- Output: a buffer that goes to the USB port, waiting for room ------- */

static char     g_out[1024];
static size_t   g_out_len;
static uint32_t g_out_bytes;               /* sent this stats window */
static uint32_t g_wait_cycles;             /* spent waiting for the USB port */
static bool     g_closed;                  /* the terminal closed the port */

static void flush(void) {
    uint32_t t0 = DWT_CYCCNT;
    const char *p = g_out;
    size_t n = g_out_len;
    while (n && !g_closed) {
        if (!usb_cdc_open()) { g_closed = true; break; }
        size_t room = usb_cdc_tx_room();
        if (!room) { __asm__ volatile("wfi"); continue; }   /* each packet sent wakes it */
        if (room > n) room = n;
        usb_cdc_write(p, room);
        p += room;
        n -= room;
    }
    g_out_bytes += (uint32_t)g_out_len;
    g_out_len = 0;
    g_wait_cycles += DWT_CYCCNT - t0;
}

static void put(const char *s, size_t n) {
    if (g_out_len + n > sizeof g_out) flush();
    memcpy(g_out + g_out_len, s, n);
    g_out_len += n;
}
static void put_str(const char *s) { put(s, strlen(s)); }

static void put_num(unsigned v) {
    char buf[10];
    int  n = 0;
    do { buf[sizeof buf - 1 - n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    put(buf + sizeof buf - n, (size_t)n);
}

/* ESC [ a ; b final, or ESC [ a final when b is 0. */
static void put_csi(unsigned a, unsigned b, char final) {
    put("\x1b[", 2);
    put_num(a);
    if (b) { put(";", 1); put_num(b); }
    put(&final, 1);
}

/* ---- The fire ----------------------------------------------------------- */

static void seed_bottom(void) {
    for (int c = 0; c < g_cols; c++)
        g_heat[g_rows - 1][c] = (uint8_t)(SEED_MIN + rnd() % (256 - SEED_MIN));
}

/* Each cell takes the heat below it, spread a little sideways, less a
 * random cooling. */
static void propagate(void) {
    for (int r = 0; r < g_rows - 1; r++) {
        const uint8_t *below = g_heat[r + 1];
        uint8_t       *row   = g_heat[r];
        for (int c = 0; c < g_cols; c++) {
            int left  = below[c > 0 ? c - 1 : c];
            int right = below[c < g_cols - 1 ? c + 1 : c];
            int v = (2 * below[c] + left + right) / 4 - (int)(rnd() % (COOL_MAX + 1));
            row[c] = (uint8_t)(v < 0 ? 0 : v);
        }
    }
}

static void burn_at(int row, int col) {
    for (int r = row - BURN_RADIUS; r <= row + BURN_RADIUS; r++)
        for (int c = col - BURN_RADIUS; c <= col + BURN_RADIUS; c++)
            if (r >= 0 && r < g_rows && c >= 0 && c < g_cols) g_heat[r][c] = 255;
}

static void ember_at(int row, int col) {
    for (int r = row - BURN_IDLE_RADIUS; r <= row + BURN_IDLE_RADIUS; r++)
        for (int c = col - BURN_IDLE_RADIUS; c <= col + BURN_IDLE_RADIUS; c++)
            if (r >= 0 && r < g_rows && c >= 0 && c < g_cols && g_heat[r][c] < BURN_IDLE_FLOOR)
                g_heat[r][c] = BURN_IDLE_FLOOR;
}

/* Zeroes a three-cell-wide line from (r0,c0) to (r1,c1): Bresenham. */
static void cut_line(int r0, int c0, int r1, int c1) {
    int dr = absi(r1 - r0), dc = absi(c1 - c0);
    int sr = r0 < r1 ? 1 : -1, sc = c0 < c1 ? 1 : -1;
    int err = (dc > dr ? dc : -dr) / 2;
    for (;;) {
        for (int k = -1; k <= 1; k++) {
            g_heat[clampi(r0, 0, g_rows - 1)][clampi(c0 + k, 0, g_cols - 1)] = 0;
            g_heat[clampi(r0 + k, 0, g_rows - 1)][clampi(c0, 0, g_cols - 1)] = 0;
        }
        if (r0 == r1 && c0 == c1) break;
        int e2 = err;
        if (e2 > -dc) { err -= dr; c0 += sc; }
        if (e2 <  dr) { err += dc; r0 += sr; }
    }
}

/* Writes the cells whose level changed. */
static void draw_fire(void) {
    int cur_r = -1, cur_c = -1, fg = -1;
    for (int r = 0; r < g_rows; r++) {
        for (int c = 0; c < g_cols; c++) {
            uint8_t l = g_level[g_heat[r][c]];
            if (l == g_shown[r][c]) continue;
            g_shown[r][c] = l;
            if (r != cur_r) put_csi((unsigned)r + 1u, (unsigned)c + 1u, 'H');
            else if (c != cur_c) put_csi((unsigned)(c - cur_c), 0, 'C');
            cur_r = r;
            cur_c = c + 1;
            if (l && k_fg[l] != fg) { fg = k_fg[l]; put_csi((unsigned)fg, 0, 'm'); }
            put_str(k_glyph[l]);
        }
    }
}

typedef struct {
    uint32_t compute_us;                   /* a frame's work, less waiting for USB */
    uint32_t fps, kbps, cpu_pct;
    bool     capped;
} Stats;

static void draw_status(const Stats *s) {
    char line[160];
    int  n = snprintf(line, sizeof line,
                      " fire %dx%d | %u.%02u ms a frame to work out | %u fps | %u KB/s | CPU %u%% |"
                      " f: %s | q: quit",
                      g_cols, g_rows, (unsigned)(s->compute_us / 1000u),
                      (unsigned)(s->compute_us % 1000u / 10u), (unsigned)s->fps,
                      (unsigned)s->kbps, (unsigned)s->cpu_pct, s->capped ? "uncap" : "cap at 50");
    if (n < 0) return;
    if (n > g_cols - 1) n = g_cols - 1;    /* the bottom-right cell would scroll some terminals */
    put_csi((unsigned)g_rows + 1u, 1, 'H');
    put_str("\x1b[0;30;47m");
    put(line, (size_t)n);
    put_str("\x1b[K\x1b[0;40m");
}

/* ---- Input -------------------------------------------------------------- */

static bool g_quit, g_capped;
static bool g_have_prev, g_held;
static int  g_prev_r, g_prev_c, g_last_r, g_last_c;

/* One SGR mouse report, the guest's rules: a drag burns, or cuts if the
 * cursor moved CUT_SPEED cells or more since the last report. */
static void mouse(unsigned b, int col, int row, bool press) {
    if (b & 64u) return;                   /* the wheel */
    int r = clampi(row - 1, 0, g_rows - 1), c = clampi(col - 1, 0, g_cols - 1);
    if (press) { g_held = true; g_last_r = r; g_last_c = c; }
    else g_held = false;
    if (press && (b & 32u)) {              /* motion with a button down */
        int dist = absi(r - g_prev_r), dc = absi(c - g_prev_c);
        if (dc > dist) dist = dc;
        if (g_have_prev && dist >= CUT_SPEED) cut_line(g_prev_r, g_prev_c, r, c);
        else burn_at(r, c);
        g_prev_r = r; g_prev_c = c; g_have_prev = true;
    } else {
        g_have_prev = false;
    }
}

enum { IN_TEXT, IN_ESC, IN_SS3, IN_CSI };
static int      g_in;
static uint32_t g_esc_ms;
static bool     g_sgr;
static unsigned g_param[3], g_nparam;

static void input(char ch) {
    unsigned char c = (unsigned char)ch;
    switch (g_in) {
    case IN_TEXT:
        if (c == 0x1B) { g_in = IN_ESC; g_esc_ms = host_platform_monotonic_ms(NULL); }
        else if (c == 'q' || c == 'Q' || c == 0x03) g_quit = true;
        else if (c == 'f' || c == 'F') g_capped = !g_capped;
        break;
    case IN_ESC:
        if (c == '[') {
            g_in = IN_CSI; g_sgr = false; g_nparam = 0;
            memset(g_param, 0, sizeof g_param);
        } else if (c == 'O') {
            g_in = IN_SS3;
        } else {
            g_quit = true;                 /* Esc, then a key */
        }
        break;
    case IN_SS3:
        g_in = IN_TEXT;                    /* a function key */
        break;
    case IN_CSI:
        if (c == '<' && !g_nparam) g_sgr = true;
        else if (c >= '0' && c <= '9') {
            if (g_nparam < 3) g_param[g_nparam] = g_param[g_nparam] * 10u + (c - '0');
        } else if (c == ';') {
            if (++g_nparam > 3) g_nparam = 3;
        } else if (c >= 0x40 && c <= 0x7E) {
            if (g_sgr && (c == 'M' || c == 'm') && g_nparam == 2)
                mouse(g_param[0], (int)g_param[1], (int)g_param[2], c == 'M');
            g_in = IN_TEXT;
        }
        break;
    }
}

/* The terminal's size: the cursor sent to the far corner, then where it
 * stopped (ESC [ 6 n, answered with ESC [ row ; col R). */
static void terminal_size(int *rows, int *cols) {
    put_str("\x1b[999;999H\x1b[6n");
    flush();
    unsigned v[2] = { 0, 0 }, n = 0;
    int state = 0;
    uint32_t start = host_platform_monotonic_ms(NULL);
    while (host_platform_monotonic_ms(NULL) - start < 500u && !g_closed) {
        int c = usb_cdc_getc();
        if (c < 0) { __asm__ volatile("wfi"); continue; }
        if (c == 0x1B) { state = 1; n = 0; v[0] = v[1] = 0; }
        else if (state == 1) state = c == '[' ? 2 : 0;
        else if (state == 2) {
            if (c >= '0' && c <= '9') v[n] = v[n] * 10u + (unsigned)(c - '0');
            else if (c == ';' && n == 0) n = 1;
            else if (c == 'R' && n == 1 && v[0] && v[1]) {
                *rows = (int)v[0];
                *cols = (int)v[1];
                return;
            } else state = 0;
        }
    }
    *rows = 24;                            /* no answer */
    *cols = 80;
}

/* ---- The loop ----------------------------------------------------------- */

const char *fire_run(void) {
    if (!usb_cdc_open()) return "the USB serial port isn't open";

    DEMCR |= DEMCR_TRCENA;
    DWT_LAR = 0xC5ACCE55u;
    DWT_CTRL |= DWT_CTRL_CYCCNTENA;
    uint32_t cycles_per_us = board_clock()->sys_hz / 1000000u;

    for (int h = 0, l = 0; h < 256; h++) {
        while (l + 1 < LEVELS && h >= k_floor[l + 1]) l++;
        g_level[h] = (uint8_t)l;
    }
    g_closed = g_quit = g_held = g_have_prev = false;
    g_capped = true;
    g_in = IN_TEXT;
    g_out_len = 0;

    put_str("\x1b[?1049h\x1b[?25l\x1b[0;40m\x1b[2J");
    int rows, cols;
    terminal_size(&rows, &cols);
    if (rows < 4 || cols < 20) {
        put_str("\x1b[0m\x1b[?25h\x1b[?1049l");
        flush();
        return "the terminal is too small";
    }
    g_rows = (rows > MAX_ROWS ? MAX_ROWS : rows) - 1;
    g_cols = cols > MAX_COLS ? MAX_COLS : cols;
    memset(g_heat, 0, sizeof g_heat);
    memset(g_shown, 0, sizeof g_shown);    /* the screen was just cleared to black */
    put_str("\x1b[2J\x1b[?1002h\x1b[?1006h");

    Stats    stats = { 0, 0, 0, 0, true };
    uint32_t window_start = DWT_CYCCNT, window_compute = 0, frames = 0;
    uint32_t window_ms = host_platform_monotonic_ms(NULL), next_frame = window_ms;
    uint32_t next_beat = window_ms;
    g_out_bytes = 0;

    while (!g_quit && !g_closed) {
        int c;
        while ((c = usb_cdc_getc()) >= 0) input((char)c);
        uint32_t now = host_platform_monotonic_ms(NULL);
        if (g_in == IN_ESC && now - g_esc_ms >= ESC_MS) g_quit = true;
        if (g_quit) break;

        uint32_t t0 = DWT_CYCCNT, wait0 = g_wait_cycles;
        if (g_held) ember_at(g_last_r, g_last_c);
        seed_bottom();
        propagate();
        put_str("\x1b[?2026h");            /* draw the frame at once, where terminals can */
        draw_fire();
        stats.capped = g_capped;
        draw_status(&stats);
        put_str("\x1b[?2026l");
        flush();
        window_compute += (DWT_CYCCNT - t0) - (g_wait_cycles - wait0);
        frames++;

        if (now - window_ms >= 500u) {
            uint32_t ms = now - window_ms, wall = DWT_CYCCNT - window_start;
            stats.compute_us = window_compute / frames / cycles_per_us;
            stats.fps = frames * 1000u / ms;
            stats.kbps = g_out_bytes / ms * 1000u / 1024u;
            stats.cpu_pct = (uint32_t)((uint64_t)window_compute * 100u / (wall ? wall : 1u));
            window_ms = now;
            window_start = DWT_CYCCNT;
            window_compute = frames = g_out_bytes = 0;
        }
        if ((int32_t)(now - next_beat) >= 0) {
            board_led_toggle(LED_GREEN);
            next_beat = now + 500u;
        }
        next_frame += FRAME_MS;
        if (!g_capped || (int32_t)(now - next_frame) > FRAME_MS)
            next_frame = now;              /* uncapped, or fallen behind */
        else
            while ((int32_t)(host_platform_monotonic_ms(NULL) - next_frame) < 0)
                __asm__ volatile("wfi");
    }

    if (!g_closed) {
        put_str("\x1b[?1006l\x1b[?1002l\x1b[0m\x1b[2J\x1b[?25h\x1b[?1049l");
        flush();
    }
    return NULL;
}
