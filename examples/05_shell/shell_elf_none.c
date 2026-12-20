/* No embedded shell: the host built by hxide (and ci/build.sh) takes the
 * shell as an argument, `host shell.elf`. build.sh and build-win.ps1 embed
 * one instead, from shell.c built with a RISC-V gcc.
 * Public domain (CC0). No warranty. */
#include "shell_embedded.h"

const unsigned char shell_elf[1] = { 0 };
const size_t        shell_elf_len = 0;
