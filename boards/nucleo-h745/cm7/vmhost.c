/* ============================================================
 *  vmhost.c — see vmhost.h. A slimmed copy of examples/05_shell's
 *  host.c bring-up, with static memory and no OS underneath.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "vmhost.h"
#include "board.h"
#include "h745.h"
#include "guests.h"
#include "vm_console.h"
#include "storage/trashfs.h"
#include "vm/host_platform.h"
#include "vm/vm_host_fs.h"
#include "vm/vm_host_platform.h"
#include "vm/vm_host_stdio.h"
#include "vm/vm_host_transport.h"
#include "vm/vm_host_tui.h"
#include "vm/vm_jit.h"
#include "vm/vm_system.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The VMs' memory, in AXI SRAM (.axibss, h745_cm7.ld): DTCM is too small. */
enum {
    MAX_VMS       = 3,                     /* the shell, a program it runs, and a spare */
    SPAWN_DATA_KB = 16,                    /* each VM's data, heap and stack */
    SHARED_BYTES  = 16 * 1024,             /* what the slabs take for these two: */
    LOCAL_BYTES   = 160 * 1024,            /* vm_system_local_required(3, 16), rounded up */
};
#define AXI __attribute__((section(".axibss"), aligned(8)))
static uint8_t  g_shared[SHARED_BYTES] AXI;
static uint8_t  g_local[LOCAL_BYTES] AXI;
static VmSystem g_sys AXI;
static bool     g_ready, g_busy;

/* ---- The disks: trashfs RAM disks in D2's SRAM (.d2bss, h745_cm7.ld) */

enum { TD0_BYTES = 64 * 1024, HOST_BYTES = 224 * 1024 };   /* 288 K: all of it */
#define D2 __attribute__((section(".d2bss"), aligned(8)))
static uint8_t       g_td0[TD0_BYTES] D2;
static uint8_t       g_host[HOST_BYTES] D2;
static TrashfsVolume g_td0_vol, g_host_vol;

static bool put_file(TrashfsVolume *vol, const char *path, const void *data, uint32_t len) {
    TrashfsFile f;
    if (trashfs_open(vol, path, TRASHFS_O_CREAT | TRASHFS_O_TRUNC, &f) != TRASHFS_OK) return false;
    const uint8_t *p = data;
    uint32_t off = 0, w = 0;
    while (off < len && trashfs_write(&f, p + off, len - off, &w, 0) == TRASHFS_OK && w > 0) off += w;
    trashfs_close(&f);
    return off == len;
}

static const char k_readme[] =
    "Microgarbage OS on the Nucleo-H745ZI-Q.\n"
    "\n"
    "  /td0/    a RAM disk to write on (64 K): gone at reset\n"
    "  /host/   the programs built into the firmware, copied to a\n"
    "           second RAM disk (224 K) at boot\n"
    "\n"
    "Run one by name: cd /host, then snake.elf (or /host/snake.elf).\n"
    "Benchmarks: coremark.elf, linpack.elf (linpacks.elf: single\n"
    "precision), whetstone.elf; fputest.elf checks the FPU's bits.\n"
    "exit goes back to the board's command line; vm shell comes back.\n";

static const char *disks_init(void) {
    RCC_AHB2ENR |= RCC_AHB2ENR_SRAM123;    /* off after reset */
    (void)RCC_AHB2ENR;
    if (trashfs_format(g_td0, TD0_BYTES, 0, 0) != TRASHFS_OK ||
        trashfs_mount(&g_td0_vol, g_td0, TD0_BYTES) != TRASHFS_OK) return "/td0 didn't format";
    trashfs_mkdir(&g_td0_vol, "/home", 0);
    trashfs_mkdir(&g_td0_vol, "/tmp", 0);
    put_file(&g_td0_vol, "/readme.txt", k_readme, sizeof k_readme - 1);

    if (trashfs_format(g_host, HOST_BYTES, 0, 0) != TRASHFS_OK ||
        trashfs_mount(&g_host_vol, g_host, HOST_BYTES) != TRASHFS_OK) return "/host didn't format";
    for (unsigned i = 0; i < guest_app_count; i++) {
        char path[32];
        snprintf(path, sizeof path, "/%s", guest_apps[i].name);
        if (!put_file(&g_host_vol, path, guest_apps[i].start,
                      (uint32_t)(guest_apps[i].end - guest_apps[i].start)))
            return "/host is too small for the programs";
    }
    if (!vm_host_fs_mount_trashfs("td0", &g_td0_vol) ||
        !vm_host_fs_mount_trashfs("host", &g_host_vol)) return "the disks didn't mount";
    return NULL;
}

/* ---- Bring-up ------------------------------------------------------- */

/* The translator's code (vm/vm_jit.h): the ITCM, the M7's zero-wait
 * instruction RAM at 0, which nothing else uses. Its first KB left out,
 * so a null pointer's call still lands nowhere useful. Not cached, so
 * new code needs only a barrier before it runs. */
#define JIT_CODE      ((void *)0x00000400)
#define JIT_CODE_SIZE (64u * 1024u - 0x400u)

const char *vmhost_init(void) {
    vm_jit_set_code_buffer(JIT_CODE, JIT_CODE_SIZE);
    VmSystemConfig cfg = {
        .shared_storage      = g_shared,
        .shared_storage_size = sizeof g_shared,
        .local_storage       = g_local,
        .local_storage_size  = sizeof g_local,
        .max_vms             = MAX_VMS,
        .spawn_data_kb       = SPAWN_DATA_KB,
        .tick_source         = host_platform_monotonic_ms,
        .ticks_per_second    = 1000,
        /* A VM's turn: 20,000 instructions, about 0.2 ms translated (2
         * interpreted), not the default 5,000. Each turn costs the
         * scheduler about a thousand cycles: CoreMark 409 to 435. */
        .baseline_quantum     = 20000,
        .max_critical_overrun = 200000,
    };
    if (!vm_system_init(&g_sys, &cfg)) {
        static char why[96];
        snprintf(why, sizeof why, "vm_system_init failed: the local slab needs %u bytes, has %u",
                 (unsigned)vm_system_local_required(MAX_VMS, SPAWN_DATA_KB), (unsigned)LOCAL_BYTES);
        return why;
    }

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

    const char *err = disks_init();
    if (err) return err;
    g_ready = true;
    return NULL;
}

static const char *load(const Guest *g) {
    /* XIP: the code and constants run from flash, where the image is. */
    VmLoadVmResult r = vm_system_load_vm(&g_sys, g->start, (size_t)(g->end - g->start),
                                         SPAWN_DATA_KB * 1024u, VM_BACKING_XIP, VM_BACKING_XIP);
    if (r.code == VM_SYS_ERR_FULL) return "no free VM slot";
    if (r.code == VM_SYS_ERR_NO_ARENA_SPACE) return "out of VM memory";
    if (r.code != VM_SYS_OK) return "the ELF didn't load";
    g_busy = true;
    return NULL;
}

const char *vmhost_start(const char *name) {
    if (!g_ready) return "the VM system isn't running";
    if (!strcmp(name, guest_os_shell.name)) return load(&guest_os_shell);
    size_t n = strlen(name);
    for (unsigned i = 0; i < guest_app_count; i++) {
        const char *app = guest_apps[i].name;      /* "hello.elf": "hello" will do */
        if (!strcmp(name, app) || (!strncmp(name, app, n) && !strcmp(app + n, ".elf")))
            return load(&guest_apps[i]);
    }
    return "no such guest";
}

const char *vmhost_guests(void) {
    static char list[160];
    if (!list[0]) {
        size_t len = (size_t)snprintf(list, sizeof list, "%s", guest_os_shell.name);
        for (unsigned i = 0; i < guest_app_count && len < sizeof list; i++)
            len += (size_t)snprintf(list + len, sizeof list - len, "|%.*s",
                                    (int)(strlen(guest_apps[i].name) - 4), guest_apps[i].name);
    }
    return list;
}

/* The interpreter's speed: guest instructions, and the M7's cycles
 * spent stepping them (vm_system_step, the ECALLs included). */
static uint64_t g_insns, g_cycles;

static uint64_t retired(void) {
    uint64_t n = 0;
    for (unsigned i = 0; i < VM_SCHED_MAX_VMS; i++)
        if (g_sys.vms[i]) n += g_sys.vms[i]->instructions_retired;
    return n;
}

bool vmhost_poll(void) {
    if (!g_busy) return false;
    bool ran = false;
    uint32_t start = host_platform_monotonic_ms(NULL);
    uint32_t c0 = DWT_CYCCNT;
    uint64_t n0 = retired();
    do {
        VmSchedStepResult r = vm_system_step(&g_sys);
        if (r == VM_SCHED_ALL_HALTED) { g_busy = false; break; }
        if (r != VM_SCHED_RAN) break;      /* idle: every VM is waiting */
        ran = true;
    } while (host_platform_monotonic_ms(NULL) - start < 1u);
    uint64_t n1 = retired();               /* less, if a VM halted and left */
    if (n1 > n0) g_insns += n1 - n0;
    g_cycles += DWT_CYCCNT - c0;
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
    printf("  /td0  %4u K free of %4u K;  /host %4u K free of %4u K\n",
           (unsigned)(trashfs_free_blocks(&g_td0_vol) * TRASHFS_BLOCK_SIZE / 1024u), TD0_BYTES / 1024u,
           (unsigned)(trashfs_free_blocks(&g_host_vol) * TRASHFS_BLOCK_SIZE / 1024u), HOST_BYTES / 1024u);
    unsigned mhz = (unsigned)(board_clock()->sys_hz / 1000000u);
    if (g_cycles) {                        /* since the last mem */
        unsigned mips10 = (unsigned)(g_insns * mhz * 10u / g_cycles);
        printf("  the VMs ran %u thousand instructions in %u ms of stepping: %u.%u million a second\n",
               (unsigned)(g_insns / 1000u), (unsigned)(g_cycles / (mhz * 1000u)), mips10 / 10u, mips10 % 10u);
    }
    g_insns = g_cycles = 0;
    printf("  local slab peak %u K; %u of %u VMs loaded\n",
           (unsigned)(slab_bytes_peak(g_sys.local_slab) + 1023u) / 1024u,
           (unsigned)(vm_system_ready_count(&g_sys) + vm_system_blocked_count(&g_sys)), (unsigned)MAX_VMS);
}
