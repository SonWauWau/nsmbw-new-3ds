#include "wii_ps_emit.h"
#include <cstdarg>
#include <cstdio>

namespace
{
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
std::string sf(const char* f, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif
struct N
{
    const WiiEmitNames& n;
    std::string F(unsigned r) const  { char b[128]; snprintf(b, sizeof(b), n.fpr, r); return b; }
    std::string G(unsigned r) const  { char b[128]; snprintf(b, sizeof(b), n.gpr, r); return b; }
    std::string CR(unsigned r) const { char b[128]; snprintf(b, sizeof(b), n.cr, r);  return b; }
    std::string Q(unsigned i) const  { char b[128]; snprintf(b, sizeof(b), n.gqr, i); return b; }
    std::string base0(unsigned a) const { return a ? G(a) : std::string("0u"); }   // (rA|0)
    std::string P(unsigned r) const  { return "&" + F(r); }
    std::string S0(unsigned r) const { return F(r) + ".ps0"; }
    std::string clear_cr1() const
    {
        const std::string c = CR(1);
        return " " + c + ".lt = 0; " + c + ".gt = 0; " + c + ".eq = 0; " + c + ".so = 0; /* Rc: FPSCR exception bits not modelled */";
    }
};

uint32_t rot_mask(unsigned mb, unsigned me)   // PowerPC MASK(mb, me), bit 0 = MSB, wraps when mb > me
{
    const uint32_t a = 0xFFFFFFFFu >> mb, b = me == 31 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> (me + 1));
    return mb <= me ? (a & b) : (a | b);
}

int32_t sext12(uint32_t v) { return (int32_t)((v & 0xFFFu) ^ 0x800u) - 0x800; }
int32_t sext16(uint32_t v) { return (int32_t)((v & 0xFFFFu) ^ 0x8000u) - 0x8000; }

enum Form { DAB, DAC, DACB, DB };

struct AForm { unsigned xo; const char* name; Form form; };

const AForm kPairedA[] = {
    {10, "sum0", DACB}, {11, "sum1", DACB}, {12, "muls0", DAC}, {13, "muls1", DAC},
    {14, "madds0", DACB}, {15, "madds1", DACB}, {18, "div", DAB}, {20, "sub", DAB},
    {21, "add", DAB}, {23, "sel", DACB}, {24, "res", DB}, {25, "mul", DAC},
    {26, "rsqrte", DB}, {28, "msub", DACB}, {29, "madd", DACB}, {30, "nmsub", DACB},
    {31, "nmadd", DACB},
};

struct SForm { unsigned xo; const char* name; Form form; const char* expr; };
// expr: printf with ps0 operands in the order listed by `form` (A, B / A, C / A, C, B / B)
const SForm kSingle59[] = {
    {18, "fdivs",   DAB,  "wii_force_single(%s / %s)"},
    {20, "fsubs",   DAB,  "wii_force_single(%s - %s)"},
    {21, "fadds",   DAB,  "wii_force_single(%s + %s)"},
    {24, "fres",    DB,   "wii_force_single(1.0 / %s)"},
    {25, "fmuls",   DAC,  "wii_force_single(%s * %s)"},
    {28, "fmsubs",  DACB, "wii_ps_msub1(%s, %s, %s)"},
    {29, "fmadds",  DACB, "wii_ps_madd1(%s, %s, %s)"},
    {30, "fnmsubs", DACB, "wii_ps_nmsub1(%s, %s, %s)"},
    {31, "fnmadds", DACB, "wii_ps_nmadd1(%s, %s, %s)"},
};

std::string fdis(const char* m, bool rc, Form f, unsigned D, unsigned A, unsigned B, unsigned C)
{
    std::string mn = std::string(m) + (rc ? "." : "");
    switch (f)
    {
    case DAB:  return sf("%s f%u, f%u, f%u", mn.c_str(), D, A, B);
    case DAC:  return sf("%s f%u, f%u, f%u", mn.c_str(), D, A, C);
    case DACB: return sf("%s f%u, f%u, f%u, f%u", mn.c_str(), D, A, C, B);
    case DB:   return sf("%s f%u, f%u", mn.c_str(), D, B);
    }
    return mn;
}

std::string ea_block(const std::string& ea, const std::string& body, bool update, const N& e, unsigned A)
{
    std::string s = "{ uint32_t ea = " + ea + "; " + body + " ";
    if (update) s += e.G(A) + " = ea; ";
    s += "}";
    if (update && A == 0) s += " /* invalid form: update with rA = 0 */";
    return s;
}
} // namespace

// Instructions XenonRecomp's decoder knows but its emitter has no case for (Xbox 360 compilers never
// use them), so it prints only the comment and silently drops the instruction.
static WiiEmitStatus wii_emit_xenon_gaps(uint32_t insn, uint32_t address, const N& e, std::string& code, std::string& dis)
{
    const unsigned op = insn >> 26;
    const unsigned D = (insn >> 21) & 31, A = (insn >> 16) & 31, B = (insn >> 11) & 31;
    const bool rc = insn & 1;
    const unsigned xo5 = (insn >> 1) & 31, xo10 = (insn >> 1) & 0x3FF;
    const std::string x = e.n.xer;
    auto cr0 = [&](unsigned r) {
        const std::string c = e.CR(0);
        return " { int32_t v_ = (int32_t)" + e.G(r) + "; " + c + ".lt = v_ < 0; " + c + ".gt = v_ > 0; " + c + ".eq = v_ == 0; " + c + ".so = " + x + ".so; }";
    };
    auto upd = [&](const char* mn, bool idx, bool fpr, int32_t d) {
        dis = idx ? sf("%s %s%u, r%u, r%u", mn, fpr ? "f" : "r", D, A, B) : sf("%s %s%u, %d(r%u)", mn, fpr ? "f" : "r", D, d, A);
        return idx ? e.G(A) + " + " + e.G(B) : e.G(A) + sf(" + (%d)", d);
    };

    if (op == 63 && xo10 == 32)          // fcmpo: same CR result as fcmpu (FPSCR exception bits not modelled)
    {
        const unsigned crf = D >> 2;
        const std::string c = e.CR(crf);
        dis = sf("fcmpo cr%u, f%u, f%u", crf, A, B);
        code = "{ uint32_t c = wii_ps_cmp(" + e.S0(A) + ", " + e.S0(B) + "); " +
               c + ".lt = (c >> 3) & 1; " + c + ".gt = (c >> 2) & 1; " + c + ".eq = (c >> 1) & 1; " + c + ".so = c & 1; }";
        return WiiEmitStatus::Ok;
    }
    if (op == 63 && xo5 == 26)           // frsqrte: double result in ps0 (exact, hardware uses a table estimate)
    {
        dis = fdis("frsqrte", rc, DB, D, A, B, 0);
        code = e.S0(D) + " = 1.0 / __builtin_sqrt(" + e.S0(B) + ");";
        if (rc) code += e.clear_cr1();
        return WiiEmitStatus::Ok;
    }
    if (op == 63 && (xo10 == 38 || xo10 == 70))   // mtfsb1 / mtfsb0
    {
        const bool set = xo10 == 38;
        dis = sf("%s%s %u", set ? "mtfsb1" : "mtfsb0", rc ? "." : "", D);
        if (D == 30 || D == 31)
        {
            const std::string f = e.n.fpscr;
            code = sf("{ uint32_t rn_ = %s.loadFromHost(); rn_ = %s; %s.storeFromGuest(rn_); }", f.c_str(),
                      set ? sf("rn_ | %uu", 1u << (31 - D)).c_str() : sf("rn_ & ~%uu", 1u << (31 - D)).c_str(), f.c_str());
        }
        else
            code = sf("/* %s %u: FPSCR bit not modelled */", set ? "mtfsb1" : "mtfsb0", D);
        if (rc) code += e.clear_cr1();
        return WiiEmitStatus::Ok;
    }
    if (op == 23)                        // rlwnm rA, rS, rB, MB, ME
    {
        const unsigned mb = (insn >> 6) & 31, me = (insn >> 1) & 31;
        dis = sf("rlwnm%s r%u, r%u, r%u, %u, %u", rc ? "." : "", A, D, B, mb, me);
        code = "{ uint32_t s_ = " + e.G(D) + ", n_ = " + e.G(B) + " & 31; " + e.G(A) +
               sf(" = ((s_ << n_) | (s_ >> ((32 - n_) & 31))) & 0x%08Xu; }", rot_mask(mb, me));
        if (rc) code += cr0(A);
        return WiiEmitStatus::Ok;
    }
    if (op == 20 && rc)                  // rlwimi. rA, rS, SH, MB, ME: upstream ignores Rc (CR0 never set). rlwimi (Rc=0) stays upstream.
    {
        const unsigned sh = B, mb = (insn >> 6) & 31, me = (insn >> 1) & 31, m = rot_mask(mb, me);
        dis = sf("rlwimi. r%u, r%u, %u, %u, %u", A, D, sh, mb, me);
        code = "{ uint32_t s_ = " + e.G(D) + "; " + e.G(A) +
               sf(" = (((s_ << %u) | (s_ >> %u)) & 0x%08Xu) | (%s & 0x%08Xu); }", sh, (32 - sh) & 31, m, e.G(A).c_str(), ~m) + cr0(A);
        return WiiEmitStatus::Ok;
    }
    if (op == 18 && (insn & 3) == 3)     // bla: call an absolute address
    {
        const uint32_t t = (uint32_t)((int32_t)((insn & 0x03FFFFFCu) << 6) >> 6);
        dis = sf("bla 0x%x", t);
        code = std::string(e.n.lr) + sf(" = 0x%Xu; PPC_CALL_INDIRECT_FUNC(0x%Xu);", address + 4, t);
        return WiiEmitStatus::Ok;
    }

    // D-form update loads/stores
    struct DU { unsigned op; const char* mn; const char* body; int fpr; };   // fpr: 0 GPR, 1 FPR bits, 2 FPR as single
    static const DU du[] = {
        {41, "lhzu",  "%s = wii_load_u16(ea);", 0},
        {43, "lhau",  "%s = (uint32_t)(int32_t)(int16_t)wii_load_u16(ea);", 0},
        {45, "sthu",  "wii_store_u16(ea, (uint16_t)%s);", 0},
        {51, "lfdu",  "%s = wii_load_u64(ea);", 1},
        {53, "stfsu", "wii_store_u32(ea, wii_f32_bits((float)%s));", 2},   // NSMBW d_basesNP 0x8187DEE4, 0x818C4F08
        {55, "stfdu", "wii_store_u64(ea, %s);", 1},
    };
    for (const DU& u : du)
    {
        if (u.op != op) continue;
        const std::string ea = upd(u.mn, false, u.fpr != 0, sext16(insn));
        const std::string reg = u.fpr == 2 ? e.S0(D) : u.fpr ? e.F(D) + ".u64" : e.G(D);
        code = ea_block(ea, sf(u.body, reg.c_str()), true, e, A);
        return WiiEmitStatus::Ok;
    }

    if (op == 31)
    {
        struct XU { unsigned xo; const char* mn; const char* body; bool fpr; };
        static const XU xu[] = {
            {119, "lbzux",  "%s = wii_load_u8(ea);", false},
            {311, "lhzux",  "%s = wii_load_u16(ea);", false},
            {375, "lhaux",  "%s = (uint32_t)(int32_t)(int16_t)wii_load_u16(ea);", false},
            {55,  "lwzux",  "%s = wii_load_u32(ea);", false},
            {247, "stbux",  "wii_store_u8(ea, (uint8_t)%s);", false},
            {439, "sthux",  "wii_store_u16(ea, (uint16_t)%s);", false},
            {695, "stfsux", "wii_store_u32(ea, wii_f32_bits((float)%s));", true},
        };
        for (const XU& u : xu)
        {
            if (u.xo != xo10) continue;
            const std::string ea = upd(u.mn, true, u.fpr, 0);
            const std::string reg = u.fpr ? e.S0(D) : e.G(D);
            code = ea_block(ea, sf(u.body, reg.c_str()), true, e, A);
            return WiiEmitStatus::Ok;
        }
        if (xo10 == 595 || xo10 == 210)  // mfsr / mtsr: segment registers, only BAT/MMU setup code uses them
        {
            const unsigned sr = A & 15;
            if (xo10 == 595) { dis = sf("mfsr r%u, %u", D, sr); code = e.G(D) + sf(" = wii_sr[%u];", sr); }
            else             { dis = sf("mtsr %u, r%u", sr, D); code = sf("wii_sr[%u] = ", sr) + e.G(D) + ";"; }
            return WiiEmitStatus::Ok;
        }
        const unsigned xo9 = xo10 & 0x1FF;
        const bool oe = (xo10 >> 9) & 1;
        if (xo9 == 10 || xo9 == 200)     // addc / subfze (XO-form)
        {
            const bool add = xo9 == 10;
            const std::string mn = std::string(add ? "addc" : "subfze") + (oe ? "o" : "") + (rc ? "." : "");
            dis = add ? sf("%s r%u, r%u, r%u", mn.c_str(), D, A, B) : sf("%s r%u, r%u", mn.c_str(), D, A);
            if (add)
                code = "{ uint32_t a_ = " + e.G(A) + ", b_ = " + e.G(B) + ", r_ = a_ + b_; " + x + ".ca = r_ < a_; ";
            else
                code = "{ uint32_t a_ = ~" + e.G(A) + ", b_ = " + x + ".ca, r_ = a_ + b_; " + x + ".ca = r_ < a_; ";
            if (oe) code += x + ".ov = ((a_ ^ r_) & (b_ ^ r_)) >> 31; " + x + ".so |= " + x + ".ov; ";
            code += e.G(D) + " = r_; }";
            if (rc) code += cr0(D);
            return WiiEmitStatus::Ok;
        }
    }
    return WiiEmitStatus::NotWii;
}

WiiEmitStatus wii_emit(uint32_t insn, uint32_t address, const WiiEmitNames& names,
                       std::string& code, std::string& dis)
{
    const N e{names};
    const unsigned op = insn >> 26;
    const unsigned D = (insn >> 21) & 31, A = (insn >> 16) & 31, B = (insn >> 11) & 31, C = (insn >> 6) & 31;
    const bool rc = insn & 1;
    const unsigned xo5 = (insn >> 1) & 31, xo10 = (insn >> 1) & 0x3FF;
    code.clear();
    dis.clear();

    if (op == 4)
    {
        for (const AForm& f : kPairedA)
        {
            if (f.xo != xo5) continue;
            const std::string fn = std::string("wii_ps_") + f.name;
            dis = fdis((std::string("ps_") + f.name).c_str(), rc, f.form, D, A, B, C);
            switch (f.form)
            {
            case DAB:  code = fn + "(" + e.P(D) + ", " + e.P(A) + ", " + e.P(B) + ");"; break;
            case DAC:  code = fn + "(" + e.P(D) + ", " + e.P(A) + ", " + e.P(C) + ");"; break;
            case DACB: code = fn + "(" + e.P(D) + ", " + e.P(A) + ", " + e.P(C) + ", " + e.P(B) + ");"; break;
            case DB:   code = fn + "(" + e.P(D) + ", " + e.P(B) + ");"; break;
            }
            if (rc) code += e.clear_cr1();
            return WiiEmitStatus::Ok;
        }

        if (xo5 == 6 || xo5 == 7)   // psq_lx / psq_stx / psq_lux / psq_stux (6-bit XO)
        {
            const bool store = xo5 == 7, update = (insn >> 6) & 1;
            const unsigned W = (insn >> 10) & 1, I = (insn >> 7) & 7;
            static const char* const mn[2][2] = {{"psq_lx", "psq_lux"}, {"psq_stx", "psq_stux"}};
            dis = sf("%s f%u, r%u, r%u, %u, %u", mn[store][update], D, A, B, W, I);
            const std::string ea = (update ? e.G(A) : e.base0(A)) + " + " + e.G(B);
            const std::string body = sf("%s(%s, ea, %u, %s);", store ? "wii_psq_store" : "wii_psq_load",
                                        e.P(D).c_str(), W, e.Q(I).c_str());
            code = ea_block(ea, body, update, e, A);
            return WiiEmitStatus::Ok;
        }

        switch (xo10)
        {
        case 0: case 32: case 64: case 96:   // ps_cmpu0 / ps_cmpo0 / ps_cmpu1 / ps_cmpo1
        {
            static const char* const mn[4] = {"ps_cmpu0", "ps_cmpo0", "ps_cmpu1", "ps_cmpo1"};
            const unsigned crf = D >> 2;
            const char* slot = xo10 >= 64 ? "ps1" : "ps0";
            const std::string c = e.CR(crf);
            dis = sf("%s cr%u, f%u, f%u", mn[xo10 / 32], crf, A, B);
            code = "{ uint32_t c = wii_ps_cmp(" + e.F(A) + "." + slot + ", " + e.F(B) + "." + slot + "); " +
                   c + ".lt = (c >> 3) & 1; " + c + ".gt = (c >> 2) & 1; " + c + ".eq = (c >> 1) & 1; " + c + ".so = c & 1; }";
            return WiiEmitStatus::Ok;
        }
        case 40: case 72: case 136: case 264:
        {
            const char* name = xo10 == 40 ? "neg" : xo10 == 72 ? "mr" : xo10 == 136 ? "nabs" : "abs";
            dis = fdis((std::string("ps_") + name).c_str(), rc, DB, D, A, B, C);
            code = std::string("wii_ps_") + name + "(" + e.P(D) + ", " + e.P(B) + ");";
            if (rc) code += e.clear_cr1();
            return WiiEmitStatus::Ok;
        }
        case 528: case 560: case 592: case 624:
        {
            static const char* const mn[4] = {"merge00", "merge01", "merge10", "merge11"};
            const char* name = mn[(xo10 - 528) / 32];
            dis = fdis((std::string("ps_") + name).c_str(), rc, DAB, D, A, B, C);
            code = std::string("wii_ps_") + name + "(" + e.P(D) + ", " + e.P(A) + ", " + e.P(B) + ");";
            if (rc) code += e.clear_cr1();
            return WiiEmitStatus::Ok;
        }
        case 1014:
            dis = sf("dcbz_l r%u, r%u", A, B);
            code = "wii_dcbz(" + e.base0(A) + " + " + e.G(B) + ");";
            return WiiEmitStatus::Ok;
        }

        dis = sf(".long 0x%08X", insn);
        code = sf("__builtin_trap(); /* unknown paired-single 0x%08X at 0x%08X */", insn, address);
        return WiiEmitStatus::Invalid;
    }

    if (op == 56 || op == 57 || op == 60 || op == 61)   // psq_l / psq_lu / psq_st / psq_stu
    {
        const bool store = op >= 60, update = op & 1;
        const unsigned W = (insn >> 15) & 1, I = (insn >> 12) & 7;
        const int32_t d = sext12(insn);
        static const char* const mn[2][2] = {{"psq_l", "psq_lu"}, {"psq_st", "psq_stu"}};
        dis = sf("%s f%u, %d(r%u), %u, %u", mn[store][update], D, d, A, W, I);
        const std::string ea = (update ? e.G(A) : e.base0(A)) + sf(" + (%d)", d);
        const std::string body = sf("%s(%s, ea, %u, %s);", store ? "wii_psq_store" : "wii_psq_load",
                                    e.P(D).c_str(), W, e.Q(I).c_str());
        code = ea_block(ea, body, update, e, A);
        return WiiEmitStatus::Ok;
    }

    if (op == 59)
    {
        for (const SForm& f : kSingle59)
        {
            if (f.xo != xo5) continue;
            std::string val;
            switch (f.form)
            {
            case DAB:  val = sf(f.expr, e.S0(A).c_str(), e.S0(B).c_str()); break;
            case DAC:  val = sf(f.expr, e.S0(A).c_str(), e.S0(C).c_str()); break;
            case DACB: val = sf(f.expr, e.S0(A).c_str(), e.S0(C).c_str(), e.S0(B).c_str()); break;
            case DB:   val = sf(f.expr, e.S0(B).c_str()); break;
            }
            dis = fdis(f.name, rc, f.form, D, A, B, C);
            code = "wii_ps_fill(" + e.P(D) + ", " + val + ");";
            if (rc) code += e.clear_cr1();
            return WiiEmitStatus::Ok;
        }
        return WiiEmitStatus::NotWii;
    }

    if (op == 63 && xo10 == 12)   // frsp
    {
        dis = fdis("frsp", rc, DB, D, A, B, C);
        code = "wii_ps_fill(" + e.P(D) + ", wii_force_single(" + e.S0(B) + "));";
        if (rc) code += e.clear_cr1();
        return WiiEmitStatus::Ok;
    }

    if (op == 48 || op == 49)   // lfs / lfsu
    {
        const bool update = op == 49;
        const int32_t d = sext16(insn);
        dis = sf("%s f%u, %d(r%u)", update ? "lfsu" : "lfs", D, d, A);
        const std::string ea = (update ? e.G(A) : e.base0(A)) + sf(" + (%d)", d);
        code = ea_block(ea, "wii_ps_fill(" + e.P(D) + ", wii_bits_f64(wii_single_to_double_bits(wii_load_u32(ea))));", update, e, A);
        return WiiEmitStatus::Ok;
    }

    if (op == 46 || op == 47)   // lmw / stmw: CodeWarrior prologues and epilogues
    {
        const bool store = op == 47;
        const int32_t d = sext16(insn);
        dis = sf("%s r%u, %d(r%u)", store ? "stmw" : "lmw", D, d, A);
        std::string body;
        for (unsigned r = D; r < 32; r++)
            body += store ? sf("wii_store_u32(ea + %uu, %s); ", 4 * (r - D), e.G(r).c_str())
                          : sf("%s = wii_load_u32(ea + %uu); ", e.G(r).c_str(), 4 * (r - D));
        code = "{ uint32_t ea = " + e.base0(A) + sf(" + (%d); ", d) + body + "}";
        return WiiEmitStatus::Ok;
    }

    if (op == 17)   // sc
    {
        dis = "sc";
        code = "wii_hle_sc();";
        return WiiEmitStatus::Ok;
    }

    if (op == 19)
    {
        static const char* const bit[4] = {"lt", "gt", "eq", "so"};
        struct CrOp { unsigned xo; const char* name; const char* expr; };
        static const CrOp crops[] = {
            {257, "crand", "a & b"}, {129, "crandc", "a & ~b"}, {289, "creqv", "~(a ^ b)"}, {225, "crnand", "~(a & b)"},
            {33, "crnor", "~(a | b)"}, {449, "cror", "a | b"}, {417, "crorc", "a | ~b"}, {193, "crxor", "a ^ b"},
        };
        for (const CrOp& c : crops)
        {
            if (c.xo != xo10) continue;
            dis = sf("%s %u, %u, %u", c.name, D, A, B);
            code = "{ uint32_t a = " + e.CR(A / 4) + "." + bit[A % 4] + ", b = " + e.CR(B / 4) + "." + bit[B % 4] + "; " +
                   e.CR(D / 4) + "." + bit[D % 4] + " = (uint8_t)((" + c.expr + ") & 1); }";
            return WiiEmitStatus::Ok;
        }
        if (xo10 == 0)   { dis = sf("mcrf cr%u, cr%u", D >> 2, A >> 2); code = e.CR(D >> 2) + " = " + e.CR(A >> 2) + ";"; return WiiEmitStatus::Ok; }
        if (xo10 == 150) { dis = "isync"; code = "/* isync */"; return WiiEmitStatus::Ok; }
        if (xo10 == 50)  { dis = "rfi"; code = sf("__builtin_trap(); /* rfi at 0x%08X: exception handlers must be HLE'd */", address); return WiiEmitStatus::Ok; }
        return WiiEmitStatus::NotWii;
    }

    if (op == 31)
    {
        switch (xo10)
        {
        case 597: case 725:   // lswi / stswi: CodeWarrior inlines these for small struct copies
        {
            const bool store = xo10 == 725;
            const unsigned nb = B ? B : 32;
            dis = sf("%s r%u, r%u, %u", store ? "stswi" : "lswi", D, A, B);
            std::string body;
            for (unsigned k = 0, r = D; k < nb; r = (r + 1) & 31)
            {
                const unsigned n = nb - k < 4 ? nb - k : 4;
                if (store)
                    for (unsigned j = 0; j < n; j++)
                        body += sf("wii_store_u8(ea + %uu, (uint8_t)(%s >> %u)); ", k + j, e.G(r).c_str(), 24 - 8 * j);
                else
                {
                    body += e.G(r) + " = ";
                    for (unsigned j = 0; j < n; j++) body += sf("%s((uint32_t)wii_load_u8(ea + %uu) << %u)", j ? " | " : "", k + j, 24 - 8 * j);
                    body += "; ";
                }
                k += n;
            }
            code = "{ uint32_t ea = " + e.base0(A) + "; " + body + "}";
            return WiiEmitStatus::Ok;
        }
        case 598: dis = "sync";  code = "/* sync */";  return WiiEmitStatus::Ok;
        case 854: dis = "eieio"; code = "/* eieio */"; return WiiEmitStatus::Ok;
        case 86: case 54: case 470: case 278: case 246: case 982:   // cache maintenance: nothing to do on the host
        {
            const char* name = xo10 == 86 ? "dcbf" : xo10 == 54 ? "dcbst" : xo10 == 470 ? "dcbi" : xo10 == 278 ? "dcbt" : xo10 == 246 ? "dcbtst" : "icbi";
            dis = sf("%s r%u, r%u", name, A, B);
            code = sf("/* %s */", name);
            return WiiEmitStatus::Ok;
        }
        case 83:  dis = sf("mfmsr r%u", D); code = e.G(D) + " = wii_msr;"; return WiiEmitStatus::Ok;
        case 146: dis = sf("mtmsr r%u", D); code = "wii_msr = " + e.G(D) + ";"; return WiiEmitStatus::Ok;
        case 371:
        {
            const unsigned tbr = ((insn >> 16) & 31) | (((insn >> 11) & 31) << 5);
            if (tbr != 268 && tbr != 269) return WiiEmitStatus::NotWii;
            dis = sf("mftb r%u, %u", D, tbr);
            code = e.G(D) + (tbr == 268 ? " = (uint32_t)wii_timebase();" : " = (uint32_t)(wii_timebase() >> 32);");
            return WiiEmitStatus::Ok;
        }
        }
    }

    if (op == 31)
    {
        switch (xo10)
        {
        case 535: case 567:   // lfsx / lfsux
        {
            const bool update = xo10 == 567;
            dis = sf("%s f%u, r%u, r%u", update ? "lfsux" : "lfsx", D, A, B);
            const std::string ea = (update ? e.G(A) : e.base0(A)) + " + " + e.G(B);
            code = ea_block(ea, "wii_ps_fill(" + e.P(D) + ", wii_bits_f64(wii_single_to_double_bits(wii_load_u32(ea))));", update, e, A);
            return WiiEmitStatus::Ok;
        }
        case 1014:            // dcbz: 32-byte lines on Broadway
            dis = sf("dcbz r%u, r%u", A, B);
            code = "wii_dcbz(" + e.base0(A) + " + " + e.G(B) + ");";
            return WiiEmitStatus::Ok;
        case 467: case 339:   // mtspr / mfspr, GQRs only
        {
            const unsigned spr = ((insn >> 16) & 31) | (((insn >> 11) & 31) << 5);
            if (spr == 8 || (spr == 9 && xo10 == 467)) return WiiEmitStatus::NotWii;   // mflr/mtlr/mtctr stay with XenonRecomp
            if (spr == 9) { dis = sf("mfctr r%u", D); code = e.G(D) + " = " + std::string(e.n.ctr) + ";"; return WiiEmitStatus::Ok; }
            if (spr == 1)
            {
                const std::string x = e.n.xer;
                if (xo10 == 339) { dis = sf("mfxer r%u", D);
                    code = e.G(D) + " = ((uint32_t)" + x + ".so << 31) | ((uint32_t)" + x + ".ov << 30) | ((uint32_t)" + x + ".ca << 29);"; }
                else { dis = sf("mtxer r%u", D);
                    code = x + ".so = (" + e.G(D) + " >> 31) & 1; " + x + ".ov = (" + e.G(D) + " >> 30) & 1; " + x + ".ca = (" + e.G(D) + " >> 29) & 1;"; }
                return WiiEmitStatus::Ok;
            }
            if (xo10 == 467) dis = sf("mtspr %u, r%u", spr, D);
            else             dis = sf("mfspr r%u, %u", D, spr);
            if (spr >= 912 && spr <= 919)
                code = xo10 == 467 ? e.Q(spr - 912) + " = " + e.G(D) + ";" : e.G(D) + " = " + e.Q(spr - 912) + ";";
            else
                code = xo10 == 467 ? sf("wii_mtspr(%uu, %s);", spr, e.G(D).c_str()) : e.G(D) + sf(" = wii_mfspr(%uu);", spr);
            return WiiEmitStatus::Ok;
        }
        }
    }
    return wii_emit_xenon_gaps(insn, address, e, code, dis);
}
