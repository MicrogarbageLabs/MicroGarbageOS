/* example_elf.h -- where the VM tests find the examples' RISC-V guests.
 *
 * The guests are built by the examples' own hxide projects, into
 * examples/<example>/dist/<target>/<config>/<name>.elf. The tests run from
 * the repo root and take the release build (as CI makes it), or else the
 * debug one:
 *
 *   (cd examples/01_hello && hxide build release --all-targets)
 *
 * Public domain (CC0); see LICENSE.
 */
#ifndef EXAMPLE_ELF_H
#define EXAMPLE_ELF_H

#include <stdio.h>

/* The path of example EXAMPLE's guest ELF NAME, built by its target TARGET,
 * or NULL if it isn't built. The path is in a static buffer. */
static const char *example_elf(const char *example, const char *target, const char *name) {
    static char path[256];
    static const char *const configs[] = { "release", "debug" };
    for (size_t i = 0; i < sizeof configs / sizeof *configs; i++) {
        snprintf(path, sizeof path, "examples/%s/dist/%s/%s/%s", example, target, configs[i], name);
        FILE *f = fopen(path, "rb");
        if (f) { fclose(f); return path; }
    }
    return NULL;
}

#define EXAMPLE_ELF_SKIP_MSG(example) \
    "examples/" example "/ not built: run hxide build release --all-targets there (needs clang and lld)"

#endif
