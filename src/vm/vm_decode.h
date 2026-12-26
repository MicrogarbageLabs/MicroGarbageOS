/* ============================================================
 *  vm_decode.h — internal: the interpreter's decoded operations, which
 *  its block cache keeps (vm_core.c) and the translator turns into
 *  machine code (vm_jit_t2.c). Not part of the API.
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef VM_DECODE_H
#define VM_DECODE_H

#include <stdint.h>

enum {
    DOP_SLOW = 0,                        /* 0: an empty entry's tag (0x0000) is illegal */
    DOP_ADDI, DOP_SLTI, DOP_SLTIU, DOP_XORI, DOP_ORI, DOP_ANDI,
    DOP_SLLI, DOP_SRLI, DOP_SRAI,
    DOP_ADD, DOP_SUB, DOP_SLL, DOP_SLT, DOP_SLTU, DOP_XOR,
    DOP_SRL, DOP_SRA, DOP_OR, DOP_AND,
    DOP_MUL, DOP_MULH, DOP_MULHSU, DOP_MULHU,
    DOP_DIV, DOP_DIVU, DOP_REM, DOP_REMU,
    DOP_LUI, DOP_AUIPC,
    DOP_LB, DOP_LH, DOP_LW, DOP_LBU, DOP_LHU,
    DOP_SB, DOP_SH, DOP_SW,
    DOP_BEQ, DOP_BNE, DOP_BLT, DOP_BGE, DOP_BLTU, DOP_BGEU,
    DOP_JAL, DOP_JALR,
    DOP_END,                                             /* a block's end: on to the next */
    DOP_FLW, DOP_FLD, DOP_FSW, DOP_FSD,
    DOP_FADD_S, DOP_FSUB_S, DOP_FMUL_S, DOP_FDIV_S,      /* FOP_ADD.. order; imm: the rm field */
    DOP_FADD_D, DOP_FSUB_D, DOP_FMUL_D, DOP_FDIV_D,
    DOP_FMADD_S, DOP_FMSUB_S, DOP_FNMSUB_S, DOP_FNMADD_S, /* imm: rm, and rs3 << 8 */
    DOP_FMADD_D, DOP_FMSUB_D, DOP_FNMSUB_D, DOP_FNMADD_D,
    DOP_FSGNJ_S, DOP_FSGNJ_D,                            /* imm: funct3, 0..2 */
    DOP_FCMP_S, DOP_FCMP_D,                              /* imm: funct3: 0 fle, 1 flt, 2 feq */
    DOP_FCVT_W_S, DOP_FCVT_W_D,                          /* to an integer; imm: rm, and 1 << 8 if unsigned */
    DOP_FCVT_S_W, DOP_FCVT_D_W,                          /* from one; the same */
    DOP_FMV_X_W, DOP_FMV_W_X,
};

typedef struct {
    int32_t  imm;                        /* the immediate or shift amount; DOP_SLOW's: the instruction's bits */
    uint8_t  op, rd, rs1;                /* rd: 32 where an integer op writes x0 */
    uint8_t  rs2 : 5, len : 3;           /* len: the instruction's size, 2 or 4 */
} Decoded;
_Static_assert(sizeof(Decoded) == 8, "Decoded: the block cache holds thousands");

#endif /* VM_DECODE_H */
