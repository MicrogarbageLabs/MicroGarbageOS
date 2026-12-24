/* ============================================================
 *  guests.c — the guest ELFs built into the firmware, from
 *  examples/05_shell's release builds, for vmhost.c. 4-aligned: the
 *  VMs run their code in place (XIP).
 *
 *  Build them first: (cd ../../examples/05_shell/host_files_src &&
 *  hxide build release). The compiler doesn't track .incbin files, so
 *  touch this file after rebuilding them.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#define GUEST(sym, path)                                   \
    __asm__(".section .rodata.guests, \"a\"\n"             \
            ".balign 4\n"                                  \
            ".global " #sym "\n" #sym ":\n"                \
            ".incbin \"" path "\"\n"                       \
            ".global " #sym "_end\n" #sym "_end:\n"        \
            ".previous\n")

#define APPS "../../examples/05_shell/host_files_src/dist/"

GUEST(guest_hello, APPS "hello/release/hello.elf");
