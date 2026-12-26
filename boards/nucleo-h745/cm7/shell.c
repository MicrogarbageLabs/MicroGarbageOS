/* ============================================================
 *  shell.c — see shell.h. A line editor (backspace, Ctrl-C; arrow keys
 *  are ignored) and a table of commands. Output goes through printf,
 *  so to every console.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "shell.h"
#include "board.h"
#include "h745.h"
#include "usb_cdc.h"
#include "vmhost.h"
#include "vm/host_platform.h"

#include <stdio.h>
#include <string.h>

enum { LINE_MAX = 80, ARGS_MAX = 4 };

static char     g_line[LINE_MAX];
static unsigned g_len;
static int      g_escape;                  /* inside an escape sequence: 1 after ESC, 2 after ESC [ */
static char     g_last;

typedef struct {
    const char *name, *args, *help;
    void (*run)(int argc, char **argv);
} Command;

static void cmd_help(int argc, char **argv);

static void cmd_info(int argc, char **argv) {
    (void)argc; (void)argv;
    const ClockInfo *clk = board_clock();
    uint32_t idc = DBGMCU_IDC, ms = host_platform_monotonic_ms(NULL);
    printf("STM32H745, chip 0x%03x rev 0x%04x, unique ID %08x%08x%08x\n",
           (unsigned)(idc & 0xFFFu), (unsigned)(idc >> 16),
           (unsigned)UID_WORD(0), (unsigned)UID_WORD(1), (unsigned)UID_WORD(2));
    printf("Cortex-M7 at %u MHz, buses %u and %u MHz, from the %s%s%s\n",
           (unsigned)(clk->sys_hz / 1000000u), (unsigned)(clk->ahb_hz / 1000000u),
           (unsigned)(clk->apb_hz / 1000000u), clk->hse ? "ST-LINK's 8 MHz" : "HSI", clk->error ? ": " : "", clk->error ? clk->error : "");
    printf("up %u.%03u s\n", (unsigned)(ms / 1000u), (unsigned)(ms % 1000u));
}

static void cmd_led(int argc, char **argv) {
    static const char *const names[] = { "green", "yellow", "red" };
    int led = -1;
    for (int i = 0; argc == 3 && i < 3; i++)
        if (!strcmp(argv[1], names[i])) led = i;
    if (led < 0) {
        printf("usage: led green|yellow|red on|off|toggle\n");
        return;
    }
    if (!strcmp(argv[2], "on")) board_led(led, 1);
    else if (!strcmp(argv[2], "off")) board_led(led, 0);
    else if (!strcmp(argv[2], "toggle")) board_led_toggle(led);
    else printf("usage: led green|yellow|red on|off|toggle\n");
}

static void cmd_usb(int argc, char **argv) {
    (void)argc; (void)argv;
    UsbCdcStatus s = usb_cdc_status();
    printf("configured %s, DTR %s, terminal set %u baud (USB ignores it), %u bus resets\n",
           s.configured ? "yes" : "no", s.dtr ? "on" : "off", (unsigned)s.baud, (unsigned)s.resets);
    if (board_clock()->usb48)
        printf("48 MHz: PLL3, from the ST-LINK's crystal\n");
    else
        printf("48 MHz: the HSI48, trim %s\n", (s.crs_isr & 1u) ? "locked to the host's frames"
                                               : (s.crs_isr & 6u) ? "warning or error" : "waiting");
}

static void cmd_reset(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("resetting\n");
    host_platform_sleep_ms(50);            /* let that reach the terminal */
    SCB_AIRCR = 0x05FA0004u;
    for (;;) {}
}

static void cmd_vm(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: vm %s\n", vmhost_guests());
        return;
    }
    const char *err = vmhost_start(argv[1]);
    if (err) printf("vm: %s\n", err);
    else printf("%s is running, on the USB serial port (CN13)\n", argv[1]);
}

/* The OS shell's benchmarks, built natively (bench/nbench.hxproj) from
 * the sources its /host disk's VM programs are built from: the same
 * work, without the VM. */
int bench_coremark_main(void);
int bench_linpack_main(void);
int bench_linpacks_main(void);
int bench_whetstone_main(void);

static void cmd_bench(int argc, char **argv) {
    static const struct { const char *name; int (*run)(void); } k[] = {
        { "coremark",  bench_coremark_main },
        { "linpack",   bench_linpack_main },
        { "linpacks",  bench_linpacks_main },
        { "whetstone", bench_whetstone_main },
    };
    const size_t n = sizeof k / sizeof k[0];
    bool all = argc == 2 && !strcmp(argv[1], "all"), any = false;
    for (size_t i = 0; i < n; i++) {
        if (!all && (argc != 2 || strcmp(argv[1], k[i].name))) continue;
        printf("%s natively on the Cortex-M7 at %u MHz (-O2), no VM:\n", k[i].name,
               (unsigned)(board_clock()->sys_hz / 1000000u));
        k[i].run();
        any = true;
    }
    if (!any) printf("usage: bench coremark|linpack|linpacks|whetstone|all\n");
}

static void cmd_mem(int argc, char **argv) {
    (void)argc; (void)argv;
    vmhost_print_memory();
}

static const Command k_commands[] = {
    { "help",  "",                        "this list",                       cmd_help },
    { "info",  "",                        "the chip, its clocks and uptime", cmd_info },
    { "led",   "green|yellow|red on|off|toggle", "an LED (green is the heartbeat)", cmd_led },
    { "usb",   "",                        "the USB serial link",             cmd_usb },
    { "vm",    "NAME",                    "run a built-in guest in a VM",    cmd_vm },
    { "mem",   "",                        "the memory, and the VMs' share",  cmd_mem },
    { "bench", "coremark|linpack|linpacks|whetstone|all",
                                          "a benchmark natively, to compare with the VM's", cmd_bench },
    { "reset", "",                        "restart the chip",                cmd_reset },
};

static void cmd_help(int argc, char **argv) {
    (void)argc; (void)argv;
    for (size_t i = 0; i < sizeof k_commands / sizeof k_commands[0]; i++)
        printf("  %s%s%s\n      %s\n", k_commands[i].name, *k_commands[i].args ? " " : "",
               k_commands[i].args, k_commands[i].help);
}

static void run_line(void) {
    char *argv[ARGS_MAX + 1];
    int   argc = 0;
    for (char *p = strtok(g_line, " \t"); p && argc <= ARGS_MAX; p = strtok(NULL, " \t"))
        argv[argc++] = p;
    if (!argc) return;
    for (size_t i = 0; i < sizeof k_commands / sizeof k_commands[0]; i++) {
        if (!strcmp(argv[0], k_commands[i].name)) {
            k_commands[i].run(argc, argv);
            return;
        }
    }
    printf("%s: no such command (try help)\n", argv[0]);
}

void shell_prompt(void) {
    board_console_write("> ", 2);
}

void shell_input(ShellConsole from, char c) {
    (void)from;
    if (g_escape == 1) {
        g_escape = (c == '[' || c == 'O') ? 2 : 0;
        return;
    }
    if (g_escape == 2) {                   /* ends at its final byte, @ to ~ */
        if (c >= 0x40 && c <= 0x7E) g_escape = 0;
        return;
    }
    char last = g_last;
    g_last = c;
    if (c == 0x1B) {
        g_escape = 1;
    } else if (c == '\n' && last == '\r') {
        /* the second half of a \r\n */
    } else if (c == '\r' || c == '\n') {
        board_console_write("\n", 1);
        g_line[g_len] = 0;
        run_line();
        g_len = 0;
        shell_prompt();
    } else if (c == 0x08 || c == 0x7F) {   /* backspace */
        if (g_len) {
            g_len--;
            board_console_write("\b \b", 3);
        }
    } else if (c == 0x03) {                /* Ctrl-C */
        board_console_write("^C\n", 3);
        g_len = 0;
        shell_prompt();
    } else if (c >= 0x20 && c <= 0x7E && g_len < LINE_MAX - 1) {
        g_line[g_len++] = c;
        board_console_write(&c, 1);
    }
}
