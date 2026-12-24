#!/usr/bin/env python3
"""Builds a minimal XenonRecomp-shaped checkout. The lines apply_wii_patch.py anchors on are copied
from upstream (hedge-dev/XenonRecomp main); everything else is just enough scaffolding to compile."""
import os, sys
root = sys.argv[1]
for d in ('XenonUtils', 'XenonRecomp', 'simde/x86'): os.makedirs(os.path.join(root, d), exist_ok=True)
regs = []
for i in range(32):
    line = f" PPCRegister f{i};"
    if i == 0: regs.append("#ifndef PPC_CONFIG_NON_ARGUMENT_AS_LOCAL\n" + line + "\n#endif")
    elif i == 14: regs.append("#ifndef PPC_CONFIG_NON_VOLATILE_AS_LOCAL\n" + line)
    elif i == 31: regs.append(line + "\n#endif")
    else: regs.append(line)
gprs = "\n".join(f" PPCRegister r{i};" for i in [3, 0, 1, 2] + list(range(4, 32)))
crs = "\n".join(f" PPCCRRegister cr{i};" for i in range(8))
W = lambda p, s: open(os.path.join(root, p), 'w').write(s)
W('XenonUtils/ppc_context.h', r'''#ifndef PPC_CONTEXT_H_INCLUDED
#define PPC_CONTEXT_H_INCLUDED

#ifndef PPC_CONFIG_H_INCLUDED
#error "ppc_config.h must be included before ppc_context.h"
#endif

#include <climits>
#include <cmath>
#include <csetjmp>
#include <cstdint>
#include <cstring>
#include <simde/x86/sse.h>

#define PPC_FUNC(x) void x(PPCContext& __restrict ctx, uint8_t* base)
#define PPC_FUNC_IMPL(x) extern "C" PPC_FUNC(x)
#define PPC_WEAK_FUNC(x) __attribute__((weak,noinline)) PPC_FUNC(x)

#define PPC_FUNC_PROLOGUE() __builtin_assume(((size_t)base & 0x1F) == 0)

#ifndef PPC_LOAD_U8
#define PPC_LOAD_U8(x) *(volatile uint8_t*)(base + (x))
#endif

#ifndef PPC_LOAD_U32
#define PPC_LOAD_U32(x) __builtin_bswap32(*(volatile uint32_t*)(base + (x)))
#endif

#ifndef PPC_STORE_U32
#define PPC_STORE_U32(x, y) *(volatile uint32_t*)(base + (x)) = __builtin_bswap32(y)
#endif

#ifndef PPC_CALL_INDIRECT_FUNC
#define PPC_CALL_INDIRECT_FUNC(x) (PPC_LOOKUP_FUNC(base, x))(ctx, base)
#endif

typedef void PPCFunc(struct PPCContext& __restrict__ ctx, uint8_t* base);

union PPCRegister
{
 int8_t s8;
 uint8_t u8;
 int16_t s16;
 uint16_t u16;
 int32_t s32;
 uint32_t u32;
 int64_t s64;
 uint64_t u64;
 float f32;
 double f64;
};

struct PPCXERRegister
{
 uint8_t so;
 uint8_t ov;
 uint8_t ca;
};

struct PPCCRRegister
{
 uint8_t lt;
 uint8_t gt;
 uint8_t eq;
 union
 {
 uint8_t so;
 uint8_t un;
 };
};

struct PPCFPSCRRegister
{
 uint32_t csr;

#if defined(__x86_64__) || defined(_M_X64)
 static constexpr size_t RoundShift = 13;
 inline uint32_t getcsr() noexcept
 {
 return simde_mm_getcsr();
 }
#elif defined(__aarch64__) || defined(_M_ARM64)
 // RMode
 static constexpr size_t RoundShift = 22;
 inline uint32_t getcsr() noexcept
 {
 uint64_t csr;
 __asm__ __volatile__("mrs %0, fpcr" : "=r"(csr));
 return csr;
 }
#else
# error "Missing implementation for FPSCR."
#endif
};

struct alignas(0x40) PPCContext
{
''' + gprs + r'''
 uint64_t lr;
 PPCRegister ctr;
 PPCXERRegister xer;
''' + crs + r'''
 PPCFPSCRRegister fpscr;

''' + "\n".join(regs) + r'''
};

#endif
''')
W('simde/x86/sse.h', '#pragma once\n#include <cstdint>\nstatic inline uint32_t simde_mm_getcsr(void) { return 0; }\n')
W('XenonRecomp/recompiler.cpp', r'''#include "pch.h"
#include "recompiler.h"
#include <xex_patcher.h>

bool Recompiler::LoadConfig(const std::string_view& configFilePath)
{
    config.Load(configFilePath);
    std::vector<uint8_t> file = LoadFile((config.directoryPath + config.filePath).c_str());
    image = Image::ParseImage(file.data(), file.size());
    return true;
}

void Recompiler::Analyse()
{
    auto& pdata = *image.Find(".pdata");
    size_t count = pdata.size / sizeof(IMAGE_CE_RUNTIME_FUNCTION);
    auto* pf = (IMAGE_CE_RUNTIME_FUNCTION*)pdata.data;
    for (size_t i = 0; i < count; i++)
        functions.push_back(ByteSwap(pf[i].BeginAddress));
}

bool Recompiler::Recompile(uint32_t base, const uint32_t* data)
{
    auto midAsmHook = config.midAsmHooks.find(base);
    auto printMidAsmHook = [&]() { println("\tMIDASM_AFTER();"); };
    auto r = [&](size_t index) { return fmt::format("ctx.r{}", index); };
    struct { struct { uint32_t r; } second; } switchTableObj{{3}};
    auto* switchTable = &switchTableObj;

    int id = insn.opcode->id;

    switch (id)
    {
    case 1:
        println("\tswitch ({}.u64) {{", r(switchTable->second.r));
        break;
    default:
        println("\t// xenon path 0x{:08X}", ByteSwap(*data));
        break;
    }
    return true;
}
''')
W('XenonRecomp/recompiler_config.h', '#pragma once\nstruct RecompilerConfig\n{\n    std::string directoryPath;\n    std::string filePath;\n'
  '    std::string switchTableFilePath;\n    std::map<uint32_t, MidAsmHookStub> midAsmHooks;\n    void Load(const std::string_view& configFilePath);\n};\n')
W('XenonRecomp/recompiler_config.cpp', r'''#include "recompiler_config.h"
void RecompilerConfig::Load(const std::string_view& configFilePath)
{
    if (auto mainPtr = toml["main"].as_table())
    {
        const auto& main = *mainPtr;
        switchTableFilePath = main["switch_table_file_path"].value_or<std::string>("");
    }
}
''')
W('XenonRecomp/CMakeLists.txt', '''cmake_minimum_required (VERSION 3.8)

project("XenonRecomp")

add_executable(XenonRecomp 
 "main.cpp" 
 "recompiler.cpp"
 "test_recompiler.cpp" 
 "recompiler_config.cpp")

target_precompile_headers(XenonRecomp PUBLIC "pch.h")
''')
# scaffolding the real repo has: pch.h, recompiler.h, image.h/section.h (copied from upstream), fmt, toml
W('XenonUtils/section.h', '''#pragma once
#include <cstdint>
#include <string>
enum SectionFlags : uint8_t { SectionFlags_None = 0, SectionFlags_Data = 1, SectionFlags_Code = 2 };
struct Section
{
    std::string name{}; size_t base{}; uint32_t size{}; SectionFlags flags{}; uint8_t* data{};
};
struct SectionComparer
{
    using is_transparent = void;
    bool operator()(const Section& lhs, size_t rhs) const { return lhs.base < rhs; }
    bool operator()(size_t lhs, const Section& rhs) const { return lhs < rhs.base; }
    bool operator()(const Section& lhs, const Section& rhs) const { return lhs.base < rhs.base; }
};
''')
W('XenonUtils/image.h', '''#pragma once
#include <memory>
#include <set>
#include <string_view>
#include <section.h>
struct Image
{
    std::unique_ptr<uint8_t[]> data{}; size_t base{}; uint32_t size{}; size_t entry_point{};
    std::set<Section, SectionComparer> sections{};
    void Map(const std::string_view& name, size_t base, uint32_t size, uint8_t flags, uint8_t* data)
    { sections.insert({ std::string(name), this->base + base, size, static_cast<SectionFlags>(flags), data }); }
    const Section* Find(const std::string_view& name) const
    { for (const auto& s : sections) if (s.name == name) return &s; return nullptr; }
    static Image ParseImage(const uint8_t*, size_t) { return {}; }
};
''')
W('XenonRecomp/pch.h', '''#pragma once
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
#include <image.h>
namespace fmt {
template <class... A> std::string format(std::format_string<A...> f, A&&... a) { return std::format(f, std::forward<A>(a)...); }
template <class... A> void println(std::format_string<A...> f, A&&... a) { std::puts(std::format(f, std::forward<A>(a)...).c_str()); }
}
template <class T> T ByteSwap(T v) { if constexpr (sizeof(T) == 4) return __builtin_bswap32(v); else return v; }
struct IMAGE_CE_RUNTIME_FUNCTION { uint32_t BeginAddress; uint32_t Data; };
struct MidAsmHookStub { bool afterInstruction = false; };
inline std::map<std::string, std::string> g_toml_values;   // test stand-in for toml++
struct TomlNode {
    std::string key;
    const TomlNode* as_table() const { return this; }
    TomlNode operator[](const char* k) const { return TomlNode{k}; }
    template <class T> T value_or(T d) const
    {
        if constexpr (std::is_same_v<T, std::string>) { auto it = g_toml_values.find(key); if (it != g_toml_values.end()) return it->second; }
        return d;
    }
};
inline TomlNode toml;
inline std::vector<uint8_t> LoadFile(const char* p)
{ std::ifstream f(p, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }
''')
W('XenonRecomp/xex_patcher.h', '#pragma once\n')
W('XenonRecomp/recompiler.h', '''#pragma once
#include "recompiler_config.h"
struct Recompiler
{
    RecompilerConfig config; Image image; std::vector<uint32_t> functions; std::string out;
    struct { struct { int id = 0; } *opcode; } insn{};
    template <class... A> void println(std::format_string<A...> f, A&&... a) { out += std::format(f, std::forward<A>(a)...); out += "\\n"; }
    bool LoadConfig(const std::string_view& configFilePath);
    void Analyse();
    bool Recompile(uint32_t base, const uint32_t* data);
};
''')
