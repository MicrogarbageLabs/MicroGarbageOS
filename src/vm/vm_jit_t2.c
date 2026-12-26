/* ============================================================
 *  vm_jit_t2.c — the block translator for Thumb-2 (vm_jit_t2.h): a
 *  prototype. Each of the interpreter's blocks becomes a function, its
 *  instructions one after another with the guest's registers in memory
 *  (VmCpu's regs: r0 points at them) and no register allocation:
 *
 *    r0  the guest's registers         r1  the regions and the count (VmJitCtx)
 *    r2, r3, r12, r4  scratch          (r4 saved: push {r4, lr} on entry)
 *
 *  Blocks chain: one takes its instruction count off ctx->left as it
 *  starts (and returns, untouched, if that would go below 0), so an exit
 *  to a known PC can branch straight to that PC's block, past its PUSH.
 *  Each such exit returns to the interpreter at first, with its own
 *  address; the interpreter links it (vm_jit_link) once the block it
 *  goes to is translated.
 *
 *  A load or store checks its address as the interpreter's fast path
 *  does (alignment, then the region's length from its top two bits) and
 *  on a miss stops before it: the interpreter runs it, faults included.
 *  An operation this doesn't translate (DOP_SLOW, division, MULHSU, the
 *  F and D extensions') stops the block the same way. So every result
 *  and trap is the interpreter's own, and the code needs no knowledge of
 *  them.
 *
 *  It's C that writes bytes, so it builds on any host (to look at its
 *  output there); only a Thumb-2 host can run them.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#include "vm_jit_t2.h"
#include "vm/vm_core.h"

#include <stddef.h>
#include <string.h>

static uint8_t *g_buf;
static uint32_t g_size, g_used, g_epoch;

void vm_jit_set_code_buffer(void *buf, uint32_t size) {
    g_buf  = (uint8_t *)buf;
    g_size = buf ? size & ~3u : 0;
    g_used = 0;
    vm_code_changed();                         /* the blocks pointing at the old code go too */
}

uint32_t vm_jit_room(void) { return g_buf ? g_size - g_used : 0; }
void     vm_jit_reset(void) { g_used = 0; g_epoch++; }
uint32_t vm_jit_epoch(void) { return g_epoch; }

/* ---- The emitter: halfwords into the buffer ---- */

typedef struct {
    uint16_t *p, *end;
    int       ok;                              /* 0 once it ran out of room */
} Em;

static void h16(Em *e, uint32_t v) {
    if (e->p < e->end) *e->p++ = (uint16_t)v;
    else e->ok = 0;
}
static void h32(Em *e, uint32_t hw1, uint32_t hw2) { h16(e, hw1); h16(e, hw2); }

enum { R0 = 0, R1, R2, R3, R4, R12 = 12 };
enum { XB = R0, MB = R1 };                     /* the guest's registers, the regions */
enum { C_EQ = 0, C_NE = 1, C_HS = 2, C_LO = 3, C_MI = 4, C_HI = 8, C_GE = 10, C_LT = 11 };
enum { SH_LSL = 0, SH_LSR = 1, SH_ASR = 2 };
#define XOFF(r) (4u * (r))                     /* a guest register's offset from r0 */

/* LDR.W / STR.W Rt, [Rn, #imm12] (T3) */
static void ldr_imm(Em *e, int rt, int rn, uint32_t off) { h32(e, 0xF8D0u | rn, ((uint32_t)rt << 12) | off); }
static void str_imm(Em *e, int rt, int rn, uint32_t off) { h32(e, 0xF8C0u | rn, ((uint32_t)rt << 12) | off); }

/* MOVW / MOVT Rd, #imm16 (T3, T1) */
static void mov16(Em *e, uint32_t base, int rd, uint32_t v) {
    h32(e, base | (((v >> 11) & 1u) << 10) | ((v >> 12) & 0xFu),
        (((v >> 8) & 7u) << 12) | ((uint32_t)rd << 8) | (v & 0xFFu));
}
static void mov32(Em *e, int rd, uint32_t v) {
    mov16(e, 0xF240u, rd, v & 0xFFFFu);                 /* MOVW */
    if (v >> 16) mov16(e, 0xF2C0u, rd, v >> 16);        /* MOVT */
}

/* ADDW / SUBW Rd, Rn, #imm12 (T4) */
static void addsubw(Em *e, uint32_t base, int rd, int rn, uint32_t v) {
    h32(e, base | (((v >> 11) & 1u) << 10) | rn, (((v >> 8) & 7u) << 12) | ((uint32_t)rd << 8) | (v & 0xFFu));
}
/* MOV Rd, Rm (T1, any registers) */
static void mov_reg(Em *e, int rd, int rm) {
    h16(e, 0x4600u | ((uint32_t)(rd >> 3) << 7) | ((uint32_t)rm << 3) | (rd & 7));
}
/* Rd = Rn + imm, imm within ±4095 (an ADDI's is 12 bits, signed) */
static void add_imm(Em *e, int rd, int rn, int32_t imm) {
    if (imm > 0)      addsubw(e, 0xF200u, rd, rn, (uint32_t)imm);
    else if (imm < 0) addsubw(e, 0xF2A0u, rd, rn, (uint32_t)-imm);
    else if (rd != rn) mov_reg(e, rd, rn);
}

/* Data processing, register, with an immediate shift (T2/T3):
 * AND EA00, ORR EA40, EOR EA80, ADD EB00, SUB EBA0. */
enum { DP_AND = 0xEA00, DP_ORR = 0xEA40, DP_EOR = 0xEA80, DP_ADD = 0xEB00, DP_SUB = 0xEBA0 };
static void dp_reg(Em *e, uint32_t op, int rd, int rn, int rm, int type, uint32_t amt) {
    h32(e, op | (uint32_t)rn,
        (((amt >> 2) & 7u) << 12) | ((uint32_t)rd << 8) | ((amt & 3u) << 6) | ((uint32_t)type << 4) | (uint32_t)rm);
}
/* LSL/LSR/ASR Rd, Rm, #amt, 1..31: MOV.W with a shift (ORR, Rn = 1111) */
static void shift_imm(Em *e, int rd, int rm, int type, uint32_t amt) { dp_reg(e, DP_ORR, rd, 15, rm, type, amt); }
/* LSL/LSR/ASR.W Rd, Rn, Rm (T2): FA00, FA20, FA40 */
static void shift_reg(Em *e, int type, int rd, int rn, int rm) {
    h32(e, 0xFA00u | ((uint32_t)type << 5) | (uint32_t)rn, 0xF000u | ((uint32_t)rd << 8) | (uint32_t)rm);
}
/* CMP.W Rn, Rm (T3) */
static void cmp_reg(Em *e, int rn, int rm) { h32(e, 0xEBB0u | (uint32_t)rn, 0x0F00u | (uint32_t)rm); }
/* TST / AND / BIC with an immediate below 256 (T1, no rotation) */
static void tst_imm8(Em *e, int rn, uint32_t v) { h32(e, 0xF010u | (uint32_t)rn, 0x0F00u | v); }
static void and_imm8(Em *e, int rd, int rn, uint32_t v) { h32(e, 0xF000u | (uint32_t)rn, ((uint32_t)rd << 8) | v); }
static void bic_imm8(Em *e, int rd, int rn, uint32_t v) { h32(e, 0xF020u | (uint32_t)rn, ((uint32_t)rd << 8) | v); }
/* MOV.W Rd, #imm8 (T2, flags untouched) */
static void movi8(Em *e, int rd, uint32_t v) { h32(e, 0xF04Fu, ((uint32_t)rd << 8) | v); }
/* UBFX Rd, Rn, #lsb, #width */
static void ubfx(Em *e, int rd, int rn, uint32_t lsb, uint32_t width) {
    h32(e, 0xF3C0u | (uint32_t)rn, (((lsb >> 2) & 7u) << 12) | ((uint32_t)rd << 8) | ((lsb & 3u) << 6) | (width - 1u));
}
/* IT <c>, for one instruction */
static void it1(Em *e, int c) { h16(e, 0xBF08u | ((uint32_t)c << 4)); }
/* MUL, SMULL, UMULL */
static void mul(Em *e, int rd, int rn, int rm) { h32(e, 0xFB00u | (uint32_t)rn, 0xF000u | ((uint32_t)rd << 8) | (uint32_t)rm); }
static void mull(Em *e, uint32_t base, int lo, int hi, int rn, int rm) {
    h32(e, base | (uint32_t)rn, ((uint32_t)lo << 12) | ((uint32_t)hi << 8) | (uint32_t)rm);
}
/* Loads and stores, register offset (T2): Rt, [Rn, Rm] */
enum { M_LDR = 0xF850, M_LDRB = 0xF810, M_LDRH = 0xF830, M_LDRSB = 0xF910, M_LDRSH = 0xF930,
       M_STR = 0xF840, M_STRB = 0xF800, M_STRH = 0xF820 };
static void mem_reg(Em *e, uint32_t op, int rt, int rn, int rm) {
    h32(e, op | (uint32_t)rn, ((uint32_t)rt << 12) | (uint32_t)rm);
}
/* B<c>.W (T3), to be patched: room for it now */
static uint16_t *bcond_later(Em *e) { uint16_t *at = e->p; h32(e, 0, 0); return at; }
static void bcond_patch(uint16_t *at, int c, const uint16_t *to) {
    int32_t off = (int32_t)((const uint8_t *)to - ((const uint8_t *)at + 4));
    uint32_t u = (uint32_t)off;
    at[0] = (uint16_t)(0xF000u | (((u >> 20) & 1u) << 10) | ((uint32_t)c << 6) | ((u >> 12) & 0x3Fu));
    at[1] = (uint16_t)(0x8000u | (((u >> 18) & 1u) << 13) | (((u >> 19) & 1u) << 11) | ((u >> 1) & 0x7FFu));
}

/* MOVW + MOVT, both: a fixed size, so an exit can be rewritten */
static void mov32_fixed(Em *e, int rd, uint32_t v) {
    mov16(e, 0xF240u, rd, v & 0xFFFFu);
    mov16(e, 0xF2C0u, rd, v >> 16);
}
/* Returns to the interpreter: r0 the PC, r1 what to do (VM_JIT_*). */
static void ret(Em *e, uint32_t what) {
    h16(e, 0x2100u | what);                    /* MOVS r1, #what */
    h16(e, 0xBD10u);                           /* POP {r4, pc} */
}
static void exit_to(Em *e, uint32_t pc, uint32_t what) { mov32(e, R0, pc); ret(e, what); }
/* An exit to a known PC, linkable: returns it and its own address,
 * until vm_jit_link writes a B.W over its first four bytes. */
static void exit_link(Em *e, uint32_t pc) {
    uint32_t self = (uint32_t)(uintptr_t)e->p;
    mov32_fixed(e, R0, pc);
    mov32_fixed(e, R1, self);
    h16(e, 0xBD10u);                           /* POP {r4, pc} */
}
#define LEFT ((uint32_t)offsetof(VmJitCtx, left))

void vm_jit_link(uint32_t exit, VmJitBlockFn to) {
    uintptr_t at = (uintptr_t)exit, dst = ((uintptr_t)to & ~(uintptr_t)1) + 2u;   /* past the PUSH */
    if (!g_buf || at < (uintptr_t)g_buf || at + 4u > (uintptr_t)(g_buf + g_used) || (at & 1u)) return;
    int32_t  off = (int32_t)(dst - (at + 4u));
    uint32_t u = (uint32_t)off, sgn = (u >> 31) & 1u;
    uint32_t j1 = (~((u >> 23) & 1u) ^ sgn) & 1u, j2 = (~((u >> 22) & 1u) ^ sgn) & 1u;
    uint16_t *h = (uint16_t *)at;
    h[0] = (uint16_t)(0xF000u | (sgn << 10) | ((u >> 12) & 0x3FFu));                 /* B.W (T4) */
    h[1] = (uint16_t)(0x9000u | (j1 << 13) | (j2 << 11) | ((u >> 1) & 0x7FFu));
#if defined(__thumb2__)
    __asm__ volatile("dsb\n\tisb" ::: "memory");
#endif
}

/* ---- The translator ---- */

static int translatable(uint8_t op) {
    switch (op) {
    case DOP_SLOW: case DOP_MULHSU:
    case DOP_DIV: case DOP_DIVU: case DOP_REM: case DOP_REMU:
        return 0;
    default:
        return op < DOP_END;                   /* the integer ones; not F or D */
    }
}

typedef struct {
    uint16_t *br;                              /* the branch to it */
    int       cond;
} Stop;

/* A load's or store's address into r3 (the region's base) and r12 (the
 * offset), the two checks branching to stops[] (pc's operation k). */
static int mem_check(Em *e, const Decoded *d, uint32_t n, int store, Stop *stops, int ns) {
    ldr_imm(e, R2, XB, XOFF(d->rs1));
    add_imm(e, R2, R2, d->imm);
    if (n > 1) {
        tst_imm8(e, R2, n - 1u);                           /* misaligned: the interpreter traps */
        stops[ns].br = bcond_later(e); stops[ns++].cond = C_NE;
    }
    shift_imm(e, R3, R2, SH_LSR, 30);                      /* the region */
    dp_reg(e, DP_ADD, R3, MB, R3, SH_LSL, 4);              /* its VmJitRegion */
    ubfx(e, R12, R2, 0, 30);                               /* the offset */
    ldr_imm(e, R4, R3, store ? offsetof(VmJitRegion, wlen) : offsetof(VmJitRegion, len));
    addsubw(e, 0xF200u, R2, R12, n);                       /* its end */
    cmp_reg(e, R2, R4);
    stops[ns].br = bcond_later(e); stops[ns++].cond = C_HI;   /* past the end, or none */
    ldr_imm(e, R3, R3, offsetof(VmJitRegion, base));
    return ns;
}

VmJitBlockFn vm_jit_translate(const Decoded *ops, uint32_t n, uint32_t pc0) {
    if (!g_buf || n == 0 || n > 32) return NULL;
    /* All of it, or (an ECALL, a CSR, a division...) all but its last:
     * a block that would stop partway, a float block's, runs faster in
     * the interpreter, whole. */
    for (uint32_t k = 0; k + 1u < n; k++)
        if (!translatable(ops[k].op)) return NULL;
    if (n == 1 && !translatable(ops[0].op)) return NULL;
    if (vm_jit_room() < VM_JIT_BLOCK_MAX) return NULL;

    uint16_t *const start = (uint16_t *)(g_buf + g_used);
    Em e = { start, (uint16_t *)(g_buf + g_size), 1 };
    Stop     stops[64];                        /* two a load or store at most */
    uint8_t  stop_k[64];
    uint32_t stop_pc[64];
    int      ns = 0, ended = 0;
    uint32_t pc = pc0;

    h16(&e, 0xB510u);                          /* PUSH {r4, lr}; a chained block comes in after it */
    ldr_imm(&e, R2, R1, LEFT);                 /* its instructions off the count, */
    h32(&e, 0xF1B0u | R2, (R2 << 8) | n);      /* SUBS.W r2, r2, #n */
    uint16_t *const no_time = bcond_later(&e); /* or back, if there's not that much left */
    str_imm(&e, R2, R1, LEFT);

    for (uint32_t k = 0; k < n && !ended; k++) {
        const Decoded *d = &ops[k];
        const int ns0 = ns;
        if (!translatable(d->op)) {            /* the interpreter, from here */
            ldr_imm(&e, R2, R1, LEFT);
            addsubw(&e, 0xF200u, R2, R2, n - k);   /* the count back for those not run */
            str_imm(&e, R2, R1, LEFT);
            exit_to(&e, pc, VM_JIT_STOP);
            ended = 1;
            break;
        }
        const uint32_t rd = XOFF(d->rd), rs1 = XOFF(d->rs1), rs2 = XOFF(d->rs2);
        const uint32_t imm = (uint32_t)d->imm;
        switch (d->op) {
        case DOP_ADDI:
            if (d->rs1 == 0) mov32(&e, R2, imm);
            else { ldr_imm(&e, R2, XB, rs1); add_imm(&e, R2, R2, d->imm); }
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_SLTI: case DOP_SLTIU:
            ldr_imm(&e, R2, XB, rs1);
            mov32(&e, R3, imm);
            cmp_reg(&e, R2, R3);
            movi8(&e, R2, 0);
            it1(&e, d->op == DOP_SLTI ? C_LT : C_LO);
            movi8(&e, R2, 1);
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_XORI: case DOP_ORI: case DOP_ANDI:
            ldr_imm(&e, R2, XB, rs1);
            mov32(&e, R3, imm);
            dp_reg(&e, d->op == DOP_XORI ? DP_EOR : d->op == DOP_ORI ? DP_ORR : DP_AND, R2, R2, R3, SH_LSL, 0);
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_SLLI: case DOP_SRLI: case DOP_SRAI:
            ldr_imm(&e, R2, XB, rs1);
            if (imm & 31u)
                shift_imm(&e, R2, R2, d->op == DOP_SLLI ? SH_LSL : d->op == DOP_SRLI ? SH_LSR : SH_ASR, imm & 31u);
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_ADD: case DOP_SUB: case DOP_XOR: case DOP_OR: case DOP_AND:
        case DOP_SLL: case DOP_SRL: case DOP_SRA: case DOP_SLT: case DOP_SLTU:
        case DOP_MUL: case DOP_MULH: case DOP_MULHU:
            ldr_imm(&e, R2, XB, rs1);
            ldr_imm(&e, R3, XB, rs2);
            switch (d->op) {
            case DOP_ADD: dp_reg(&e, DP_ADD, R2, R2, R3, SH_LSL, 0); break;
            case DOP_SUB: dp_reg(&e, DP_SUB, R2, R2, R3, SH_LSL, 0); break;
            case DOP_XOR: dp_reg(&e, DP_EOR, R2, R2, R3, SH_LSL, 0); break;
            case DOP_OR:  dp_reg(&e, DP_ORR, R2, R2, R3, SH_LSL, 0); break;
            case DOP_AND: dp_reg(&e, DP_AND, R2, R2, R3, SH_LSL, 0); break;
            case DOP_SLL: case DOP_SRL: case DOP_SRA:          /* RISC-V shifts by the low 5 bits */
                and_imm8(&e, R3, R3, 31);
                shift_reg(&e, d->op == DOP_SLL ? SH_LSL : d->op == DOP_SRL ? SH_LSR : SH_ASR, R2, R2, R3);
                break;
            case DOP_SLT: case DOP_SLTU:
                cmp_reg(&e, R2, R3);
                movi8(&e, R2, 0);
                it1(&e, d->op == DOP_SLT ? C_LT : C_LO);
                movi8(&e, R2, 1);
                break;
            case DOP_MUL:   mul(&e, R2, R2, R3); break;
            case DOP_MULH:  mull(&e, 0xFB80u, R12, R2, R2, R3); break;   /* SMULL r12, r2, r2, r3 */
            default:        mull(&e, 0xFBA0u, R12, R2, R2, R3); break;   /* UMULL */
            }
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_LUI:
            mov32(&e, R2, imm);
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_AUIPC:
            mov32(&e, R2, pc + imm);
            str_imm(&e, R2, XB, rd);
            break;
        case DOP_LB: case DOP_LBU: case DOP_LH: case DOP_LHU: case DOP_LW: {
            const uint32_t sz = d->op == DOP_LW ? 4u : (d->op == DOP_LH || d->op == DOP_LHU) ? 2u : 1u;
            ns = mem_check(&e, d, sz, 0, stops, ns);
            mem_reg(&e, d->op == DOP_LW ? M_LDR : d->op == DOP_LH ? M_LDRSH : d->op == DOP_LHU ? M_LDRH
                        : d->op == DOP_LB ? M_LDRSB : M_LDRB, R2, R3, R12);
            str_imm(&e, R2, XB, rd);
            break;
        }
        case DOP_SB: case DOP_SH: case DOP_SW: {
            const uint32_t sz = d->op == DOP_SW ? 4u : d->op == DOP_SH ? 2u : 1u;
            ns = mem_check(&e, d, sz, 1, stops, ns);
            ldr_imm(&e, R2, XB, rs2);
            mem_reg(&e, d->op == DOP_SW ? M_STR : d->op == DOP_SH ? M_STRH : M_STRB, R2, R3, R12);
            break;
        }
        case DOP_BEQ: case DOP_BNE: case DOP_BLT: case DOP_BGE: case DOP_BLTU: case DOP_BGEU: {
            static const uint8_t k_cond[] = { C_EQ, C_NE, C_LT, C_GE, C_LO, C_HS };
            const uint32_t to = pc + imm;
            ldr_imm(&e, R2, XB, rs1);
            ldr_imm(&e, R3, XB, rs2);
            cmp_reg(&e, R2, R3);
            uint16_t *taken = bcond_later(&e);
            exit_link(&e, pc + d->len);                        /* not taken */
            bcond_patch(taken, k_cond[d->op - DOP_BEQ], e.p);
            exit_link(&e, to);                                 /* taken */
            ended = 1;
            break;
        }
        case DOP_JAL:
            if (d->rd != 32) { mov32(&e, R2, pc + d->len); str_imm(&e, R2, XB, rd); }
            exit_link(&e, pc + imm);
            ended = 1;
            break;
        case DOP_JALR:
            ldr_imm(&e, R2, XB, rs1);                          /* rs1 before rd is written */
            add_imm(&e, R2, R2, d->imm);
            bic_imm8(&e, R2, R2, 1);
            if (d->rd != 32) { mov32(&e, R3, pc + d->len); str_imm(&e, R3, XB, rd); }
            mov_reg(&e, R0, R2);
            ret(&e, VM_JIT_NEXT);
            ended = 1;
            break;
        default:                                               /* not reached: translatable() */
            exit_to(&e, pc, VM_JIT_STOP);
            ended = 1;
            break;
        }
        for (int i = ns0; i < ns; i++) { stop_k[i] = (uint8_t)k; stop_pc[i] = pc; }
        pc += d->len;
    }
    if (!ended) exit_link(&e, pc);             /* a block cut short: on to the next */

    if (e.ok) {                                /* out of time: back, the count untouched */
        bcond_patch(no_time, C_MI, e.p);
        exit_to(&e, pc0, VM_JIT_NEXT);
    }
    for (int i = 0; i < ns; i++) {             /* the stops: that instruction in the interpreter */
        if (!e.ok) break;
        bcond_patch(stops[i].br, stops[i].cond, e.p);
        ldr_imm(&e, R2, R1, LEFT);
        addsubw(&e, 0xF200u, R2, R2, n - stop_k[i]);   /* the count back for those not run */
        str_imm(&e, R2, R1, LEFT);
        exit_to(&e, stop_pc[i], VM_JIT_STEP);
    }
    if (!e.ok) return NULL;

    uint32_t bytes = (uint32_t)((uint8_t *)e.p - (uint8_t *)start);
    g_used += (bytes + 3u) & ~3u;
#if defined(__thumb2__)
    __asm__ volatile("dsb\n\tisb" ::: "memory");              /* the new code, before it runs */
#endif
    return (VmJitBlockFn)((uintptr_t)start | 1u);              /* Thumb */
}
