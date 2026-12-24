// wii_validate - run one recompiled function from a Dolphin entry snapshot and diff against the exit snapshot.
// Build it INTO the recompiled game (it needs PPCContext, PPCFuncMappings and the generated code):
//   wii_validate <entry.snap> <exit.snap> [--map symbols.map]
// The function to run is the entry snapshot's `pc`. Exit code 0 = match, 1 = mismatch, 2 = error.
#ifndef WII_VALIDATE_NO_MAIN
#include <ppc_context.h>
#include <wii/wii_validate.h>
extern PPCFuncMapping PPCFuncMappings[];

int main(int argc, char** argv)
{
    if (argc < 3) { fprintf(stderr, "usage: wii_validate entry.snap exit.snap [--map symbols.map]\n"); return 2; }
    std::vector<WiiSymbol> syms;
    if (argc >= 5 && std::string(argv[3]) == "--map") syms = wii_load_symbols(argv[4]);
    WiiSnapshot in, out;
    std::string err, rep;
    if (!wii_snapshot_load(argv[1], in, err) || !wii_snapshot_load(argv[2], out, err)) { fprintf(stderr, "%s\n", err.c_str()); return 2; }
    if (!in.has_pc) { fprintf(stderr, "entry snapshot needs a pc line\n"); return 2; }
    static uint8_t* m1 = (uint8_t*)calloc(1, WII_MEM1_MAP_SIZE);
    static uint8_t* m2 = (uint8_t*)calloc(1, WII_MEM2_SIZE);
    wii_mem_init(m1, m2);
    wii_funcs_init_from_mappings(PPCFuncMappings);
    PPCFunc* fn = (PPCFunc*)wii_func_find(in.pc);
    if (!fn) { fprintf(stderr, "no recompiled function at 0x%08X\n", in.pc); return 2; }
    static PPCContext ctx{};
    if (!wii_snapshot_apply(in, ctx, err)) { fprintf(stderr, "%s\n", err.c_str()); return 2; }
    fn(ctx, nullptr);
    int bad = wii_snapshot_compare(out, ctx, syms, rep);
    printf("%s0x%08X: %s\n", rep.c_str(), in.pc, bad ? "MISMATCH" : "match");
    return bad ? 1 : 0;
}
#endif
