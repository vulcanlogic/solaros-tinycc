/* SPDX-License-Identifier: LGPL-2.0-or-later
 * RV32IMAF backend. The frontend represents scalars as integer words;
 * the ILP32F calling convention transfers named floats through fa0-fa7.
 * s2-s6 hold frontend registers; s0 is the incoming stack pointer.
 */
#ifdef TARGET_DEFS_ONLY
#define NB_REGS 5
#define RC_INT 1
#define RC_FLOAT 2
#define RC_R0 4
#define RC_R1 8
#define RC_R2 16
#define RC_R3 32
#define RC_IRET RC_R0
#define RC_IRE2 RC_R1
#define RC_FRET RC_R0
#define REG_IRET 0
#define REG_IRE2 1
#define REG_FRET 0
#define PTR_SIZE 4
#define LDOUBLE_SIZE 8
#define LDOUBLE_ALIGN 8
#define MAX_ALIGN 16
#define CHAR_IS_UNSIGNED
#define TCC_USING_DOUBLE_FOR_LDOUBLE 1
#define PROMOTE_RET
#else
#define USING_GLOBALS
#include "tcc.h"

ST_DATA const char *const target_machine_defs =
    "__riscv\0__riscv_xlen 32\0__riscv_float_abi_single\0__riscv_flen "
    "32\0__riscv_mul\0__riscv_div\0";
ST_DATA const int reg_classes[NB_REGS] = {
    RC_INT | RC_FLOAT | RC_R0, RC_INT | RC_FLOAT | RC_R1, RC_INT | RC_FLOAT | RC_R2,
    RC_INT | RC_FLOAT | RC_R3, RC_INT | RC_FLOAT,
};
enum {
    ZERO = 0,
    RA = 1,
    SP = 2,
    T0 = 5,
    T1 = 6,
    T2 = 7,
    FP = 8,
    A0 = 10,
    R0 = 18,
    CMP = 29,
    ADDRESS = 30,
    TEMP = 31
};
static int rv_frame_at, rv_outgoing, rv_va_offset, rv_saved;

static void rv_word(unsigned word)
{
    if (nocode_wanted)
        return;
    if (ind + 4 > cur_text_section->data_allocated)
        section_realloc(cur_text_section, ind + 4);
    write32le(cur_text_section->data + ind, word);
    ind += 4;
}
static unsigned rv_i(int opcode, int funct, int rd, int rs, int imm)
{
    return ((unsigned)imm & 0xfff) << 20 | rs << 15 | funct << 12 | rd << 7 | opcode;
}
static unsigned rv_r(int funct7, int funct3, int rd, int left, int right)
{
    return funct7 << 25 | right << 20 | left << 15 | funct3 << 12 | rd << 7 | 0x33;
}
static void rv_move(int to, int from)
{
    if (to != from)
        rv_word(rv_i(0x13, 0, to, from, 0));
}
static unsigned rv_hi(int32_t value)
{
    return ((uint32_t)value + 0x800u) & 0xfffff000u;
}
static void rv_constant(int to, uint32_t value, Sym *symbol)
{
    if (symbol) {
        if (nocode_wanted)
            return;
        rv_word(0x0080006f); /* jal zero,8: skip absolute word */
        greloca(cur_text_section, symbol, ind, R_RISCV_32, (int32_t)value);
        rv_word(0);
        rv_word(to << 7 | 0x17);
        rv_word(rv_i(3, 2, to, to, -4));
    } else if ((int32_t)value >= -2048 && (int32_t)value <= 2047) {
        rv_word(rv_i(0x13, 0, to, ZERO, value));
    } else {
        rv_word(rv_hi(value) | to << 7 | 0x37);
        rv_word(rv_i(0x13, 0, to, to, value));
    }
}
static void rv_address(int to, int base, int offset)
{
    if (offset >= -2048 && offset <= 2047)
        rv_word(rv_i(0x13, 0, to, base, offset));
    else {
        int scratch = to == base ? TEMP : to;
        rv_constant(scratch, offset, NULL);
        rv_word(rv_r(0, 0, to, base, scratch));
    }
}
static void rv_memory(int reg, int base, int offset, int size, int write, int sign)
{
    int funct = size == 4 ? 2 : size == 2 ? 1 : 0;
    if (offset < -2048 || offset > 2047) {
        int scratch = reg == ADDRESS || base == ADDRESS ? TEMP : ADDRESS;
        rv_address(scratch, base, offset);
        base = scratch;
        offset = 0;
    }
    if (write)
        rv_word(((unsigned)offset & 0xfe0) << 20 | reg << 20 | base << 15 | funct << 12 |
                ((unsigned)offset & 31) << 7 | 0x23);
    else
        rv_word(rv_i(3, funct + (size < 4 && !sign ? 4 : 0), reg, base, offset));
}
static void rv_fput(int fp, int integer)
{
    rv_word(0xf0000053u | integer << 15 | fp << 7);
}
static void rv_fget(int integer, int fp)
{
    rv_word(0xe0000053u | fp << 15 | integer << 7);
}
static int rv_scalar_size(CType *type)
{
    int alignment, size = type_size(type, &alignment);
    if (type->t & VT_ARRAY)
        return 4; /* array-to-pointer conversion */
    if (size > 8 || (type->t & VT_BTYPE) == VT_STRUCT)
        tcc_error("RISC-V prototype requires scalar values or pointers");
    return size;
}
static void rv_load(int to, SValue *value)
{
    int kind = value->r & VT_VALMASK, type = value->type.t & VT_BTYPE;
    int size = rv_scalar_size(&value->type), base, offset = (int)value->c.i;
    if (size == 8)
        size = 4; /* The generic frontend loads/stores pairs separately. */
    if (type == VT_FUNC)
        size = 4;
    if (value->r & VT_LVAL) {
        if (kind == VT_LOCAL)
            base = FP;
        else if (kind == VT_LLOCAL) {
            rv_memory(ADDRESS, FP, offset, 4, 0, 0);
            base = ADDRESS;
            offset = 0;
        } else if (kind == VT_CONST) {
            rv_constant(ADDRESS, value->c.i, value->r & VT_SYM ? value->sym : NULL);
            base = ADDRESS;
            offset = 0;
        } else if (kind < NB_REGS) {
            base = kind + R0;
            offset = 0;
        } else {
            tcc_error("unsupported RISC-V lvalue");
            return;
        }
        rv_memory(to, base, offset, size, 0, !(value->type.t & VT_UNSIGNED) && type != VT_BOOL);
    } else if (kind == VT_CONST) {
        rv_constant(to, value->c.i, value->r & VT_SYM ? value->sym : NULL);
    } else if (kind == VT_LOCAL) {
        rv_address(to, FP, offset);
    } else if (kind < NB_REGS) {
        rv_move(to, kind + R0);
    } else if (kind == VT_CMP) {
        if (offset == TOK_NE)
            rv_move(to, CMP);
        else if (offset == TOK_EQ) {
            rv_word(rv_i(0x13, 4, to, CMP, 1));
        } else
            tcc_error("unsupported RISC-V comparison state");
    } else if (kind == VT_JMP || kind == VT_JMPI) {
        int end;
        rv_constant(to, kind & 1, NULL);
        end = gjmp(0);
        gsym(offset);
        rv_constant(to, (kind & 1) ^ 1, NULL);
        gsym(end);
    } else
        tcc_error("unsupported RISC-V value");
}
ST_FUNC void load(int reg, SValue *value)
{
    rv_load(reg + R0, value);
}
ST_FUNC void store(int reg, SValue *value)
{
    int kind = value->r & VT_VALMASK, size = rv_scalar_size(&value->type);
    if (size == 8)
        size = 4;
    int base, offset = (int)value->c.i;
    if (kind == VT_LOCAL)
        base = FP;
    else if (kind == VT_CONST) {
        rv_constant(ADDRESS, value->c.i, value->r & VT_SYM ? value->sym : NULL);
        base = ADDRESS;
        offset = 0;
    } else if (kind < NB_REGS) {
        base = kind + R0;
        offset = 0;
    } else {
        tcc_error("unsupported RISC-V store");
        return;
    }
    rv_memory(reg + R0, base, offset, size, 1, 0);
}
ST_FUNC void o(unsigned word)
{
    rv_word(word);
}
ST_FUNC void gen_fill_nops(int bytes)
{
    if (nocode_wanted)
        return;
    while (bytes >= 4) {
        rv_word(0x13);
        bytes -= 4;
    }
    if (bytes) {
        if (ind + bytes > cur_text_section->data_allocated)
            section_realloc(cur_text_section, ind + bytes);
        memset(cur_text_section->data + ind, 0, bytes);
        ind += bytes;
    }
}
static void rv_patch_jump(int at, int target)
{
    int32_t delta = target - at;
    write32le(cur_text_section->data + at, rv_hi(delta) | TEMP << 7 | 0x17);
    write32le(cur_text_section->data + at + 4, rv_i(0x67, 0, ZERO, TEMP, delta));
}
ST_FUNC int gjmp(int next)
{
    if (nocode_wanted)
        return next;
    int at = ind;
    rv_word(0);
    rv_word(0);
    rv_word(next);
    return at + 8;
}
ST_FUNC void gjmp_addr(int address)
{
    if (nocode_wanted)
        return;
    int at = ind;
    rv_word(0);
    rv_word(0);
    rv_patch_jump(at, address);
}
ST_FUNC void gsym_addr(int list, int address)
{
    while (list) {
        int next = read32le(cur_text_section->data + list);
        rv_patch_jump(list - 8, address);
        list = next;
    }
}
ST_FUNC int gjmp_append(int head, int tail)
{
    if (!head)
        return tail;
    int at = head;
    while (read32le(cur_text_section->data + at))
        at = read32le(cur_text_section->data + at);
    write32le(cur_text_section->data + at, tail);
    return head;
}
ST_FUNC int gjmp_cond(int op, int list)
{
    if (op != TOK_EQ && op != TOK_NE)
        tcc_error("unsupported RISC-V branch predicate");
    /* beq/bne cmp,zero,+16 skips the branch and its list word. */
    rv_word(CMP << 15 | (op == TOK_EQ ? 1 : 0) << 12 | 8 << 8 | 0x63);
    return gjmp(list);
}
ST_FUNC void gen_opi(int op)
{
    gv2(RC_INT, RC_INT);
    int left = vtop[-1].r + R0, right = vtop->r + R0, rd = left, funct = 0, high = 0;
    switch (op) {
    case TOK_ADDC1:
        rv_word(rv_r(0, 0, T0, left, right));
        rv_word(rv_r(0, 3, CMP, T0, left));
        rv_move(rd, T0);
        vtop--;
        return;
    case TOK_SUBC1:
        rv_word(rv_r(0, 3, CMP, left, right));
        rv_word(rv_r(32, 0, rd, left, right));
        vtop--;
        return;
    case TOK_ADDC2:
    case TOK_SUBC2:
        high = op == TOK_SUBC2 ? 32 : 0;
        rv_word(rv_r(high, 0, rd, left, right));
        rv_word(rv_r(high, 0, rd, rd, CMP));
        vtop--;
        return;
    case '+':
        break;
    case '-':
        high = 32;
        break;
    case '*':
        high = 1;
        break;
    case '/':
    case TOK_PDIV:
        high = 1;
        funct = 4;
        break;
    case TOK_UDIV:
        high = 1;
        funct = 5;
        break;
    case '%':
        high = 1;
        funct = 6;
        break;
    case TOK_UMOD:
        high = 1;
        funct = 7;
        break;
    case '&':
        funct = 7;
        break;
    case '|':
        funct = 6;
        break;
    case '^':
        funct = 4;
        break;
    case TOK_SHL:
        funct = 1;
        break;
    case TOK_SHR:
        funct = 5;
        break;
    case TOK_SAR:
        high = 32;
        funct = 5;
        break;
    case TOK_EQ:
    case TOK_NE:
        rv_word(rv_r(0, 4, CMP, left, right));
        if (op == TOK_EQ)
            rv_word(rv_i(0x13, 3, CMP, CMP, 1));
        else
            rv_word(rv_r(0, 3, CMP, ZERO, CMP));
        vtop--;
        vset_VT_CMP(TOK_NE);
        return;
    case TOK_LT:
    case TOK_LE:
    case TOK_GT:
    case TOK_GE:
    case TOK_ULT:
    case TOK_ULE:
    case TOK_UGT:
    case TOK_UGE: {
        int swap = op == TOK_GT || op == TOK_UGT || op == TOK_LE || op == TOK_ULE;
        int invert = op == TOK_GE || op == TOK_UGE || op == TOK_LE || op == TOK_ULE;
        funct = op == TOK_ULT || op == TOK_ULE || op == TOK_UGT || op == TOK_UGE ? 3 : 2;
        rv_word(rv_r(0, funct, CMP, swap ? right : left, swap ? left : right));
        if (invert)
            rv_word(rv_i(0x13, 4, CMP, CMP, 1));
        vtop--;
        vset_VT_CMP(TOK_NE);
        return;
    }
    default:
        tcc_error("unsupported RISC-V integer operation %d", op);
    }
    rv_word(rv_r(high, funct, rd, left, right));
    vtop--;
}

/* The ABI uses eight integer and eight single-precision floating argument
 * registers independently. Unnamed variadic arguments use the integer ABI. */
struct rv_slots {
    int integer, floating, stack;
};
struct rv_field {
    int offset, size, floating, bitfield;
};
struct rv_flat {
    int count;
    struct rv_field field[2];
};
struct rv_arg {
    int reg, fp, stack, words, bytes, align, indirect;
    struct rv_flat flat;
};

/* The hard-float ABI flattens structs (including nested arrays) with one
 * float, two floats, or one float and one integer word. Unions and larger
 * scalar fields use the integer convention. */
static int rv_flatten(CType *type, int offset, struct rv_flat *flat)
{
    int alignment, size = type_size(type, &alignment), bt = type->t & VT_BTYPE;
    if (type->t & VT_ARRAY) {
        if (type->ref->c < 0 || type->ref->c > 2)
            return 0;
        int stride = type_size(&type->ref->type, &alignment);
        for (int i = 0; i < type->ref->c; i++)
            if (!rv_flatten(&type->ref->type, offset + i * stride, flat))
                return 0;
        return 1;
    }
    if (bt == VT_STRUCT) {
        if (type->ref->type.t == VT_UNION)
            return 0;
        for (Sym *field = type->ref->next; field; field = field->next)
            if (!rv_flatten(&field->type, offset + field->c, flat))
                return 0;
        return 1;
    }
    if (size < 1 || size > 4 || flat->count == 2)
        return 0;
    flat->field[flat->count++] =
        (struct rv_field){offset, size, bt == VT_FLOAT, !!(type->t & VT_BITFIELD)};
    return 1;
}
static struct rv_flat rv_float_struct(CType *type)
{
    struct rv_flat flat = {0};
    if ((type->t & VT_BTYPE) != VT_STRUCT || !rv_flatten(type, 0, &flat))
        return (struct rv_flat){0};
    int floats = 0;
    for (int i = 0; i < flat.count; i++)
        floats += flat.field[i].floating;
    if (!floats)
        return (struct rv_flat){0};
    for (int i = 0; i < flat.count; i++)
        if (flat.field[i].bitfield)
            tcc_error("floating aggregate with bitfield is unsupported");
    int alignment;
    if (type_size(type, &alignment) > 8)
        tcc_error("overaligned floating aggregate ABI is unsupported");
    return flat;
}
static void rv_read_field(int reg, int base, int offset, int size)
{
    rv_constant(reg, 0, NULL);
    for (int i = 0; i < size; i++) {
        rv_memory(T2, base, offset + i, 1, 0, 0);
        if (i)
            rv_word(rv_i(0x13, 1, T2, T2, i * 8));
        rv_word(rv_r(0, 6, reg, reg, T2));
    }
}
static void rv_write_field(int reg, int base, int offset, int size)
{
    for (int i = 0; i < size; i++) {
        if (i)
            rv_word(rv_i(0x13, 5, T2, reg, i * 8));
        rv_memory(i ? T2 : reg, base, offset + i, 1, 1, 0);
    }
}
static void rv_flat_to_registers(struct rv_flat *flat, int address, int offset, int integer,
                                 int floating)
{
    for (int i = 0; i < flat->count; i++) {
        struct rv_field *field = &flat->field[i];
        if (field->floating) {
            rv_read_field(T0, address, offset + field->offset, field->size);
            rv_fput(A0 + floating++, T0);
        } else
            rv_read_field(A0 + integer++, address, offset + field->offset, field->size);
    }
}
static void rv_flat_from_registers(struct rv_flat *flat, int address, int offset, int integer,
                                   int floating)
{
    for (int i = 0; i < flat->count; i++) {
        struct rv_field *field = &flat->field[i];
        if (field->floating) {
            rv_fget(T0, A0 + floating++);
            rv_write_field(T0, address, offset + field->offset, field->size);
        } else
            rv_write_field(A0 + integer++, address, offset + field->offset, field->size);
    }
}
static struct rv_arg rv_argument(struct rv_slots *slots, CType *type, int named)
{
    struct rv_arg arg = {.reg = -1, .fp = -1, .stack = -1};
    arg.bytes = type_size(type, &arg.align);
    if (type->t & VT_ARRAY)
        arg.bytes = arg.align = 4;
    if (named && (type->t & VT_BTYPE) == VT_STRUCT) {
        arg.flat = rv_float_struct(type);
        int floats = 0;
        for (int i = 0; i < arg.flat.count; i++)
            floats += arg.flat.field[i].floating;
        int integers = arg.flat.count - floats;
        if (floats && slots->floating + floats <= 8 && slots->integer + integers <= 8) {
            arg.fp = slots->floating;
            arg.reg = slots->integer;
            arg.words = (arg.bytes + 3) / 4;
            slots->floating += floats;
            slots->integer += integers;
            return arg;
        }
        arg.flat.count = 0;
    }
    if ((type->t & VT_BTYPE) == VT_STRUCT && arg.bytes > 8) {
        arg.indirect = 1;
        arg.words = 1;
        arg.align = 4;
    } else
        arg.words = (arg.bytes + 3) / 4;
    if (named && (type->t & VT_BTYPE) == VT_FLOAT && slots->floating < 8) {
        arg.fp = slots->floating++;
        return arg;
    }
    if (!named && arg.words == 2 && arg.align >= 8)
        slots->integer = (slots->integer + 1) & ~1;
    if (slots->integer < 8) {
        arg.reg = slots->integer;
        slots->integer += arg.words;
    }
    int spilled = arg.reg < 0 ? arg.words : slots->integer > 8 ? slots->integer - 8 : 0;
    if (spilled) {
        int align = arg.reg < 0 && arg.align > 4 ? arg.align : 4;
        slots->stack = (slots->stack + align - 1) & -align;
        arg.stack = slots->stack;
        slots->stack += spilled * 4;
        slots->integer = 8;
    }
    return arg;
}
ST_FUNC int gfunc_sret(CType *type, int variadic, CType *ret, int *align, int *size)
{
    int bytes = type_size(type, align);
    (void)variadic;
    *size = 4;
    ret->t = VT_INT;
    ret->ref = NULL;
    if (bytes <= 8 && *align < 4)
        *align = 4;
    return bytes <= 8 ? (bytes + 3) / 4 : 0;
}
static void rv_struct_address(int to, SValue *value)
{
    SValue address = *value;
    if ((address.r & VT_VALMASK) == VT_LLOCAL) {
        rv_memory(to, FP, (int)address.c.i, 4, 0, 0);
        return;
    }
    address.type.t = VT_INT;
    address.r &= ~VT_LVAL;
    rv_load(to, &address);
}
static void rv_argument_word(int to, SValue *value, int word)
{
    SValue part = *value;
    if ((value->type.t & VT_BTYPE) == VT_STRUCT) {
        int align, bytes = type_size(&value->type, &align);
        rv_struct_address(T1, value);
        rv_constant(to, 0, NULL);
        for (int b = 0; b < 4 && word * 4 + b < bytes; b++) {
            rv_memory(T2, T1, word * 4 + b, 1, 0, 0);
            if (b)
                rv_word(rv_i(0x13, 1, T2, T2, b * 8));
            rv_word(rv_r(0, 6, to, to, T2));
        }
        return;
    }
    if (word) {
        int kind = value->r & VT_VALMASK;
        if (value->r & VT_LVAL) {
            if (kind == VT_LLOCAL) {
                rv_memory(ADDRESS, FP, (int)value->c.i, 4, 0, 0);
                rv_memory(to, ADDRESS, 4, 4, 0, 0);
                return;
            }
            if (kind < NB_REGS) {
                rv_memory(to, kind + R0, 4, 4, 0, 0);
                return;
            }
            part.c.i += 4;
        } else if (kind == VT_CONST)
            part.c.i >>= 32;
        else
            part.r = value->r2;
    }
    if (rv_scalar_size(&value->type) > 4)
        part.type.t = VT_INT | VT_UNSIGNED;
    rv_load(to, &part);
}
static void rv_call(int count, int return_type, int helper)
{
    struct rv_slots slots = {0};
    for (int n = 0; n < count; n++) {
        SValue *value = vtop - count + 1 + n;
        if (is_float(value->type.t) && (value->r & (VT_VALMASK | VT_LVAL | VT_SYM)) == VT_CONST) {
            vpushv(value);
            gv(RC_FLOAT);
            *value = *vtop;
            vpop();
        }
    }
    save_regs(count + 1);
    SValue function = *(vtop - count);
    Sym *signature = function.type.ref;
    Sym *parameter = signature ? signature->next : NULL;
    int hidden = 0;
    if (!helper && (return_type & VT_BTYPE) == VT_STRUCT) {
        CType ret;
        int align, size;
        hidden = !gfunc_sret(&signature->type, 0, &ret, &align, &size);
    }
    for (int n = 0; n < count; n++) {
        SValue *value = vtop - count + 1 + n;
        struct rv_arg arg =
            rv_argument(&slots, &value->type, helper || parameter != NULL || n < hidden);
        if (n >= hidden && parameter)
            parameter = parameter->next;
        if (arg.flat.count) {
            rv_struct_address(T1, value);
            rv_flat_to_registers(&arg.flat, T1, 0, arg.reg, arg.fp);
            continue;
        }
        if (arg.fp >= 0) {
            rv_argument_word(T0, value, 0);
            rv_fput(A0 + arg.fp, T0);
            continue;
        }
        if (arg.indirect) {
            int align;
            type_size(&value->type, &align);
            loc = (loc - arg.bytes) & -align;
            rv_struct_address(T1, value);
            for (int b = 0; b < arg.bytes; b++) {
                rv_memory(T2, T1, b, 1, 0, 0);
                rv_memory(T2, FP, loc + b, 1, 1, 0);
            }
            rv_address(T0, FP, loc);
        }
        for (int word = 0; word < arg.words; word++) {
            int reg = arg.reg >= 0 && arg.reg + word < 8 ? A0 + arg.reg + word : T0;
            if (arg.indirect)
                rv_move(reg, T0);
            else
                rv_argument_word(reg, value, word);
            if (reg == T0) {
                int first = arg.reg < 0 ? 0 : 8 - arg.reg;
                rv_memory(T0, SP, arg.stack + (word - first) * 4, 4, 1, 0);
            }
        }
    }
    if (slots.stack > rv_outgoing)
        rv_outgoing = slots.stack;
    rv_load(T0, &function);
    rv_word(rv_i(0x67, 0, RA, T0, 0));
    struct rv_flat flat =
        (!helper && signature) ? rv_float_struct(&signature->type) : (struct rv_flat){0};
    if (flat.count) {
        loc = (loc - 8) & -4;
        rv_flat_from_registers(&flat, FP, loc, 0, 0);
        rv_memory(R0, FP, loc, 4, 0, 0);
        rv_memory(R0 + 1, FP, loc + 4, 4, 0, 0);
    } else {
        if ((return_type & VT_BTYPE) == VT_FLOAT)
            rv_fget(R0, A0);
        else
            rv_move(R0, A0);
        rv_move(R0 + 1, A0 + 1);
    }
    vtop -= count + 1;
}
ST_FUNC void gfunc_call(int count)
{
    Sym *signature = (vtop - count)->type.ref;
    rv_call(count, signature ? signature->type.t : VT_INT, 0);
}
ST_FUNC void gfunc_prolog(Sym *function)
{
    struct rv_slots slots = {0};
    rv_move(T0, SP);
    rv_frame_at = ind;
    rv_word(0);
    rv_word(0);
    rv_word(rv_r(32, 0, SP, SP, T1));
    rv_saved = func_var ? 32 : 0;
    rv_memory(RA, T0, -rv_saved - 4, 4, 1, 0);
    rv_memory(FP, T0, -rv_saved - 8, 4, 1, 0);
    for (int n = 0; n < NB_REGS; n++)
        rv_memory(R0 + n, T0, -rv_saved - 12 - 4 * n, 4, 1, 0);
    rv_move(FP, T0);
    if (func_var)
        for (int n = 0; n < 8; n++)
            rv_memory(A0 + n, FP, -32 + 4 * n, 4, 1, 0);
    loc = -rv_saved - 32;
    func_vc = 0;
    rv_outgoing = 0;
    if ((func_vt.t & VT_BTYPE) == VT_STRUCT) {
        CType ret;
        int align, size;
        if (!gfunc_sret(&func_vt, func_var, &ret, &align, &size)) {
            loc -= 4;
            func_vc = loc;
            rv_memory(A0, FP, loc, 4, 1, 0);
            slots.integer = 1;
        }
    }
    for (Sym *parameter = function->type.ref->next; parameter; parameter = parameter->next) {
        struct rv_arg arg = rv_argument(&slots, &parameter->type, 1);
        int align = arg.align < 4 ? 4 : arg.align;
        loc = (loc - arg.words * 4) & -align;
        if (arg.flat.count) {
            rv_flat_from_registers(&arg.flat, FP, loc, arg.reg, arg.fp);
        } else if (arg.fp >= 0) {
            rv_fget(T0, A0 + arg.fp);
            rv_memory(T0, FP, loc, 4, 1, 0);
        } else
            for (int word = 0; word < arg.words; word++) {
                int reg = arg.reg >= 0 && arg.reg + word < 8 ? A0 + arg.reg + word : T0;
                if (reg == T0) {
                    int first = arg.reg < 0 ? 0 : 8 - arg.reg;
                    rv_memory(T0, FP, arg.stack + (word - first) * 4, 4, 0, 0);
                }
                rv_memory(reg, FP, loc + word * 4, 4, 1, 0);
            }
        gfunc_set_param(parameter, loc, arg.indirect);
    }
    rv_va_offset = slots.integer < 8 ? -32 + slots.integer * 4 : slots.stack;
}
ST_FUNC void gfunc_epilog(void)
{
    struct rv_flat flat = rv_float_struct(&func_vt);
    if (flat.count) {
        loc = (loc - 8) & -4;
        rv_memory(R0, FP, loc, 4, 1, 0);
        rv_memory(R0 + 1, FP, loc + 4, 4, 1, 0);
        rv_flat_to_registers(&flat, FP, loc, 0, 0);
    } else {
        if ((func_vt.t & VT_BTYPE) == VT_FLOAT)
            rv_fput(A0, R0);
        else
            rv_move(A0, R0);
        rv_move(A0 + 1, R0 + 1);
    }
    unsigned frame = ((unsigned)(-loc) + rv_outgoing + 15) & ~15u;
    if ((func_vt.t & VT_BTYPE) == VT_STRUCT && func_vc)
        rv_memory(A0, FP, func_vc, 4, 0, 0);
    rv_memory(RA, FP, -rv_saved - 4, 4, 0, 0);
    for (int n = 0; n < NB_REGS; n++)
        rv_memory(R0 + n, FP, -rv_saved - 12 - 4 * n, 4, 0, 0);
    rv_move(SP, FP);
    rv_memory(FP, SP, -rv_saved - 8, 4, 0, 0);
    rv_word(rv_i(0x67, 0, ZERO, RA, 0));
    write32le(cur_text_section->data + rv_frame_at, rv_hi(frame) | T1 << 7 | 0x37);
    write32le(cur_text_section->data + rv_frame_at + 4, rv_i(0x13, 0, T1, T1, frame));
}
ST_FUNC void ggoto(void)
{
    tcc_error("RISC-V backend does not support computed goto");
}
static void rv_support_call(const char *name, int count, int type)
{
    int token = tok_alloc(name, strlen(name))->tok;
    vpush_helper_func(token);
    vrott(count + 1);
    rv_call(count, type, 1);
    vpushi(0);
    vtop->type.t = type;
    PUT_R_RET(vtop, type);
}
ST_FUNC void gen_opl_runtime(int op)
{
    if (op == '*') {
        int type = vtop->type.t;
        rv_support_call("__solar_cc_u64_mul", 2, type);
        return;
    }
    const char *kind = "i64", *operation = NULL;
    switch (op) {
    case TOK_ULT:
        kind = "u64";
        operation = "lt";
        break;
    case TOK_ULE:
        kind = "u64";
        operation = "le";
        break;
    case TOK_UGT:
        kind = "u64";
        operation = "gt";
        break;
    case TOK_UGE:
        kind = "u64";
        operation = "ge";
        break;
    case TOK_LT:
        operation = "lt";
        break;
    case TOK_LE:
        operation = "le";
        break;
    case TOK_GT:
        operation = "gt";
        break;
    case TOK_GE:
        operation = "ge";
        break;
    case TOK_EQ:
        operation = "eq";
        break;
    case TOK_NE:
        operation = "ne";
        break;
    default:
        tcc_error("unsupported wide comparison");
        return;
    }
    char name[64];
    snprintf(name, sizeof(name), "__solar_cc_%s_%s", kind, operation);
    rv_support_call(name, 2, VT_INT);
    rv_move(CMP, R0);
    vset_VT_CMP(TOK_NE);
}
ST_FUNC void gen_opf(int op)
{
    int type = vtop->type.t;
    const char *operation;
    switch (op) {
    case '+':
        operation = "add";
        break;
    case '-':
        operation = "sub";
        break;
    case '*':
        operation = "mul";
        break;
    case '/':
        operation = "div";
        break;
    case TOK_EQ:
        operation = "eq";
        break;
    case TOK_NE:
        operation = "ne";
        break;
    case TOK_LT:
        operation = "lt";
        break;
    case TOK_LE:
        operation = "le";
        break;
    case TOK_GT:
        operation = "gt";
        break;
    case TOK_GE:
        operation = "ge";
        break;
    default:
        tcc_error("unsupported floating-point operation");
        return;
    }
    int comparison = op != '+' && op != '-' && op != '*' && op != '/';
    char name[64];
    snprintf(name, sizeof(name), "__solar_cc_f%d_%s", (type & VT_BTYPE) == VT_FLOAT ? 32 : 64,
             operation);
    rv_support_call(name, 2, comparison ? VT_INT : type);
    if (comparison) {
        rv_move(CMP, R0);
        vset_VT_CMP(TOK_NE);
    }
}
static const char *rv_numeric_kind(int type)
{
    switch (type & VT_BTYPE) {
    case VT_FLOAT:
        return "f32";
    case VT_DOUBLE:
    case VT_LDOUBLE:
        return "f64";
    case VT_LLONG:
        return type & VT_UNSIGNED ? "u64" : "i64";
    default:
        return type & VT_UNSIGNED ? "u32" : "i32";
    }
}
static void rv_convert(int type)
{
    if (!strcmp(rv_numeric_kind(vtop->type.t), rv_numeric_kind(type))) {
        vtop->type.t = type;
        return;
    }
    char name[64];
    snprintf(name, sizeof(name), "__solar_cc_%s_%s", rv_numeric_kind(vtop->type.t),
             rv_numeric_kind(type));
    rv_support_call(name, 1, type);
}
ST_FUNC void gen_cvt_ftoi(int type)
{
    rv_convert(type);
}
ST_FUNC void gen_cvt_itof(int type)
{
    rv_convert(type);
}
ST_FUNC void gen_cvt_ftof(int type)
{
    rv_convert(type);
}
ST_FUNC void gen_va_start(void)
{
    vpop();
    int address = gv(RC_INT) + R0;
    rv_address(T0, FP, rv_va_offset);
    rv_memory(T0, address, 0, 4, 1, 0);
    vpop();
    vpushi(0);
    vtop->type.t = VT_VOID;
}
ST_FUNC void gen_vla_sp_save(int address)
{
    (void)address;
    tcc_error("RISC-V backend does not support variable-length arrays");
}
ST_FUNC void gen_vla_sp_restore(int address)
{
    (void)address;
    tcc_error("RISC-V backend does not support variable-length arrays");
}
ST_FUNC void gen_vla_alloc(CType *type, int align)
{
    (void)type;
    (void)align;
    tcc_error("RISC-V backend does not support variable-length arrays");
}
#endif
