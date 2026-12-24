// Tests for the launcher's support code: guest call-stack tracing (wii_trace) and the boot
// globals / DOL loading helpers (wii_boot). The launcher itself needs the real main.dol and is
// run by hand (./build_launcher.sh && build/launcher/wii_launcher main.dol).
#include "wii_trace.h"
#include "wii_boot.h"
#include "wii_mem.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Shaped like recompiled code: the prologue macro form the launcher build injects.
#define PROLOGUE() WiiTraceFrame wii_trace_frame_(__func__)
extern "C" void __imp__sub_80001000(std::string* out);
extern "C" void __imp__sub_80002000(std::string* out, int depth)
{
    PROLOGUE();
    if (depth) { __imp__sub_80002000(out, depth - 1); return; }
    char buf[256];
    *out = wii_trace_chain(buf, sizeof buf, 8);
}
extern "C" void __imp__sub_80001000(std::string* out)
{
    PROLOGUE();
    __imp__sub_80002000(out, 1);
}

static void put32(std::vector<uint8_t>& v, size_t o, uint32_t x)
{
    v[o] = x >> 24; v[o + 1] = x >> 16; v[o + 2] = x >> 8; v[o + 3] = x;
}

int main()
{
    // ---- trace ----
    std::string chain;
    CHECK(wii_trace_depth == 0);
    __imp__sub_80001000(&chain);
    CHECK(chain == "sub_80002000 <- sub_80002000 <- sub_80001000");   // innermost first, __imp__ stripped
    CHECK(wii_trace_depth == 0);                                      // every return path pops
    CHECK(wii_trace_calls == 3);
    CHECK(wii_trace_max_depth == 3);                                  // deepest chain kept after the returns
    CHECK(std::string(wii_trace_deepest[0]) == "__imp__sub_80001000"); // outermost first
    CHECK(std::string(wii_trace_deepest[2]) == "__imp__sub_80002000");
    {   // a shallower chain later does not replace it; a deeper one does
        WiiTraceFrame a("__imp__x1");
        WiiTraceFrame b("__imp__x2");
        CHECK(wii_trace_max_depth == 3 && std::string(wii_trace_deepest[0]) == "__imp__sub_80001000");
        WiiTraceFrame c("__imp__x3");
        WiiTraceFrame d("__imp__x4");
        CHECK(wii_trace_max_depth == 4 && std::string(wii_trace_deepest[0]) == "__imp__x1");
        CHECK(std::string(wii_trace_deepest[3]) == "__imp__x4");
    }
    char buf[64];
    CHECK(std::string(wii_trace_chain(buf, sizeof buf, 4)) == "(no guest frame)");
    CHECK(std::string(wii_trace_frame(0)) == "?");
    {
        WiiTraceFrame a("__imp___xstart");
        WiiTraceFrame b("__imp__sub_801AA800");
        CHECK(std::string(wii_trace_frame(0)) == "sub_801AA800");
        CHECK(std::string(wii_trace_frame(1)) == "_xstart");
        char tiny[20];   // truncates at a frame boundary, stays terminated
        CHECK(std::string(wii_trace_chain(tiny, sizeof tiny, 4)) == "sub_801AA800");
    }
    {   // overflow: deeper frames are counted but not stored
        std::vector<WiiTraceFrame*> v;
        for (unsigned i = 0; i < WII_TRACE_MAX + 5; i++) v.push_back(new WiiTraceFrame("__imp__sub_deep"));
        CHECK(wii_trace_depth == WII_TRACE_MAX + 5);
        CHECK(std::string(wii_trace_frame(0)) == "?");
        CHECK(std::string(wii_trace_frame(5)) == "sub_deep");
        for (size_t i = v.size(); i-- > 0;) delete v[i];
        CHECK(wii_trace_depth == 0);
    }

    // ---- boot globals ----
    std::vector<uint8_t> mem1(WII_MEM1_MAP_SIZE, 0xAA), mem2(WII_MEM2_SIZE);
    wii_mem_init(mem1.data(), mem2.data());
    wii_boot_lowmem("SMNE01");
    CHECK(std::memcmp(&mem1[0], "SMNE01", 6) == 0);
    CHECK(wii_load_u32(0x80000018) == 0x5D1C9EA3u);   // Wii magic
    CHECK(wii_load_u32(0x80000028) == WII_MEM1_SIZE);
    CHECK(wii_load_u32(0x800000F4) == 0);             // no BI2: __start skips the debugger path
    CHECK(wii_load_u32(0x800000F8) == 243000000u);
    CHECK(wii_load_u32(0x800000FC) == 729000000u);
    CHECK(wii_load_u32(0x80003118) == WII_MEM2_HW_SIZE);
    CHECK(wii_load_u32(0x80003180) == 0x534D4E45u);   // "SMNE"
    CHECK(wii_load_u32(0x800030E8) == 0);             // no debugger kind
    CHECK(mem1[0x3FFF] == 0 && mem1[0x4000] == 0xAA); // clears exactly the low 16 KB

    // ---- DOL loading through a file ----
    std::vector<uint8_t> dol(0x100 + 0x20, 0);
    put32(dol, 0x00, 0x100);          // text0 file offset
    put32(dol, 0x48, 0x80004000);     // text0 address
    put32(dol, 0x90, 0x20);           // text0 size
    put32(dol, 0xD8, 0x80005000);     // bss
    put32(dol, 0xDC, 0x40);
    put32(dol, 0xE0, 0x80004010);     // entry
    put32(dol, 0x100, 0x7C0802A6);
    const char* path = "build/t_boot.dol";
    FILE* f = std::fopen(path, "wb");
    CHECK(f != nullptr);
    if (f) { std::fwrite(dol.data(), 1, dol.size(), f); std::fclose(f); }
    std::memset(&mem1[0x5000], 0xEE, 0x40);
    WiiDol d;
    CHECK(wii_boot_load_dol(path, &d) == WII_DOL_OK);
    CHECK(d.entry_point == 0x80004010);
    CHECK(wii_load_u32(0x80004000) == 0x7C0802A6u);
    CHECK(wii_load_u32(0x80005000) == 0 && wii_load_u32(0x8000503C) == 0);
    CHECK(wii_boot_load_dol("build/does_not_exist.dol", &d) != WII_DOL_OK);
    std::remove(path);

    std::printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
