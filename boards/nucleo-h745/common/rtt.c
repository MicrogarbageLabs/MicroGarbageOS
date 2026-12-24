/* ============================================================
 *  rtt.c — see rtt.h. One up-buffer (to the debugger) and one
 *  down-buffer (from it).
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "rtt.h"

#include <stdint.h>
#include <string.h>

typedef struct {
    const char       *name;
    char             *buf;
    uint32_t          size;
    volatile uint32_t wr;      /* written by the program */
    volatile uint32_t rd;      /* written by the debugger */
    uint32_t          flags;
} RttRing;

typedef struct {
    char    id[16];
    int32_t max_up;
    int32_t max_down;
    RttRing up[1];
    RttRing down[1];
} RttControl;

static char       g_up[1024];
static char       g_down[64];
static RttControl g_rtt;

void rtt_init(void) {
    g_rtt.max_up   = 1;
    g_rtt.max_down = 1;
    g_rtt.up[0]   = (RttRing){ "Terminal", g_up, sizeof g_up, 0, 0, 0 };
    g_rtt.down[0] = (RttRing){ "Terminal", g_down, sizeof g_down, 0, 0, 0 };
    /* The ID last, so a debugger searching RAM never finds a block that
     * isn't set up yet. The string it's copied from is in flash, outside
     * the RAM the debugger searches, so only the block matches. */
    static const char id[] = "SEGGER RTT";
    __asm__ volatile("" ::: "memory");
    memcpy(g_rtt.id, id, sizeof id);
}

void rtt_write(const char *data, size_t len) {
    RttRing *r = &g_rtt.up[0];
    uint32_t wr = r->wr;
    while (len--) {
        uint32_t next = (wr + 1u) % r->size;
        if (next == r->rd) break;          /* full: drop the rest */
        r->buf[wr] = *data++;
        wr = next;
    }
    __asm__ volatile("" ::: "memory");     /* the bytes before the offset */
    r->wr = wr;
}

int rtt_getc(void) {
    RttRing *r = &g_rtt.down[0];
    uint32_t rd = r->rd;
    if (rd == r->wr) return -1;
    int c = (unsigned char)r->buf[rd];
    __asm__ volatile("" ::: "memory");     /* the byte before the offset */
    r->rd = (rd + 1u) % r->size;
    return c;
}
