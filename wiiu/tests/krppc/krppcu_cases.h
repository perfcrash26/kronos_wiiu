/* krppcu case registry (README.md): one line a case, in run order. A case is a function krppcu_<id>(struct krppcu_res *,
 * uint32_t seed) in a case_*.c / case_*.cpp file (the build takes every one).
 * KRPPC_CASE(id, area, seed, flags) */
/* U0 (case_u0.c): the harness */
KRPPC_CASE(U0x, harness, 1, 0)
/* U0r (case_u0r.c): the scratch-register checker (test builds) */
KRPPC_CASE(U0r, reg_check, 1, 0)
/* U1 / U10 (case_u1.c): every instruction word, generated code vs the interpreter's handler */
KRPPC_CASE(U1a, ops, 1, 0)
KRPPC_CASE(U1b, ops_edge, 101, 0)
KRPPC_CASE(U1c, delay_slot, 201, 0)
KRPPC_CASE(U1d, illegal, 301, 0)
KRPPC_CASE(U1e, slot_illegal, 401, 0)
KRPPC_CASE(U1f, slot_bus_clear, 601, 0)
KRPPC_CASE(U10, mac, 501, 0)
/* U2 (case_u2.cpp): the upstream per-opcode tests, interpreter then krppc */
KRPPC_CASE(U2i, upstream_interp, 1, 0)
KRPPC_CASE(U2j, upstream_krppc, 1, 0)
/* H4 (case_fuzz.c, krppcu_gen.c): random multi-block programs, JIT against the interpreter */
KRPPC_CASE(H4a, fuzz_blocks, 1001, 0)
KRPPC_CASE(H4b, fuzz_dispatch, 2001, 0)
/* C0.6 (case_fuzz.c): any-register programs, T pairs, pressure runs */
KRPPC_CASE(H4c, fuzz_anyreg_blocks, 2101, 0)
KRPPC_CASE(H4d, fuzz_anyreg_dispatch, 2201, 0)
KRPPC_CASE(H4e, fuzz_pressure, 2301, 0)
/* the other modes (core 11 / 13 stop path, mac by handlers, each measurement hook on); x86 only */
#ifndef __wut__
KRPPC_CASE(H4f, fuzz_modes, 2351, 0)
#endif
/* F2 (case_f2.c): before the block register cache and the block budget check: state kept across the things that end it */
KRPPC_CASE(F2a, fallback_live, 2701, 0)
KRPPC_CASE(F2b, frt_midblock, 2711, 0)
KRPPC_CASE(F2c, budget_rows, 2721, 0)
KRPPC_CASE(F2d, cr_logic, 2731, 0)
KRPPC_CASE(F2e, count_loops, 2741, 0)
/* F3 (case_f3.c): before a jump cache and a return stack: returns, recursion, register jumps, targets that change */
KRPPC_CASE(F3a, returns, 2801, 0)
KRPPC_CASE(F3b, recursion, 2811, 0)
KRPPC_CASE(F3c, register_jumps, 2821, 0)
KRPPC_CASE(F3d, target_changed, 2831, 0)
KRPPC_CASE(F3e, jump_loop_irq, 2841, 0)
KRPPC_CASE(F3f, target_outside, 2851, 0)
/* the jump cache (case_f3jc.c): its lookup, entry by entry; it is used */
KRPPC_CASE(F3g, jump_cache_lookup, 2861, 0)
KRPPC_CASE(F3h, jump_cache_used, 2871, 0)
/* F4L (case_f4l.c): closed form of poll loops; first the measurement of the turns it could skip */
KRPPC_CASE(F4La, turn_count, 2951, 0)
/* then the closed form against the interpreter at f4l=0 (today) and f4l=1 (once F4L exists; a closed form must be taken) */
KRPPC_CASE(F4Lb, poll_shapes, 2952, 0)
KRPPC_CASE(F4Lc, poll_timer, 2953, 0)
KRPPC_CASE(F4Ld, poll_outside, 2954, 0)
KRPPC_CASE(F4Le, poll_refused, 2955, 0)
KRPPC_CASE(F4Lf, poll_replays, 2956, 0)
/* F4 (case_f4.c): before inline on-chip and cache-through reads: every register, devices, DMA during reads, the cache on */
KRPPC_CASE(F4a, onchip_loads, 2901, 0)
KRPPC_CASE(F4b, onchip_stores, 2911, 0)
KRPPC_CASE(F4c, device_loads, 2921, 0)
KRPPC_CASE(F4d, dma_polls, 2931, 0)
#ifndef __wut__	/* 32 MB of tags */
KRPPC_CASE(F4e, cache_on, 2941, 0)
#endif
/* F5 (case_f5.c): before blocks are kept across changes: DMA into code, every store form, many discards, the filter */
KRPPC_CASE(F5a, dma_code, 3601, 0)
KRPPC_CASE(F5b, store_forms, 3611, 0)
KRPPC_CASE(F5c, chain_changed, 3621, 0)
KRPPC_CASE(F5d, notify_filter, 3631, 0)
KRPPC_CASE(F5e, queued_discard, 3641, 0)
/* F5w (case_f5w.c): the F5 measurement (krwhy.h): the class of each compile, alone and through the dispatcher */
KRPPC_CASE(F5w, why_compiled, 3651, 0)
/* F5r (case_f5r.c): F5, discarded compiled blocks taken back without a compile (krblk_revive): hooks, changed words, links,
   flushes, sweeps, two CPUs; F5 on and off */
KRPPC_CASE(F5r, revive, 3661, 0)
/* H14: interrupt timing (case_h14.c; H14a: case_fuzz.c) */
KRPPC_CASE(H14a, irq_fuzz, 2401, 0)
KRPPC_CASE(H14b, irq_sources, 2501, 0)
/* H6: the lockstep harness on generated programs (case_h6.c; on game states: wiiu/tools/krppc-lockstep.sh) */
KRPPC_CASE(H6a, lockstep, 2601, 0)
/* H16: playback of recorded device traffic (krppcu_play.c, wiiu/measure/krplay.h) */
KRPPC_CASE(P2a, play_interp, 2701, 0)
KRPPC_CASE(P2b, play_jit, 2701, 0)
/* P3 (case_p3.c): logs of own programs on the emulator's real devices (play/), replayed */
KRPPC_CASE(P3a, play_vdp1, 2801, 0)
KRPPC_CASE(P3b, play_vdp2, 2802, 0)
KRPPC_CASE(P3c, play_scsp, 2803, 0)
KRPPC_CASE(P3d, play_scu_irq, 2804, 0)
KRPPC_CASE(P3e, play_scu_dsp, 2805, 0)
KRPPC_CASE(P3f, play_smpc, 2806, 0)
KRPPC_CASE(P3g, play_cd, 2807, 0)
/* U3 (case_u3.c): blocks: ends and length, page boundaries, bt / bf, entries in a block's middle, two entries */
KRPPC_CASE(U3a, block_ends, 3001, 0)
KRPPC_CASE(U3b, page_bounds, 3101, 0)
KRPPC_CASE(U3c, bt_bf, 3201, 0)
KRPPC_CASE(U3d, mid_block, 3301, 0)
KRPPC_CASE(U3e, two_entries, 3401, 0)
/* U4 (case_u4.c): timing: block cycles, the budget at every offset, interrupts at block boundaries, Work RAM rows */
KRPPC_CASE(U4a, block_cycles, 4001, 0)
KRPPC_CASE(U4b, budget_offsets, 4101, 0)
KRPPC_CASE(U4c, irq_boundaries, 4201, 0)
KRPPC_CASE(U4d, wram_rows, 4301, 0)
/* H9 (case_h9.c): the pair as a system: master + slave, interrupts at every offset, FRT, a save state mid-run */
KRPPC_CASE(H9a, two_cpus, 9001, 0)
KRPPC_CASE(H9b, irq_offsets, 9101, 0)
KRPPC_CASE(H9c, frt, 9201, 0)
KRPPC_CASE(H9d, state_load, 9301, 0)
KRPPC_CASE(H9e, state_load_in_handler, 9401, 0)
/* U5 (case_u5.c): memory, every region x size x path, generated code vs the interpreter */
KRPPC_CASE(U5a, mem_paths, 701, 0)
KRPPC_CASE(U5b, mem_bus_flag, 711, 0)
KRPPC_CASE(U5c, mac_stop, 717, 0)
/* U6 (case_u6.c): self-modifying code, dispatcher-level runs vs the interpreter */
KRPPC_CASE(U6a, smc_self, 721, 0)
KRPPC_CASE(U6b, smc_other_cpu, 731, 0)
KRPPC_CASE(U6c, smc_dma, 741, 0)
KRPPC_CASE(U6d, smc_cross_page, 751, 0)
KRPPC_CASE(U6e, smc_linked, 761, 0)
/* U7 (case_u7.c): exits, links, lookups, flushes */
KRPPC_CASE(U7a, exit_kinds, 771, 0)
KRPPC_CASE(U7b, link_unlink, 781, 0)
KRPPC_CASE(U7c, lookup_mirrors, 791, 0)
KRPPC_CASE(U7d, code_area_full, 801, 0)
KRPPC_CASE(U7e, pool_full, 811, 0)
KRPPC_CASE(U7f, flush_linked, 821, 0)
/* U8 (case_u8.c): every PowerPC form krppc emits against binutils (as + objdump) */
KRPPC_CASE(U8, encodings, 831, 0)
/* D1 (case_dsp.c): the SCU DSP's fast run (scudsp=1) against its plain run: random programs, the idle loop */
KRPPC_CASE(D1a, scu_dsp_fast, 1401, 0)
KRPPC_CASE(D1b, scu_dsp_idle, 1402, 0)
KRPPC_CASE(D1c, scu_dsp_job, 1403, 0)
/* S2 (case_scsp.c): B9b-2, the sound frame beside a frame with SOUND_REQ unmasked (scsppos): its exact parts against
   Kronos's order, its requests against their contract, a real sound thread */
KRPPC_CASE(S2a, scsp_pos_exact, 1501, 0)
KRPPC_CASE(S2b, scsp_pos_first_writes, 1502, 0)
KRPPC_CASE(S2c, scsp_pos_limits, 1503, 0)
KRPPC_CASE(S2d, scsp_pos_due, 1504, 0)
KRPPC_CASE(S2e, scsp_pos_frame_start, 1505, 0)
KRPPC_CASE(S2f, scsp_pos_thread, 1506, 0)
/* H13 (case_h13.c): the codegen golden, every emitted image hashed against h13_golden.h */
KRPPC_CASE(H13, codegen_golden, 1301, 0)
