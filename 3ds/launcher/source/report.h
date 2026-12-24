/* report.h - the launcher's numbers for the log and the bottom screen (part of main.c), on a thread of their own. 2026-12-23.
 *
 * Up to CIA 42 the game's own thread did this: once a second a line of text on the console (which moves the whole bottom screen up), a
 * comparison of that screen byte by byte and a look at the CPU's speed (256 KB read), every 5 s the top screen read back, every 10 s
 * some 40 lines with 200 numbers, with the GX thread stopped. In a scene that needs the whole 16.7 ms each of them was a stutter:
 * hardware run 10 lost a picture at every single one. Now the game's thread copies a few counters and wakes this one, which has the lowest
 * priority on the system's core. Everything it reads belongs to others who go on writing: only numbers, never a list. */
#define printf rep_printf
static char g_rep_text[48 * 1024];
static size_t g_rep_n;
static __attribute__((format(printf, 1, 2))) void rep_printf(const char* f, ...)
{
    va_list v;
    va_start(v, f);
    const int n = vsnprintf(g_rep_text + g_rep_n, sizeof g_rep_text - g_rep_n, f, v);
    va_end(v);
    if (n > 0) g_rep_n = g_rep_n + (size_t)n < sizeof g_rep_text ? g_rep_n + (size_t)n : sizeof g_rep_text - 1;
}
typedef struct Ask {
    unsigned count; int beat, big;
    u64 now;
    uint64_t prof[WII_PROF_N];
    const FrameHalf* frames;              /* frame_log.h, NULL: none */
} Ask;
static void report(const Ask* a)
{
    const unsigned count = a->count; const int big = a->big; const u64 now = a->now;
    g_rep_n = 0;
    cpu_watch(count, big);
    const u64 big_prev = g_last_big;
    if (big) g_last_big = now;
    const double dt = secs(now - g_last_tick);
    if (!g_drawdone)
        for (const WiiHook* h = wii_hook_first(); h; h = h->next) if (h->addr == 0x801C4EA0u) g_drawdone = h;
    const unsigned long long draws = g_drawdone ? g_drawdone->calls : 0;
    const unsigned long long hw = wii_launcher_hw_accesses(), tb = wii_timebase_reads;
    /* one 40-column line: retrace, seconds, VI interrupts/s (59.94 max), GXDrawDone/s (PC: ~125 = full speed),
       hardware accesses/s (k), guest timebase reads/s (k; each one is an SVC here) */
    if (dt > 0)
        fprintf(stderr, "%u t%.0f vi%.1f dr%.1f hw%.0fk tb%.1fk\n", count, secs(now - g_t0), (count - g_last_count) / dt,
                (draws - g_last_draws) / dt, (hw - g_last_hw) / dt / 1000.0, (tb - g_last_tb) / dt / 1000.0);
    printf("3DS: retrace %u t %.1f s: %.2f vi/s %.2f draws/s %.0f hw accesses/s %.0f timebase reads/s\n", count,
           secs(now - g_t0), dt > 0 ? (count - g_last_count) / dt : 0.0, dt > 0 ? (draws - g_last_draws) / dt : 0.0,
           dt > 0 ? (hw - g_last_hw) / dt : 0.0, dt > 0 ? (tb - g_last_tb) / dt : 0.0);
    g_last_hw = hw;
    g_last_tb = tb;
    g_last_draws = draws;
    g_last_count = count;
    g_last_tick = now;
    if (big) {                             /* time split since the last one (wii_prof.h) */
        /* (up to CIA 42 the GX thread was made to stop here: the numbers below are read while it goes on, one may be a frame newer) */
        const int gxt = wii_gxthread_running();
        uint64_t d[WII_PROF_N], tot = 0;
        for (int i = 0; i < WII_PROF_N; i++) { d[i] = a->prof[i] - g_prof_last[i]; g_prof_last[i] = a->prof[i]; tot += d[i]; }
        if (tot) {
            int top[3] = {-1, -1, -1};
            for (int k = 0; k < 3; k++)
                for (int i = 0; i < WII_PROF_N; i++)
                    if (i != top[0] && i != top[1] && (top[k] < 0 || d[i] > d[top[k]])) top[k] = i;
            fprintf(stderr, "cpu:");
            for (int k = 0; k < 3; k++) fprintf(stderr, " %s %.0f%%", wii_prof_names[top[k]], 100.0 * d[top[k]] / tot);
            fprintf(stderr, "\n");
            printf("3DS: retrace %u, time split since the last split:", count);
            for (int i = 0; i < WII_PROF_N; i++) if (d[i]) printf(" %s %.1f%%", wii_prof_names[i], 100.0 * d[i] / tot);
            printf("\n");
            /* GX thread: busy time on core 2; the "GX backend" share above is then the game WAITING for it */
            double gx_busy = 0;
            if (gxt) {
                const WiiGxThreadStats* t = wii_gxthread_stats();
                const double wall = secs(now - big_prev);
                gx_busy = (double)(t->busy_ticks - g_gxt_last.busy_ticks);
                if (wall > 0) {
                    printf("3DS: retrace %u, GX thread (core 2): busy %.1f%% of wall time, game waited for it in GXDrawDone %.1f%% "
                           "(%llu of %llu calls), ring full %.1f%% (%llu), %.1f MB\n", count, 100.0 * secs(t->busy_ticks - g_gxt_last.busy_ticks) / wall,
                           100.0 * secs(t->sync_ticks - g_gxt_last.sync_ticks) / wall, (unsigned long long)(t->sync_waits - g_gxt_last.sync_waits),
                           (unsigned long long)(t->syncs - g_gxt_last.syncs), 100.0 * secs(t->full_ticks - g_gxt_last.full_ticks) / wall,
                           (unsigned long long)(t->full_waits - g_gxt_last.full_waits), (t->bytes - g_gxt_last.bytes) / 1048576.0);
                    const uint64_t fn = t->fr_n - g_gxt_last.fr_n;
                    if (fn) printf("3DS: retrace %u, game frames: %llu, %.1f ms each = picture copy + retrace %.1f, no graphics sent yet %.1f, sending + game logic %.1f, waiting for the GX thread %.1f; "
                                   "in the last two the GX thread had nothing to do for %.1f\n", count, (unsigned long long)fn,
                                   1e3 * secs(t->fr_begin + t->fr_lead + t->fr_body + t->fr_wait - g_gxt_last.fr_begin - g_gxt_last.fr_lead - g_gxt_last.fr_body - g_gxt_last.fr_wait) / fn,
                                   1e3 * secs(t->fr_begin - g_gxt_last.fr_begin) / fn, 1e3 * secs(t->fr_lead - g_gxt_last.fr_lead) / fn, 1e3 * secs(t->fr_body - g_gxt_last.fr_body) / fn,
                                   1e3 * secs(t->fr_wait - g_gxt_last.fr_wait) / fn, 1e3 * secs(t->fr_starved - g_gxt_last.fr_starved) / fn);
                    fprintf(stderr, "gxt: busy %.0f%% wait %.0f%%\n", 100.0 * secs(t->busy_ticks - g_gxt_last.busy_ticks) / wall,
                            100.0 * secs(t->sync_ticks - g_gxt_last.sync_ticks) / wall);
                }
                g_gxt_last = *t;
            }
            if (wii_dvdthread_mode() == WII_DVD_THREAD) {
                static WiiDvdThreadStats was;
                WiiDvdThreadStats t;
                wii_dvdthread_stats(&t);
                const double wall = secs(now - big_prev), busy = secs(t.busy_ticks - was.busy_ticks), mb = (t.bytes - was.bytes) / 1048576.0;
                if (wall > 0) printf("3DS: retrace %u, disc thread: %llu reads, %.2f MB, busy %.1f%% of wall time (%.1f MB/s), %llu files opened in %.1f ms each, the game had nothing else to do for %.1f%%\n", count,
                                     (unsigned long long)(t.reads - was.reads), mb, 100.0 * busy / wall, busy > 0 ? mb / busy : 0.0,
                                     (unsigned long long)(t.opens - was.opens), t.opens > was.opens ? 1e3 * secs(t.open_ticks - was.open_ticks) / (double)(t.opens - was.opens) : 0.0,
                                     100.0 * secs(t.wait_ticks - was.wait_ticks) / wall);
                was = t;
            }
            if (wii_axthread_mode() == WII_AX_THREAD) {
                static WiiAxThreadStats was;
                const WiiAxThreadStats* t = wii_axthread_stats();
                const double wall = secs(now - big_prev);
                if (wall > 0) printf("3DS: retrace %u, sound thread: busy %.1f%% of wall time, %llu lists, the game waited %.1f%% (%llu times)\n", count,
                                     100.0 * secs(t->busy_ticks - was.busy_ticks) / wall, (unsigned long long)(t->lists - was.lists),
                                     100.0 * secs(t->wait_ticks - was.wait_ticks) / wall, (unsigned long long)(t->waits - was.waits));
                was = *t;
            }
            const WiiGxStats* gs = wii_gx_stats();
            const double gx_total = gxt ? gx_busy : (double)d[WII_PROF_GX];
            if (gx_total > 0 && gs->prof_sampled > g_gx_prev.prof_sampled) {   /* where the GX time goes */
                double e[WII_GX_PROF_N], sum = 0;
                wii_gx_prof_estimate(gs, &g_gx_prev, e);
                const double gx = gx_total;
                printf("3DS: retrace %u, GX split (estimate, %llu of %llu draws timed), %% of GX time:", count,
                       (unsigned long long)(gs->prof_sampled - g_gx_prev.prof_sampled), (unsigned long long)(gs->prof_draws - g_gx_prev.prof_draws));
                for (int i = 0; i < WII_GX_PROF_N; i++) { printf(" %s %.1f", wii_gx_prof_names[i], 100.0 * e[i] / gx); sum += e[i]; }
                printf(", rest (stream, registers) %.1f\n", 100.0 * (gx - sum) / gx);
                fprintf(stderr, "gx: vtx %.0f st %.0f tex %.0f be %.0f cp %.0f%%\n", 100.0 * e[WII_GX_PROF_VERTEX] / gx,
                        100.0 * e[WII_GX_PROF_STATE] / gx, 100.0 * e[WII_GX_PROF_TEXTURE] / gx,
                        100.0 * e[WII_GX_PROF_BACKEND] / gx, 100.0 * e[WII_GX_PROF_COPY] / gx);
            }
            g_gx_prev = *gs;
            if (g_samp_on) {                   /* which guest functions (wii_sampler.h) */
                char pre[48];
                snprintf(pre, sizeof pre, "3DS: retrace %u, ", count);
                uint32_t ha[3]; double hp[3];
                const unsigned hn = wii_sampler_top_self(ha, hp, 3);
                if (hn) {
                    fprintf(stderr, "hot:");
                    for (unsigned i = 0; i < hn; i++) fprintf(stderr, " %08lX %.0f%%", (unsigned long)ha[i], hp[i]);
                    fprintf(stderr, "\n");
                }
                wii_sampler_report(stdout, pre, 1, 24);
            }
        }
    }
    if (g_var_msg[0]) { fprintf(stderr, "%s", g_var_msg); g_var_msg[0] = 0; }
    if (g_cpu_msg[0]) { fprintf(stderr, "%s", g_cpu_msg); g_cpu_msg[0] = 0; }
    if (big && gx_citro_active()) {
        const GxCitroStats* g = gx_citro_stats();
        printf("3DS: retrace %u, GX textures in linear %p..%p, copy targets %llu made %llu reused %llu deleted, tex_free(NULL) %llu\n", count,
               (void*)g->tex_lo, (void*)g->tex_hi, (unsigned long long)g->rt_created, (unsigned long long)g->rt_reused,
               (unsigned long long)g->rt_deleted,
               (unsigned long long)g->null_free);
        fprintf(stderr, "gx %llu drawn %llu skip %llu cp\n", (unsigned long long)g->frames_drawn,
                (unsigned long long)g->frames_skipped, (unsigned long long)g->efb_copies);
        {   /* frame end = cache flush + C3D_FrameEnd (gx_citro.c frame_end), since the last report */
            static uint64_t fe_t, fe_n, fe_b;
            const uint64_t dn = g->fe_n - fe_n;
            if (dn) {
                const double ms = (double)(g->fe_ticks - fe_t) / dn / (SYSCLOCK_ARM11 / 1000.0), kb = (double)(g->flush_bytes - fe_b) / dn / 1024.0;
                printf("3DS: retrace %u, GX frame end (cache flush + C3D_FrameEnd, %s): %.2f ms a frame, %.0f KB flushed a frame, %llu frames\n",
                       count, gx_citro_opt_stream ? "in parts: what each list reads" : gx_citro_opt_fullflush ? "whole linear heap" : "used VBO + index ranges", ms, kb, (unsigned long long)dn);
                fprintf(stderr, "frame end %.1f ms, %.0f KB\n", ms, kb);
            }
            fe_t = g->fe_ticks; fe_n = g->fe_n; fe_b = g->flush_bytes;
        }
        {   /* the GPU transform's paths, what was left out, the parts of a frame (gx_stream.h), since the last report */
            static GxCitroStats p;
            const double n = (double)(g->frames_drawn - p.frames_drawn), sn = (double)(g->streamed - p.streamed);
            if (n > 0) {
                static const char* const name[4] = {"general", "short", "normals", "animated"};
                printf("3DS: retrace %u, GX per drawn frame:", count);
                for (int k = 0; k < 4; k++)
                    printf(" %s %.0f draws %.0f vertices,", name[k], (double)(g->kind_draws[k] - p.kind_draws[k]) / n, (double)(g->kind_verts[k] - p.kind_verts[k]) / n);
                printf(" off screen %.0f draws %.0f vertices, drawn in %.0f pieces; %.1f command lists", (double)(g->culled_draws - p.culled_draws) / n,
                       (double)(g->culled_verts - p.culled_verts) / n, (double)(g->pieces - p.pieces) / n, (double)(g->lists - p.lists) / n);
                if (sn > 0) printf(", the GPU's start on it to the picture %.1f ms, frame end to picture %.1f ms", (g->span_ms - p.span_ms) / sn, (g->tail_ms - p.tail_ms) / sn);
                const WiiGxStats* w = wii_gx_stats();
                printf("; %llu frames left out because the game was late\n", (unsigned long long)(g->late_skips - p.late_skips));
                {   /* what is not drawn because it changes nothing (wii_gx.h wii_gx_opt_skip); two frames at a time (gx_frames.h) */
                    static WiiGxStats o;
                    const double q = n;
                    printf("3DS: retrace %u, GX per drawn frame, not drawn because nothing changes: %.1f runs, %.1f copies as before, %.1f of one colour, %.1f of a part, %.1f clears, %.1f of %.1f runs beside the picture; "
                           "%.1f copies made; begun while the GPU drew the last frame %.0f %%, queue started anew %llu times (%llu forced, %.1f ms each), texels read back %llu (%llu not possible)\n", count,
                           (double)(w->dead_draws - o.dead_draws) / q, (double)(w->copies_same - o.copies_same) / q, (double)(w->copies_flat - o.copies_flat) / q, (double)(w->copies_part - o.copies_part) / q,
                           (double)(w->clears_saved - o.clears_saved) / q, (double)(w->held_draws - o.held_draws - (w->held_drawn - o.held_drawn)) / q, (double)(w->held_draws - o.held_draws) / q,
                           (double)(g->efb_copies - p.efb_copies) / q, 100.0 * (double)(g->overlapped - p.overlapped) / q, (unsigned long long)(g->drains - p.drains), (unsigned long long)(g->drains_full - p.drains_full),
                           g->drains > p.drains ? (g->drain_ms - p.drain_ms) / (double)(g->drains - p.drains) : 0.0,
                           (unsigned long long)(g->px_reads - p.px_reads), (unsigned long long)(g->px_late - p.px_late));
                    o = *w;
                }
                if (gx_citro_opt_use_check) printf("3DS: retrace %u, gx use: %llu pieces of memory looked at again, %llu changed while the GPU could read them\n", count, (unsigned long long)g->use_checked, (unsigned long long)g->use_bad);
                printf("3DS: retrace %u, GX pictures the game takes once, in left-out frames since the start: %llu drawn after all (last 0x%08X %ux%u in frame %u), "
                       "%llu failed, %llu lost (last 0x%08X %ux%u in frame %u); now frame %llu\n", count,
                       (unsigned long long)w->redone, (unsigned)w->redo_last[0], (unsigned)(w->redo_last[1] >> 16), (unsigned)(w->redo_last[1] & 0xFFFF), (unsigned)w->redo_last[2],
                       (unsigned long long)w->redo_failed, (unsigned long long)w->copies_lost, (unsigned)w->lost_last[0], (unsigned)(w->lost_last[1] >> 16),
                       (unsigned)(w->lost_last[1] & 0xFFFF), (unsigned)w->lost_last[2], (unsigned long long)w->frames);
            }
            p = *g;
        }
        {   /* GPU time per frame and how the frame begins went (gx_citro.c gpu_begin), since the last report */
            static GxCitroStats p;
            const uint64_t n = g->gpu_n - p.gpu_n, w = g->gpu_waits - p.gpu_waits, to = g->gpu_timeouts - p.gpu_timeouts,
                           sk = g->frames_skipped - p.frames_skipped, rd = g->gpu_ready - p.gpu_ready;
            const double gms = n ? (g->gpu_ms - p.gpu_ms) / n : 0.0, wms = w + to ? (g->gpu_wait_ms - p.gpu_wait_ms) / (w + to) : 0.0;
            printf("3DS: retrace %u, GPU %.1f ms a frame (longest so far %.1f); frame begins: GPU ready %llu, waited %llu (%.1f ms each), "
                   "skipped %llu (%llu: the GPU was busy and the game had no time; longest wait allowed %d ms)\n", count, gms, g->gpu_ms_max, (unsigned long long)rd,
                   (unsigned long long)w, wms, (unsigned long long)sk, (unsigned long long)to, gx_citro_opt_wait);
            {
                const uint64_t a = g->res_n[0] - p.res_n[0], b = g->res_n[1] - p.res_n[1];
                printf("3DS: retrace %u, pixels a row (screen %d): 320 in %llu pictures (GPU %.1f ms), 512 in %llu (GPU %.1f ms); up %u, down %u times since the start, 512 takes %.2f times as long\n", count,
                       gx_citro_opt_wide ? 800 : 400, (unsigned long long)a, a ? (g->res_ms[0] - p.res_ms[0]) / (double)a : 0.0, (unsigned long long)b, b ? (g->res_ms[1] - p.res_ms[1]) / (double)b : 0.0,
                       (unsigned)g->res_ups, (unsigned)g->res_downs, (double)g->res_cost);
            }
            fprintf(stderr, "GPU %.0f ms, waited %llu x %.0f ms, skip %llu\n", gms, (unsigned long long)w, wms, (unsigned long long)sk);
            p = *g;
        }
        {   /* new in CIA 44 */
            const WiiGxStats* w = wii_gx_stats();
            printf("3DS: retrace %u, since the start: %llu pictures the game did not draw because it was late (%llu told too late), %llu tiles put into sheets (%llu new), coins rendered %llu, kept %llu; "
                   "pairs that may touch %llu; inputs copied together %llu; accelerometer %d %d %d, tilt %.2f\n", count, (unsigned long long)w->game_left, (unsigned long long)w->game_left_late,
                   (unsigned long long)w->tile_blits, (unsigned long long)w->tile_writes, nsmbw_coins_drawn, nsmbw_coins_kept, nsmbw_pairs_hit, (unsigned long long)g->relaid,
                   g_tilt_raw[0], g_tilt_raw[1], g_tilt_raw[2], (double)g_tilt);
        }
        printf("3DS: retrace %u, GX frames drawn %llu skipped %llu (GPU busy) %llu (frameskip), draws %llu (%llu GPU draws, %llu GPU transform), "
               "command buffer peak %u KB, EFB copies %llu, vbo full %llu, "
               "index buffer full %llu, quads dropped %llu, base moves %llu, cmdbuf full %llu, texture alloc failed %llu, copy failed %llu, old copies given back %llu, into the second texture of an address %llu, runs that show a repeating texture once %llu, VRAM free %u KB\n", count,
               (unsigned long long)g->frames_drawn, (unsigned long long)g->frames_skipped, (unsigned long long)g->frames_frameskip,
               (unsigned long long)g->draws, (unsigned long long)g->gpu_draws, (unsigned long long)g->xf_draws, g->cmd_peak * 4 / 1024,
               (unsigned long long)g->efb_copies, (unsigned long long)g->vbo_full,
               (unsigned long long)g->idx_full, (unsigned long long)g->quads_dropped, (unsigned long long)g->rebases,
               (unsigned long long)g->cmdbuf_full, (unsigned long long)g->tex_alloc_failed, (unsigned long long)g->copy_failed, (unsigned long long)wii_gx_stats()->copies_dropped, (unsigned long long)wii_gx_stats()->copies_other, (unsigned long long)wii_gx_stats()->runs_unseamed, (unsigned)(vramSpaceFree() / 1024));
        {   /* what the player sees (gx_show.h), and the longest frames (frame_log.h) */
            static GxCitroStats p;
            printf("3DS: retrace %u, pictures by the refreshes they stayed on the screen: 1: %u, 2: %u, 3: %u, more: %u; finished but never seen %u; shortest wait for a refresh %.1f ms; "
                   "screen %.3f Hz, game %.3f Hz%s\n", count, (unsigned)(g->stay[0] - p.stay[0]), (unsigned)(g->stay[1] - p.stay[1]), (unsigned)(g->stay[2] - p.stay[2]),
                   (unsigned)(g->stay[3] - p.stay[3]), (unsigned)(g->unseen - p.unseen), g->slack_ms, g->lcd_hz, g->vi_hz, gx_citro_opt_pace ? "" : " (--gx-no-pace)");
            p = *g;
            if (a->frames) {
                const FrameHalf* h = a->frames;
                printf("3DS: retrace %u, frames longer than 17.5 / 20 / 25 / 34 ms: %u / %u / %u / %u of %u; the longest:", count, (unsigned)h->over[0], (unsigned)h->over[1], (unsigned)h->over[2], (unsigned)h->over[3], (unsigned)h->n);
                for (unsigned i = 0; i < FRAME_WORST && h->worst[i].ms > 0; i++) {
                    const FrameRec* r = &h->worst[i];
                    printf("%s %u: %.1f ms (game %.1f, waiting for GX %.1f, copy + retrace %.1f; GX thread busy %.1f, of it frame begin %.1f, textures %.1f; disc %.1f; %u textures, %u runs, %u targets new, queue anew %u, %u pictures left out; %u draws, %u vertices, %u of them converted, %u copies, %u baked, %u drawn after all)", i ? "," : "", (unsigned)r->count,
                           (double)r->ms, (double)r->logic, (double)r->wait, (double)r->copy, (double)r->gx, (double)r->begin, (double)r->texms, (double)r->disc, (unsigned)r->tex, (unsigned)r->runs, (unsigned)r->targets, (unsigned)r->drains, (unsigned)r->left,
                           (unsigned)r->draws, (unsigned)r->verts, (unsigned)r->fresh, (unsigned)r->copies, (unsigned)r->baked, (unsigned)r->redone);
                }
                printf("\n");
            }
        }
        {   /* the caches' safety net (wii_gx.c hash_step): what it found was drawn old until then */
            const WiiGxStats* w = wii_gx_stats();
            static uint64_t stale;
            if (w->tex_stale != stale) {
                printf("3DS: retrace %u, GX textures changed without a report: %llu since the start, the last ones", count, (unsigned long long)w->tex_stale);
                for (unsigned k = 0; k < 4 && k < w->tex_stale; k++)
                    printf(" 0x%08X %ux%u format %u in frame %u", (unsigned)w->stale[k].addr, w->stale[k].w, w->stale[k].h, w->stale[k].fmt, (unsigned)w->stale[k].frame);
                printf("\n");
                stale = w->tex_stale;
            }
        }
        printf("3DS: retrace %u, GX draws written directly %llu; compared with citro3d %llu, different %llu\n", count,
               (unsigned long long)g->direct_draws, (unsigned long long)g->direct_checked, (unsigned long long)g->direct_bad);
        if (g->order_lists) printf("3DS: retrace %u, GX command order (gx_order.h): %llu lists, %llu draws looked through, %llu faults\n", count,
               (unsigned long long)g->order_lists, (unsigned long long)g->order_draws, (unsigned long long)g->order_bad);
    }
    {
        static WiiGxStats p;
        const WiiGxStats* g = wii_gx_stats();
        if (big && g->vc_pool_bytes) {
            const double v = (double)(g->verts - p.verts);
            printf("3DS: retrace %u, GX vertex cache: %.1f%% of the vertices from it (%llu runs), %llu runs converted into it, %llu reported changed, "
                   "%llu compared, %llu changed without a report, pool %.2f of %.2f MB, emptied %llu times, no room %llu times\n", count,
                   v > 0 ? 100.0 * (double)(g->vc_hit_verts - p.vc_hit_verts) / v : 0.0, (unsigned long long)(g->vc_hits - p.vc_hits),
                   (unsigned long long)(g->vc_fills - p.vc_fills), (unsigned long long)(g->vc_changed - p.vc_changed),
                   (unsigned long long)(g->vc_checks - p.vc_checks), (unsigned long long)(g->vc_stale - p.vc_stale),
                   g->vc_pool_used / 1048576.0, g->vc_pool_bytes / 1048576.0, (unsigned long long)g->vc_resets, (unsigned long long)g->vc_full);
            p = *g;
        }
    }
    if (count == 60 || big) {
        /* malloc's list is walked once only: that takes long and whoever needs memory waits. Later: what sbrk has left */
        const double hf = count == 60 ? heap_free_mb() : heap_left_mb(), lf = gx_citro_active() ? gx_citro_stats()->linear_free / 1048576.0 : 0.0;
        fprintf(stderr, "heap free %.1f MB, linear free %.1f MB\n", hf, lf);
        printf("3DS: retrace %u, heap %s %.1f MB, linear free %.1f MB\n", count, count == 60 ? "free" : "never used so far", hf, lf);
        const WiiLogfileStats* l = wii_logfile_stats();
        printf("3DS: retrace %u, log: the game waited %u times, %.1f ms each, longest %.0f ms; its thread wrote %u times, %.0f ms each, longest %.0f ms; "
               "%.0f KB, %u rounds, lost %llu bytes\n", count, g_flush_n, g_flush_n ? g_flush_sum / g_flush_n : 0.0, g_flush_max,
               l->writes, l->writes ? l->sum_ms / l->writes : 0.0, l->max_ms, (double)l->bytes / 1024.0, l->rounds, (unsigned long long)l->lost);
    }
    if (big && snd_on()) {
        const WiiAudioStats* a = &wii_audio_stats;
        static WiiAudioStats was; static u64 was_t;
        const double s = secs(now - (was_t ? was_t : g_t0));
        printf("3DS: retrace %u, sound: %.1f%% of real time mixed, %.1f%% played, %u gaps, %.0f ms silence, %llu dropped since the last report; "
               "ring %.0f-%.0f ms, reserve %.0f ms, peak %u, DSP dropped frames %lu\n", count,
               (a->pushed - was.pushed) / 320.0 / s, (a->pulled - was.pulled) / 320.0 / s, (unsigned)(a->gaps - was.gaps), (a->silence - was.silence) / 32.0,
               (unsigned long long)(a->dropped - was.dropped), a->fill_min / 32.0, a->fill_max / 32.0, wii_audio_reserve / 32.0,
               (unsigned)wii_ax_stats.peak, (unsigned long)ndspGetDroppedFrames());
        was = *a; was_t = now;
        wii_audio_stats_mark();
    }
    if (g_rep_n) { if (g_log_file) wii_logfile_put(g_rep_text, g_rep_n); else fwrite(g_rep_text, 1, g_rep_n, stdout); }     /* in one piece */
}
#undef printf

static Ask g_ask;
static LightEvent g_rep_wake;
static volatile int g_rep_busy, g_rep_quit, g_rep_core = -1;     /* busy: set by the game's thread, cleared by this one */
static unsigned g_rep_missed;
static void report_main(void* u)
{
    (void)u;
    while (!g_rep_quit) {
        LightEvent_WaitTimeout(&g_rep_wake, 500 * 1000000ll);
        __sync_synchronize();
        if (g_rep_busy) { report(&g_ask); g_rep_lines = 1; __sync_synchronize(); g_rep_busy = 0; }
        const int fps = fps_update(g_rep_count, svcGetSystemTick());
        if (fps || g_rep_lines) { g_rep_lines = 0; fflush(stderr); present(); }
    }
    g_rep_quit = 2;
}
static void report_start(void)
{
    static const int cores[] = { 1, 2 };                /* 1: the system's; 2: the GX thread's, behind it */
    LightEvent_Init(&g_rep_wake, RESET_ONESHOT);
    for (int i = 0; i < 2 && g_rep_core < 0; i++)
        if (threadCreate(report_main, NULL, 32 * 1024, 0x3B, cores[i], true)) g_rep_core = cores[i];
    printf("3DS: reports: %s\n", g_rep_core == 1 ? "own thread on core 1" : g_rep_core == 2 ? "own thread on core 2" : "on the game's thread (no thread)");
}
static void report_stop(void)                           /* before the last lines on the console */
{
    if (g_rep_core < 0) return;
    g_rep_quit = 1; LightEvent_Signal(&g_rep_wake);
    for (int i = 0; i < 100 && g_rep_quit != 2; i++) svcSleepThread(5 * 1000 * 1000);
    g_rep_core = -1;
}
