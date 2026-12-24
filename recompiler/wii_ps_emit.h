/*
 * wii_ps_emit.h - decoder + C++ emitter for the Broadway-specific instructions.
 *
 * Call wii_emit() for every instruction BEFORE XenonRecomp's own switch. If it returns
 * NotWii, fall through to the normal Xenon path. Otherwise print `code` and skip the rest.
 *
 * Handles
 *   opcode 4      every paired-single op, psq_lx/stx/lux/stux, dcbz_l
 *   opcode 56-61  psq_l, psq_lu, psq_st, psq_stu
 *   opcode 59     fadds fsubs fmuls fdivs fres fmadds fmsubs fnmadds fnmsubs  (fill ps0 AND ps1)
 *   opcode 63     frsp                                                          (fill ps0 AND ps1)
 *   opcode 48/49  lfs, lfsu                                                     (fill ps0 AND ps1)
 *   opcode 31     lfsx, lfsux, dcbz, lswi, stswi, mfmsr, mtmsr, mftb, sync, eieio, cache ops,
 *                 mtspr/mfspr for every SPR except LR, plus mfctr/mfxer/mtxer (GQRs -> context, rest -> wii_hle)
 *   opcode 46/47  lmw, stmw
 *   opcode 19     crand crandc creqv crnand crnor cror crorc crxor, mcrf, isync, rfi (trap)
 *   opcode 17     sc (-> wii_hle_sc)
 * Instructions the Xbox 360 compiler never emits, so upstream XenonRecomp drops them silently
 * (found on NSMBW: 3446 fcmpo, ~130 others):
 *   fcmpo, frsqrte, mtfsb0/mtfsb1 (RN bits only), rlwnm, addc[o][.], subfze[o][.],
 *   lhzu lhau sthu lfdu stfdu, lbzux lhzux lhaux lwzux stbux sthux stfsux, mfsr/mtsr (-> wii_sr), bla
 * Everything else (lfd, fadd, fmr, stfs, integer ops, branches ...) stays with XenonRecomp.
 */
#pragma once
#include <cstdint>
#include <string>

struct WiiEmitNames
{
    // printf formats taking the register number. Defaults match XenonRecomp's output with
    // PPCContext's `PPCRegister f0..f31` replaced by `WiiPS f0..f31` and `uint32_t gqr[8]` added.
    const char* fpr = "ctx.f%u";       // must name a WiiPS lvalue
    const char* gpr = "ctx.r%u.u32";   // must name a uint32_t lvalue
    const char* cr  = "ctx.cr%u";      // struct with lt/gt/eq/so members
    const char* gqr = "ctx.gqr[%u]";   // uint32_t lvalue
    const char* ctr = "ctx.ctr.u32";   // CTR (keep ctr_as_local = false)
    const char* xer = "ctx.xer";       // struct with so/ov/ca members
    const char* fpscr = "ctx.fpscr";   // PPCFPSCRRegister (loadFromHost / storeFromGuest)
    const char* lr = "ctx.lr";         // link register lvalue (bla)
};

enum class WiiEmitStatus
{
    NotWii,   // not ours, let XenonRecomp handle it
    Ok,       // code + disasm filled
    Invalid   // unknown opcode-4 encoding: code is a trap, disasm is ".long"
};

WiiEmitStatus wii_emit(uint32_t insn, uint32_t address, const WiiEmitNames& names,
                       std::string& code, std::string& disasm);
