/* No embedded shell: the host takes the shell as an argument,
 * `host shell.elf`. A host that bakes one in (shell_embedded.h)
 * defines these from shell.elf instead.
 * Public domain (CC0). No warranty. */
#include "shell_embedded.h"

const unsigned char shell_elf[1] = { 0 };
const size_t        shell_elf_len = 0;
