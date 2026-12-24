// memdiff - diff two memory dumps (e.g. Dolphin's MEM1 dump vs. the recompiled build's at the same point).
// usage: memdiff <dolphin.raw> <ours.raw> [--base 0x80000000] [--map symbols.map] [--ignore 0xSTART 0xEND]... [--gap 16] [--max 40]
// exit code: 0 identical (outside ignored ranges), 1 different, 2 usage/IO error
#include "wii_validate.h"
int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: memdiff a.raw b.raw [--base 0x80000000] [--map f.map] [--ignore START END]... [--gap N] [--max N]\n"); return 2; }
    uint32_t base = 0x80000000u, gap = 16, max = 40;
    std::vector<WiiRange> ignore;
    std::vector<WiiSymbol> syms;
    for (int i = 3; i < argc; i++)
    {
        std::string a = argv[i];
        uint32_t v = 0, w = 0;
        if (a == "--base" && i + 1 < argc && wii_parse_u32(argv[i + 1], v)) { base = v; i++; }
        else if (a == "--gap" && i + 1 < argc && wii_parse_u32(argv[i + 1], v)) { gap = v; i++; }
        else if (a == "--max" && i + 1 < argc && wii_parse_u32(argv[i + 1], v)) { max = v; i++; }
        else if (a == "--map" && i + 1 < argc) { syms = wii_load_symbols(argv[++i]); }
        else if (a == "--ignore" && i + 2 < argc && wii_parse_u32(argv[i + 1], v) && wii_parse_u32(argv[i + 2], w) && w > v) { ignore.push_back({v, w}); i += 2; }
        else { fprintf(stderr, "bad argument %s\n", argv[i]); return 2; }
    }
    std::vector<uint8_t> a = wii_read_file(argv[1]), b = wii_read_file(argv[2]);
    if (a.empty() || b.empty()) { fprintf(stderr, "cannot read input\n"); return 2; }
    if (a.size() != b.size()) fprintf(stderr, "warning: sizes differ (%zu vs %zu), comparing the common prefix\n", a.size(), b.size());
    size_t n = std::min(a.size(), b.size());
    auto d = wii_memdiff(a.data(), b.data(), n, base, ignore, gap);
    fputs(wii_memdiff_report(d, a.data(), b.data(), base, syms, "a", "b", max).c_str(), stdout);
    return d.empty() ? 0 : 1;
}
