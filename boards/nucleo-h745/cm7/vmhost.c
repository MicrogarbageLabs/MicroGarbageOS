/* ============================================================
 *  vmhost.c — see vmhost.h. A slimmed copy of examples/05_shell's
 *  host.c bring-up, with static memory and no OS underneath.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "vmhost.h"
#include "h745.h"
#include "vm_console.h"
#include "vm/host_platform.h"
#include "vm/vm_host_fs.h"
#include "vm/vm_host_platform.h"
#include "vm/vm_host_stdio.h"
#include "vm/vm_host_transport.h"
#include "vm/vm_host_tui.h"
#include "vm/vm_system.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The VMs' memory, in AXI SRAM (.axibss, h745_cm7.ld): DTCM is too small. */
enum {
    MAX_VMS       = 3,                     /* the shell, an app, and a spare */
    SPAWN_DATA_KB = 16,                    /* each VM's data, heap and stack */
    SHARED_BYTES  = 16 * 1024,             /* what the slabs take for these two: */
    LOCAL_BYTES   = 152 * 1024,            /* vm_system_init fails with less */
};
#define AXI __attribute__((section(".axibss"), aligned(8)))
static uint8_t  g_shared[SHARED_BYTES] AXI;
static uint8_t  g_local[LOCAL_BYTES] AXI;
static VmSystem g_sys AXI;
static bool     g_ready, g_busy;

/* ---- The guests built into the firmware (guests.c) ------------------- */

extern const uint8_t guest_hello[], guest_hello_end[];

static const struct {
    const char    *name;
    const uint8_t *start, *end;
} k_guests[] = {
    { "hello", guest_hello, guest_hello_end },
};

const char *vmhost_guests(void) { return "hello"; }

/* ---- Bring-up ------------------------------------------------------- */

const char *vmhost_init(void) {
    VmSystemConfig cfg = {
        .shared_storage      = g_shared,
        .shared_storage_size = sizeof g_shared,
        .local_storage       = g_local,
        .local_storage_size  = sizeof g_local,
        .max_vms             = MAX_VMS,
        .spawn_data_kb       = SPAWN_DATA_KB,
        .tick_source         = host_platform_monotonic_ms,
        .ticks_per_second    = 1000,
    };
    if (!vm_system_init(&g_sys, &cfg)) return "vm_system_init failed: too little slab memory?";

    VmHostStdioConfig sio = { 0 };
    if (!vm_host_install_stdio_ex(&g_sys, &sio)) return "the console service didn't install";
    vm_host_set_transport(vm_console_usb());
    if (!vm_host_install_fs(&g_sys)) return "the file service didn't install";

    /* The PRNG's seed: the cycle counter, which differs at every boot
     * by however long USB took to come up. */
    DEMCR |= DEMCR_TRCENA;
    DWT_LAR = 0xC5ACCE55u;
    DWT_CTRL |= DWT_CTRL_CYCCNTENA;
    VmHostPlatformConfig pcfg = { 0 };
    pcfg.realtime_source = host_platform_realtime;
    pcfg.rand_seed = ((uint64_t)DWT_CYCCNT << 32) ^ host_platform_monotonic_ms(NULL) ^ 0x9E3779B97F4A7C15ull;
    if (!vm_host_install_platform(&g_sys, &pcfg)) return "the platform service didn't install";
    if (!vm_host_install_tui(&g_sys)) return "the TUI service didn't install";

    g_ready = true;
    return NULL;
}

const char *vmhost_start(const char *name) {
    if (!g_ready) return "the VM system isn't running";
    for (size_t i = 0; i < sizeof k_guests / sizeof k_guests[0]; i++) {
        if (strcmp(name, k_guests[i].name) != 0) continue;
        /* XIP: the code and constants run from flash, where the image is. */
        VmLoadVmResult r = vm_system_load_vm(&g_sys, k_guests[i].start,
                                             (size_t)(k_guests[i].end - k_guests[i].start),
                                             SPAWN_DATA_KB * 1024u, VM_BACKING_XIP, VM_BACKING_XIP);
        if (r.code == VM_SYS_ERR_FULL) return "no free VM slot";
        if (r.code == VM_SYS_ERR_NO_ARENA_SPACE) return "out of VM memory";
        if (r.code != VM_SYS_OK) return "the ELF didn't load";
        g_busy = true;
        return NULL;
    }
    return "no such guest";
}

bool vmhost_poll(void) {
    if (!g_busy) return false;
    bool ran = false;
    uint32_t start = host_platform_monotonic_ms(NULL);
    do {
        VmSchedStepResult r = vm_system_step(&g_sys);
        if (r == VM_SCHED_ALL_HALTED) { g_busy = false; break; }
        if (r != VM_SCHED_RAN) break;      /* idle: every VM is waiting */
        ran = true;
    } while (host_platform_monotonic_ms(NULL) - start < 1u);
    return ran;
}

bool vmhost_busy(void) { return g_busy; }

/* ---- Memory --------------------------------------------------------- */

void *_sbrk(intptr_t incr);              /* syscalls.c */
extern char _sdata, _ebss, _estack, _stack_size, _saxibss, _eaxibss, _heap_end;

static void region(const char *name, unsigned used, unsigned size) {
    printf("  %-26s %4u K of %4u K\n", name, (used + 1023u) / 1024u, (size + 1023u) / 1024u);
}

void vmhost_print_memory(void) {
    char *brk = _sbrk(0);
    printf("DTCM (128 K):\n");
    region("data and bss", (unsigned)(&_ebss - &_sdata), (unsigned)(&_estack - &_sdata) - (unsigned)(uintptr_t)&_stack_size);
    region("stack (reserved)", (unsigned)(uintptr_t)&_stack_size, (unsigned)(uintptr_t)&_stack_size);
    printf("AXI SRAM (512 K):\n");
    region("library and VM memory", (unsigned)(&_eaxibss - &_saxibss), (unsigned)(&_eaxibss - &_saxibss));
    region("heap (malloc)", (unsigned)(brk - &_eaxibss), (unsigned)(&_heap_end - &_eaxibss));
    if (!g_ready) {
        printf("VM system: not running\n");
        return;
    }
    printf("VM system:\n");
    region("local slab (per VM)", (unsigned)vm_system_local_bytes_used(&g_sys), (unsigned)slab_bytes_used(g_sys.local_slab) + (unsigned)slab_bytes_free(g_sys.local_slab));
    region("shared slab", (unsigned)vm_system_shared_bytes_used(&g_sys), (unsigned)slab_bytes_used(g_sys.shared_slab) + (unsigned)slab_bytes_free(g_sys.shared_slab));
    printf("  local slab peak %u K; %u of %u VMs loaded\n",
           (unsigned)(slab_bytes_peak(g_sys.local_slab) + 1023u) / 1024u,
           (unsigned)(vm_system_ready_count(&g_sys) + vm_system_blocked_count(&g_sys)), (unsigned)MAX_VMS);
}
