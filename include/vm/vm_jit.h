/* ============================================================
 *  vm/vm_jit.h — the translator, a prototype: on a Cortex-M7 (Thumb-2),
 *  with VM_JIT=1, the interpreter's blocks (src/vm/vm_core.c) are turned
 *  into machine code as they're decoded, and run as that. Its integer
 *  instructions only, for now; anything else, and any access its checks
 *  turn down, goes on in the interpreter, from that instruction.
 *
 *  The host gives it the RAM to put the code in, executable and not
 *  cached for instructions or else kept coherent by the host (the
 *  Nucleo-H745ZI-Q gives it its ITCM). Without a buffer, nothing is
 *  translated.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef VM_JIT_H
#define VM_JIT_H

#include <stdint.h>

/* The buffer the translations go in, and its size (of which it uses 128 KB
 * at most); NULL turns it off.
 * Throws away what's there (and the blocks that used it). */
void vm_jit_set_code_buffer(void *buf, uint32_t size);

#endif /* VM_JIT_H */
