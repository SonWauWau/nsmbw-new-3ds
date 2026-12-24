// line_model.cpp - follows a frame through the 3DS machine code: which lines of the instruction cache it reads (2026-12-23).
//   line_model TABLE TRACE..     TABLE: tools/line_model.py. TRACE: tools/call_order.h with branches.
// ARM11 MPCore: 16 KB, 4 ways, 32-byte lines (random replacement); second level 2 MB of the New 3DS not modelled. Only the game's functions are in it, not the
// runtime's. For comparing builds with each other, not for times.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>
struct Line { char kind; uint32_t arg; int to; uint32_t at, n; };
struct Fn { uint32_t guest; std::vector<Line> l; Line w{}; std::unordered_map<uint32_t, int> br; uint64_t instr = 0, miss = 0, calls = 0; };
static std::vector<Fn> fn; static std::vector<uint32_t> ins; static std::unordered_map<uint32_t, int> by; static std::unordered_map<uint32_t, int> brfn;
static uint32_t C[128][4]; static uint64_t acc, miss, instr, jumps, pages, lost, events, calls, through, inl; static uint32_t last = ~0u; static unsigned rnd = 1;
static uint32_t T[32][2];
static std::unordered_map<uint32_t, uint64_t> cnt; static const char* const cntf = getenv("COUNTS");      // COUNTS=FILE: how often each instruction ran
static void touch(uint32_t a, Fn& f)
{
    if (cntf) cnt[a]++;
    instr++; f.instr++; const uint32_t l = a >> 5;
    if (l == last) return;
    acc++; jumps += l != last + 1; last = l;
    uint32_t* s = C[l & 127]; for (int i = 0; i < 4; i++) if (s[i] == l) return;
    miss++; f.miss++; rnd = rnd * 1103515245u + 12345u; s[(rnd >> 16) & 3] = l;
    const uint32_t p = a >> 12; uint32_t* q = T[p & 31]; if (q[0] == p) return; if (q[1] == p) { q[1] = q[0]; q[0] = p; return; } pages++; q[1] = q[0]; q[0] = p;
}
struct Fr { int f, pos; };
static void exec(Fr& r) { Fn& f = fn[r.f]; const Line& l = f.l[r.pos]; for (uint32_t i = 0; i < l.n; i++) touch(ins[l.at + i], f); }
// straight on until a line of one of the kinds in `stop`; true: r.pos is at it, not yet executed
static bool walk(Fr& r, const char* stop) { for (int k = 0; k < 20000; k++) { const Line& l = fn[r.f].l[r.pos]; if (strchr(stop, l.kind)) return true; exec(r); r.pos = l.kind == 'g' ? l.to : r.pos + 1; if (r.pos >= (int)fn[r.f].l.size()) { r.pos--; return false; } } return false; }
int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    FILE* f = fopen(argv[1], "r"); if (!f) return 2;
    char k[4]; uint32_t g, n;
    while (fscanf(f, "%3s", k) == 1) {
        if (k[0] == 'F') { if (fscanf(f, "%x %u", &g, &n) != 2) return 2; by[g] = (int)fn.size(); fn.push_back({}); fn.back().guest = g; continue; }
        Line l{k[0], 0, 0, (uint32_t)ins.size(), 0};
        if (fscanf(f, "%u", &l.arg) != 1) return 2;
        if (k[0] == 'b') { if (fscanf(f, "%d", &l.to) != 1) return 2; fn.back().br[l.arg] = (int)fn.back().l.size(); brfn[l.arg] = (int)fn.size() - 1; }
        if (k[0] == 'g') l.to = (int)l.arg;
        if (fscanf(f, "%u", &l.n) != 1) return 2;
        for (uint32_t i = 0; i < l.n; i++) { uint32_t a; if (fscanf(f, "%x", &a) != 1) return 2; ins.push_back(a); }
        if (l.kind == 'w') fn.back().w = l; else fn.back().l.push_back(l);
    }
    fclose(f); uint64_t frames = 0;
    if (const char* on = getenv("ORDER")) {                     // ORDER=FILE: as if the functions stood in this order (guest addresses, tools/func_order.c)
        if (!(f = fopen(on, "r"))) return 2;
        uint32_t at = 0x100000; std::vector<char> done(fn.size()); std::vector<int> ord; char b[64];
        while (fgets(b, sizeof b, f)) if (b[0] != '#') { auto i = by.find((uint32_t)strtoul(b, nullptr, 16)); if (i != by.end() && !done[i->second]) { done[i->second] = 1; ord.push_back(i->second); } }
        fclose(f); for (size_t i = 0; i < fn.size(); i++) if (!done[i]) ord.push_back((int)i);
        for (int pass = 0; pass < 2; pass++) for (int i : ord) {          // the entries for pointers behind all of them
            uint32_t lo = ~0u, hi = 0; auto each = [&](auto g) { if (pass) for (uint32_t j = 0; j < fn[i].w.n; j++) g(ins[fn[i].w.at + j]); else for (auto& l : fn[i].l) for (uint32_t j = 0; j < l.n; j++) g(ins[l.at + j]); };
            each([&](uint32_t& a) { if (a < lo) lo = a; if (a > hi) hi = a; }); if (hi < lo) continue;
            each([&](uint32_t& a) { a = a - lo + at; }); at += hi - lo + 4 + 8;                                    // 8: the constants behind it, about
        }
    }
    for (int a = 2; a < argc; a++) {
        if (!(f = fopen(argv[a], "rb"))) return 2;
        std::vector<Fr> st; uint32_t v; bool mark = false; uint64_t i0 = instr, m0 = miss, fr0 = frames;
        while (fread(&v, 4, 1, f) == 1) {
            events++;
            if (v == 1) { mark = true; continue; }
            if (mark) { mark = false; frames++; }
            if (v >= 0x80000000u) {
                auto it = by.find(v); if (it == by.end()) { lost++; st.push_back({-1, -1}); continue; }
                bool ptr = true, in = false;
                if (!st.empty() && st.back().f >= 0) { Fr t = st.back();
                    // is the next call it comes to this one? (else: called from a hook, an interrupt, another thread)
                    int p = t.pos, ok = 0; for (int s = 0; s < 4000; s++) { const Line& l = fn[t.f].l[p]; if (l.kind == 'c' || l.kind == 'i') { if (!l.arg || l.arg == v) { ok = 1; ptr = !l.arg; in = l.kind == 'i'; break; } } else if (strchr("bsr", l.kind)) break; p = l.kind == 'g' ? l.to : p + 1; if (p >= (int)fn[t.f].l.size()) break; }
                    if (ok) { Fr& r = st.back(); while (walk(r, "ci")) { const Line& l = fn[r.f].l[r.pos]; exec(r); r.pos++; if (!l.arg || l.arg == v) break; } } }
                if (in) { inl++; st.push_back({-1, it->second}); continue; }           // its instructions belong to the line of the call
                { Fn& q = fn[it->second]; if (ptr) { through++; for (uint32_t i = 0; i < q.w.n; i++) touch(ins[q.w.at + i], q); } }
                fn[it->second].calls++; calls++; st.push_back({it->second, 0}); continue;
            }
            if (v == 0) { if (!st.empty()) { if (st.back().f >= 0) { Fr& r = st.back(); if (walk(r, "bsr") && fn[r.f].l[r.pos].kind == 'r') { exec(r); if (r.pos != (int)fn[r.f].l.size() - 1) { r.pos = (int)fn[r.f].l.size() - 1; exec(r); } } } st.pop_back(); } continue; }
            const uint32_t id = (v - 2) >> 1; const bool taken = v & 1; auto b = brfn.find(id); if (b == brfn.end()) { lost++; continue; }
            if (!st.empty() && st.back().f < 0 && st.back().pos == b->second) continue;
            int s = (int)st.size() - 1; while (s >= 0 && st[s].f != b->second) s--;
            if (s < 0) { st.insert(st.begin(), {b->second, fn[b->second].br[id]}); s = 0; }
            Fr& r = st[s]; Fn& q = fn[r.f]; const int at = q.br[id];
            if (!walk(r, "bsr") || r.pos != at) { if (q.l[r.pos].kind != 's') lost++; else exec(r); int p = at; while (p > 0 && !strchr("lbgsr", q.l[p - 1].kind)) p--; for (r.pos = p; r.pos < at; r.pos++) exec(r); }
            exec(r); const Line& l = q.l[at];
            if (!taken) r.pos = at + 1; else if (l.to >= 0) r.pos = l.to; else { r.pos = (int)q.l.size() - 1; }
        }
        fclose(f); const double n2 = (double)(frames - fr0 ? frames - fr0 : 1);
        printf("  %-28s %8.0f K instructions a frame, %6.0f K lines not in the cache\n", argv[a], (instr - i0) / n2 / 1e3, (miss - m0) / n2 / 1e3);
    }
    const double n2 = (double)(frames ? frames : 1);
    printf("%llu frames: %.0f K instructions, %.0f K lines read, %.1f K not in the cache, %.1f K jumps to another line, %.2f K pages not in the TLB; %.2f %% of the events not followed; %.1f K calls, %.1f K through a pointer, %.1f K inlined\n", (unsigned long long)frames, instr / n2 / 1e3, acc / n2 / 1e3, miss / n2 / 1e3, jumps / n2 / 1e3, pages / n2 / 1e3, 100.0 * lost / events, calls / n2 / 1e3, through / n2 / 1e3, inl / n2 / 1e3);
    if (cntf && (f = fopen(cntf, "w"))) { for (auto& x : cnt) fprintf(f, "%x %.4f\n", x.first, x.second / n2); fclose(f); }
    if (getenv("TOP")) { std::vector<Fn*> o; for (auto& x : fn) o.push_back(&x); const bool bi = getenv("TOP")[0] == 'i'; for (int i = 0; i < 40; i++) { size_t b = i; for (size_t j = i; j < o.size(); j++) if (bi ? o[j]->instr > o[b]->instr : o[j]->miss > o[b]->miss) b = j; std::swap(o[i], o[b]); printf("  %08X %7.1f calls %8.1f K instr %6.2f K misses\n", o[i]->guest, o[i]->calls / n2, o[i]->instr / n2 / 1e3, o[i]->miss / n2 / 1e3); } }
}
