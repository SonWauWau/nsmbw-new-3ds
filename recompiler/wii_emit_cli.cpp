// wii_emit_cli
//   wii_emit_cli disasm <file>      lines "HEX|expected disasm"  -> checks decoder, exit 1 on mismatch
//   wii_emit_cli gen <in> <out.inc> lines "P <n>" then "HEX" words -> emits one C++ function per program
//   wii_emit_cli one <HEX>          prints disasm + code for one word
#include "wii_ps_emit.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
    WiiEmitNames names;
    std::string code, dis;
    if (argc >= 3 && !strcmp(argv[1], "one"))
    {
        uint32_t w = (uint32_t)strtoul(argv[2], nullptr, 16);
        WiiEmitStatus s = wii_emit(w, 0x80004000, names, code, dis);
        printf("%s\n%s\n", s == WiiEmitStatus::NotWii ? "(not wii)" : dis.c_str(), code.c_str());
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "disasm"))
    {
        std::ifstream in(argv[2]);
        std::string line;
        int n = 0, bad = 0;
        while (std::getline(in, line))
        {
            size_t bar = line.find('|');
            if (bar == std::string::npos) continue;
            uint32_t w = (uint32_t)strtoul(line.substr(0, bar).c_str(), nullptr, 16);
            std::string want = line.substr(bar + 1);
            WiiEmitStatus s = wii_emit(w, 0, names, code, dis);
            std::string got = s == WiiEmitStatus::NotWii ? "NOTWII" : dis;
            n++;
            if (got != want) { if (++bad < 15) printf("MISMATCH %08X: got '%s' want '%s'\n", w, got.c_str(), want.c_str()); }
        }
        printf("disasm: %d vectors, %d mismatches\n", n, bad);
        return bad ? 1 : 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "gen"))
    {
        std::ifstream in(argv[2]);
        std::ofstream out(argv[3]);
        std::string line;
        int count = 0, open = 0;
        while (std::getline(in, line))
        {
            if (line.empty()) continue;
            if (line[0] == 'P')
            {
                if (open) out << "}\n\n";
                out << "static void prog_" << count++ << "(Ctx& ctx)\n{\n";
                open = 1;
                continue;
            }
            uint32_t w = (uint32_t)strtoul(line.c_str(), nullptr, 16);
            WiiEmitStatus s = wii_emit(w, 0x80004000, names, code, dis);
            if (s != WiiEmitStatus::Ok) { fprintf(stderr, "unexpected status for %08X\n", w); return 1; }
            out << "\t// " << dis << "\n\t" << code << "\n";
        }
        if (open) out << "}\n\n";
        out << "static void (*const progs[])(Ctx&) = {";
        for (int i = 0; i < count; i++) out << (i % 8 ? " " : "\n\t") << "prog_" << i << ",";
        out << "\n};\nstatic const int prog_count = " << count << ";\n";
        printf("gen: %d programs\n", count);
        return 0;
    }
    fprintf(stderr, "usage: wii_emit_cli disasm <file> | gen <in> <out.inc> | one <hex>\n");
    return 2;
}
