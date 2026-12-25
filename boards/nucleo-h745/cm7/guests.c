/* ============================================================
 *  guests.c — the guest ELFs built into the firmware, for vmhost.c:
 *  examples/05_shell's shell, which runs in place (XIP, so 4-aligned),
 *  and the programs it finds in /host.
 *
 *  Build them first, in release: (cd ../../examples/05_shell &&
 *  hxide build release -t shell) and (cd host_files_src && hxide build
 *  release --all-targets). The compiler doesn't track .incbin files, so
 *  touch this file after rebuilding them.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "guests.h"

#define GUEST(sym, path)                                   \
    __asm__(".section .rodata.guests, \"a\"\n"             \
            ".balign 4\n"                                  \
            ".global " #sym "\n" #sym ":\n"                \
            ".incbin \"" path "\"\n"                       \
            ".global " #sym "_end\n" #sym "_end:\n"        \
            ".previous\n");                                \
    extern const uint8_t sym[], sym##_end[]

#define SHELL "../../examples/05_shell/dist/shell/release/"
#define APPS  "../../examples/05_shell/host_files_src/dist/"

GUEST(guest_shell,    SHELL "shell.elf");
GUEST(guest_car,      APPS "car/release/car.elf");
GUEST(guest_count,    APPS "count/release/count.elf");
GUEST(guest_fire,     APPS "fire/release/fire.elf");
GUEST(guest_fsdemo,   APPS "fsdemo/release/fsdemo.elf");
GUEST(guest_hello,    APPS "hello/release/hello.elf");
GUEST(guest_libcdemo, APPS "libcdemo/release/libcdemo.elf");
GUEST(guest_memdemo,  APPS "memdemo/release/memdemo.elf");
GUEST(guest_snake,    APPS "snake/release/snake.elf");
GUEST(guest_tiledemo, APPS "tiledemo/release/tiledemo.elf");
GUEST(guest_tuidemo,  APPS "tuidemo/release/tuidemo.elf");
GUEST(guest_coremark, APPS "coremark/release/coremark.elf");     /* the benchmarks (bench/): hard-float */
GUEST(guest_fputest,  APPS "fputest/release/fputest.elf");
GUEST(guest_linpack,  APPS "linpack/release/linpack.elf");
GUEST(guest_linpacks, APPS "linpacks/release/linpacks.elf");
GUEST(guest_whetstone, APPS "whetstone/release/whetstone.elf");

#define ENTRY(name, sym) { name, sym, sym##_end }

const Guest guest_os_shell = ENTRY("shell", guest_shell);

/* audiotest and musicplayer aren't here: the board has no sound yet. */
const Guest guest_apps[] = {
    ENTRY("car.elf",      guest_car),
    ENTRY("count.elf",    guest_count),
    ENTRY("fire.elf",     guest_fire),
    ENTRY("fsdemo.elf",   guest_fsdemo),
    ENTRY("hello.elf",    guest_hello),
    ENTRY("libcdemo.elf", guest_libcdemo),
    ENTRY("memdemo.elf",  guest_memdemo),
    ENTRY("snake.elf",    guest_snake),
    ENTRY("tiledemo.elf", guest_tiledemo),
    ENTRY("tuidemo.elf",  guest_tuidemo),
    ENTRY("coremark.elf", guest_coremark),
    ENTRY("fputest.elf",  guest_fputest),
    ENTRY("linpack.elf",  guest_linpack),
    ENTRY("linpacks.elf", guest_linpacks),
    ENTRY("whetstone.elf", guest_whetstone),
};
const unsigned guest_app_count = sizeof guest_apps / sizeof guest_apps[0];
