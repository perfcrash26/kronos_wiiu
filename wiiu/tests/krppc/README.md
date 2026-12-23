| player screens (a player change) | `wiiu/tests/player/player-ui-test.sh` (its README) |
# krppcu: unit tests of krppc (the SH-2 to PowerPC recompiler)

x86: generated code runs in the PowerPC simulator (`wiiu/sh2_ppc/krppc_sim.c`); the reference is Kronos's
interpreter (its per-word handlers).

## Run

```
wiiu/tools/krppc-unit.sh                  # Docker (image kronos-wiiu): sync, build, run the default cases
CTX=<context> wiiu/tools/krppc-unit.sh U1a,U2i,U2j -s 1    # some cases, one seed
wiiu/tools/krppc-unit.sh rm               # remove the container
make -C wiiu/tests/krppc                  # inside the image: -> wiiu/build/krppc/krppc_unit
wiiu/build/krppc/krppc_unit [ids] [-a] [-c] [-s seeds] [-x scale]   # exit status = failed cases
```

`-s` seeds per case (default 3), `-x` trials multiplier, `-a` also the `KRPPCU_SLOW` cases, `-c` the console profile
(below). A list runs in its order. The first build makes the x86 core archive (a few minutes); after a core header
change: `make -C wiiu/tests/krppc core-clean`.
`KRPPCU_PATCH=<file>` applies a patch in the container only (planted faults). `KRPPCU_BIN=krppc_unit_nolink`: the same
cases with linking off (`krppc_link` wrapped to a no-op, as `-DKRPPC_LINK=0`; no second core build).
`KRPPCU_TIMEOUT=<s>` kills a hung runner.

Planted faults (H10): `wiiu/tools/krppc-mutate.sh [patch ...]`: the suite must pass on both runners, then each
`mutations/*.patch` is applied in the container and every case its header names (`# krppc-mutation: <fault> |
expect: <cases> [| bin: <runner>]`) must fail, crash or time out. Patches are test assets: never applied to the tree.
A fault may be written before the code it plants into (`mutations/pending/<name>.txt`: the header, the change in words);
it becomes a `.patch` in the commit of that code (F4L's, f4l1-f4l7).

F4L key (`krppcu.h`): `-k f4l=0|1` runs only that half of F4Lb-F4Lf, F5r poll / ftcsr and of `-g` (default both), and sets
`krppc_poll_loops` for every other case. F5 key: `-k f5=0|1` sets `krblk_revive` for every case and `-g` (default 1, as
the core; `-f5` = `-k f5=1`); F5w, F5r and H13 set it themselves (`-k f4l=0`: F5 alone; `-k f4l=0 -k f5=0`: neither). SCU DSP key:
`-k scudsp=0|1` sets `kr_scu_dsp` (the fast run, ScuDspExecFast) for every case and `-g` (default 1, as the core); D1a-D1c
run both interpreters themselves whatever the key. Without F4L's code
(`krppc_poll_loops`, `krppc_poll_closed`, `krppc_poll_limited`: weak references until it exists) only f4l=0 runs (note
`f4l1=no_F4L_yet`; `-k f4l=1` skips with "no F4L yet"). With it, an f4l=1 run that takes no closed form fails, so the cases
cannot pass on a closed form that never runs; f4l=0 must take none.

Everything: `wiiu/tools/krppc-all.sh <kronos_bench_host>`: unit suite on both runners, coverage (H15), planted faults
(H10), codegen golden (H13), whole-game hashes (H11), lockstep on game states (H6), the player's screens on x86
(`wiiu/tests/player`); one `KRPPC-ALL <harness> result=pass|fail|missing ...` line each and a summary line; exit
status 0 only when all pass.

Gates of a recompiler change (all on the same commit; krppc-all.sh covers the first five rows at the default keys):

| Gate | Command |
|---|---|
| unit, linked and unlinked, every F4L / F5 / scudsp key | `krppc-unit.sh run [-k f5=0] [-k f4l=0] [-k scudsp=0]`, the same with `KRPPCU_BIN=krppc_unit_nolink` |
| coverage, 0 unreached (H15) | `krppc-coverage.sh` |
| planted faults, all caught (H10) | `KRPPCU_MUT_FAST=1 krppc-mutate.sh` |
| codegen golden, word for word, 4 key sets (H13) | `KRCG_KEYS=<keys> KRCG_GOLD=<h13_games*.txt> krppc-codegen-golden.sh <bench>` |
| whole-game hashes 24/24 (H11), lockstep (H6) | `krppc-all.sh <bench> battery lockstep` |
| console profile | `krppc-unit.sh run -c [-k f5=0]` |
| release: unit and no measurement symbols | `krppc-unit.sh release`; `nm` of the release runner, core and player: no `krwhy`, `krprof`, `krledger` |
| Wii U runner builds | `krppc-unit.sh wiiu` |
| game logs replay `same` (H16) | `krppc_unit -g <log> -b <ROM> [-k f5=0]`, both runners |
| x86 speed | kronos_bench ms per frame, old and new commit back to back on one host |
| player screens (a player change) | `wiiu/tests/player/player-ui-test.sh` (its README) |
| renderer x86 tests (a renderer or present change) | `wiiu/tests/gxr/gxr-test.sh` (its README) |

Coverage (H15): `wiiu/tools/krppc-coverage.sh`: every line of krppc*.c and krblk*.c the suite never executes needs a line
with its reason in `coverage-waivers.txt`; a new emitter path without a test fails.

Lockstep (H6): `wiiu/tools/krppc-lockstep.sh <kronos_bench_host>`: 4 saved states x links off / on; stops at the first
block that leaves another state than the interpreter and prints both states and its words.

Playback (H16): `wiiu/measure/krplay.h` records everything that reaches the two SH-2s from outside (each device access, Work RAM
written by DMA, interrupts, changed CPU fields) into a log: kronos_bench `play=w:<file>`, or a buffer. `krppcu_play()` runs a
log on either core with no emulator: every access must be the log's next one at the same cycle, every slice must end in the same
state, both Work RAMs are hashed every 4096 slices. A failure names the slice, the access and both sides of the first difference.
Limits: no cache emulation, no code run from a device page, no state load while recording. Logs of games hold game data: never
committed (`.gitignore` refuses `*.krpl` but for `play/p_*`, reports and ROMs).

A game's log (local only, x86, not a case): `krppc_unit -g <log> -b <512 KB ROM> [-r <report>]` replays it on the interpreter and on
the recompiler with the jump cache on and off (each at f4l=0 and, with F4L, f4l=1: a run without a closed form is noted, f4l=1_no_closed_form, not a DIFF),
one `KRGAME core= f4l= closed_forms= skipped_turns= skipped_cycles= result=same|DIFF ...` line each (`krppc_unit_nolink`: unlinked). A DIFF
on all of them is the recorder's or the player's fault, one on the recompiler alone is the recompiler's. `-r`: what the
interpreter's run read, per frame: registers by CPU and size, and each poll loop with its words (`krppcu_game.c`, at the top).
With `krppc_unit_nolink` also `<report>.turns`: the turns of short loops (1-4 blocks, 16 instructions) on the recompiler without
links and jump cache (every entry through the dispatcher), and how many a closed form could skip (F4L, `krppcu_turns.h`; checked by
F4La). `KRT_DEBUG=<n>`: the first n runs that ended on nothing foreseeable, on stderr.

Own programs (P3, `krppcu_progs.c`): SH-2 programs written with the suite's assembler run once on the emulator's real devices
(`kronos_bench prog=<image> play=w:<file>`, x86); their logs are checked in (`play/*.krpl`, 16-53 KB each) and linked into the
runner. `wiiu/tools/krppc-play-record.sh <kronos_bench_host> [name ..]` records them again: after a change of a program, of the log
format or of `krplay_fields`. It uses a ROM of zeros and a disc of counters, takes three recordings (cores 12, 10, 12) that must be
the same bytes, and runs the cases. A log says "no BIOS": a program that reads the ROM or runs in it is refused by the recorder and
the player. Every case checks first that its log starts from its image and nothing else, and holds the accesses, marks, interrupts
and DMA writes the program is for. Writes to the port at `0x25000000` (`krprog.h`) are marks, the start and the end of the log, and
SCU interrupts no device raises.

Codegen golden (H13): case H13 hashes the PowerPC words (and the tags, kinds and profile meta) of the stubs, every SH-2
word alone and in each delay slot, and fixed fuzzer programs, against `h13_golden.h`; it names the first differing unit.
`KRPPCU_H13_DUMP=<file>` writes every image as text (diff two runs), `KRPPCU_H13_WRITE=<file>` a new golden: only after a
reviewed change of the emitted code (the variables go to the runner: `krppc-unit.sh sh 'KRPPCU_H13_DUMP=... wiiu/build/krppc/krppc_unit H13'`).
The blocks of three game states: `wiiu/tools/krppc-codegen-golden.sh <kronos_bench_host>` against `h13_games.txt`.

Scratch registers: the emitters take r0 and r3-r12 by name (`wiiu/sh2_ppc/krppc_reg.h`). The x86 core here is built with
`KRPPC_REGCHECK=1`: every emitted word is decoded and must name only registers that are taken; taking one twice, giving
back one that is free, one still held at the end of an instruction or across a call of C are errors. A case in which the
checker reports one fails (`regcheck violations=<n> first=..`); U0r tests the checker. A bench host built with
`wiiu/build-core.sh x86 GX2=1 KRPPC_REGCHECK=1` prints its totals at exit.

Source rules: the build starts with `wiiu/tools/krppc-lint.sh`: generated code reads and writes SR (T above all) only through
`wiiu/sh2_ppc/krppc_sr.h`; its exceptions are listed, with the reason, in the script.

Release configuration: `wiiu/tools/krppc-unit.sh release [args]` builds the suite with KR_MEASURE=0 (the measurement hooks of
`wiiu/sh2_ppc/krppc_meas.h` empty, no register checker) in a tree of its own and runs H13: the same golden, so the hooks and
the checker change no word. U7a, H4f, H6a, P2a, P2b, P3a-g and the meas_ parts of H13 need the measurement and are skipped there.

Every dispatcher-level run also audits the jump cache after each slice (`kl_jc_audit`): an entry is clear or leads to the
code of the live block of its PC on that CPU.

Whole-game hashes (H11): `wiiu/tools/krppc-hash-battery.sh <kronos_bench_host>` (24 runs, cores 10 / 12 / 12 hot).

Console (H7): `wiiu/tools/krppc-unit.sh wiiu` builds `krppcu.wuhb` (the platform=wiiu core in the container's own
tree, then `make wiiu`): the same cases, generated code run natively in the codegen area on the codegen core, against
the interpreter on the same CPU. Logging never blocks the test thread: `out()` copies the line into a ring (mutex held
for the copy only); an sd thread on core 0 writes `sd:/wiiu/krppcu/results.txt` (the primary log; fflush + fsync per
batch, closed and reopened after each case result, heartbeat, stall or crash line: a power-off keeps them) and the
OS console; a udp thread on the app core sends UDP port 4405 (`[krppcu +s.ms #n]`; a failed send reopens the socket).
Lines from the sd thread:

| Line | When |
|---|---|
| `krppcu: alive case= s= progress=i/n at=<position> udp_sent= udp_err= udp_drop= reopen= errno= sd_drop= sd_lag= udp_lag=` | every 10 s of a case |
| `krppcu: stall case= s= last_progress=<position> n=<krppcu_progress> idle=<s> ...` | the test thread unmoved 30 s (counter and position), again every 30 s |
| `krppcu: stall thread=udp\|sd ...` | a log thread stuck 30 s (sd: reported by the udp thread, UDP only) |
| `krppcu: CRASH type=dsi\|isi\|program thread= srr0= lr= dar= dsisr= ins= at=` | an exception: the thread is parked; in the test thread the run ends with a failed summary |

No per-case time limit: a stuck test thread cannot be abandoned (it alone writes and runs the code area; the next case
would share its half-updated block tables and Work RAM). Console run 2 stopped after U1c's first `cov` line with every
thread silent: the test thread then held the one log mutex across OSConsoleWrite and the SD write, and the log thread
needed it for each send and heartbeat (the same build in Cemu: 4 runs, no stall). Cemu segfaults on a guest DSI instead of
calling the callback: the CRASH path can be checked on the console only.
Skipped there: U8 (binutils). Not in its order: U0r, H13, H4f, F4e (x86 only). U5a checks values and cycles only (the path taken is counted by the simulator, x86 only).

| sd:/wiiu/krppcu/ | effect |
|---|---|
| `cases.txt` | case ids (commas, spaces or lines, `#` comments): only these, in this order |
| `opts.txt` | `cases=` (cases.txt wins), `seeds=` / `scale=` (all cases at those sizes, profile off), `profile=0\|1`, `selftest=stall\|crash` (the watchdog / crash lines, before the cases), `f5=0\|1`, `f4l=0\|1`, `scudsp=0\|1` (as x86 `-k`) |

Console profile (default there; x86 `-c` runs the same sizes in the simulator): F2d first (the condition-register
instructions on the CPU itself), the cases no console has run yet (F2-F5, H4c-e, H14, H6a, P2), then U1c, U6b-e, U7 and the
registry order. Cut by `seeds` / `div` (trials = `krppcu_n(base)` = base x scale / div) to about 10 minutes in all. A cut
keeps the enumerated part whole on one seed and thins only the random repeats inside it. Between the runs inside a
case only the table entries a run can have written go back to decode (`krppcu_core_init`): a whole
`Init()` writes 42 MB, 0.25 s on the console, twice a run; on x86 `-c` compares every entry of every table after each.

| Case | Cut | What still runs |
|---|---|---|
| F2d, F2a / F2b | 1 seed, div 1 / 3 | 3000 sequences; every fallback word in 4 states; 8 programs x 28 cycle counts, the 3 clocks in turn |
| F2c / F2e | 1 seed, div 4 / 10 | 100 blocks at every budget; 40 loops |
| F3a / F3b | 1 seed, div 6 / 1 | every kind of return alone twice, 6 mixed; 4 shapes x 40 depths |
| F3c, F3e / F3d | 1 seed, div 6 / 3 | 5 jumps x High / Low x one / two CPUs, 4 sources x 4 shapes; 8 writers x jmp / jsr x one / two CPUs |
| F4a, F4c / F4b | 1 seed, div 3 / 5 | every on-chip address and size (4 / 1 states), every SCU register and area |
| F4d | 1 seed, div 10 | 12 poll loops |
| F4La | 1 seed | 11 hand-made event lists |
| F4Lb / F4Lc / F4Ld / F4Le / F4Lf | 1 seed, div 4 / 4 / 3 / 2 / 1 | 60 loop shapes; 60 FTCSR polls; 6 outside effects x 10; 8 refusals x 10 with twins; 4 own logs, P3's |
| F5a / F5b | 1 seed, div 5 / 10 | 3 devices x routine / own block x 6; 8 store forms x 5 |
| F5c / F5d / F5e | 1 seed, div 1 / 15 / 3 | 4 pools x 4 ways; 240 ranges; 4 runs |
| F5w | 1 seed | the classifier, two loops |
| F5r | 1 seed | 10 scenarios, F5 on and off (poll, ftcsr: at f4l=0 and 1 too) |
| H4c-e, H14a | 1 seed | 1500 programs each |
| H14b / H6a | 1 seed, div 12 / 10 | 12 interrupt sources x 6 shapes; 15 programs |
| P2a, P2b | 1 seed, div 2 | 4 logs of 240 slices, two of them with cuts |
| P3a-g | 1 seed | the same: one log each |
| U3b, U3c, U3e, U4a, U4c, U4d, H9a-c | 1 seed | half of the programs |
| U1a / U1b | 1 seed, div 2 / 4 | every decoded word, 2 random / 1 edge state |
| U1c, U1e, U1f | 1 seed | every slot word in all nine branches, once |
| U1d | 1 seed | every undecoded word, 2 states |
| U10 | 1 seed, div 10 | all 512 mac words, 30 states |
| U3a | 1 seed, div 4 | the 65536-word flag table; 150 shapes, 75 long programs |
| U3d | 1 seed, div 4 | 200 calls into a block's middle |
| U4b | 1 seed | every budget of 700 blocks |
| H9d / H9e | 1 seed, div 5 | 40 loads each (both load variants / all inside a handler) |
| U5b | 1 seed, div 3 | 8 loops, flag cleared and plain alternating |
| U5c | 1 seed | every form, once |
| U6a / U6b-d / U6e | 1 seed, div 6 / 3 / 4 | every scenario (writer x target x size x High / Low): 1 / 2 / 2 runs |
| D1a / D1b / D1c | 1 seed, div 3 / 1 / 4 | 2000 programs; every idle-loop shape; 10 jobs |
| S2a / S2b / S2c / S2d / S2e / S2f | 1 seed, div 4 / 4 / 2 / 1 / 1 / 2 | 15 / 15 / 2 trials of 4 frames; every step; every decision; 60 frames with a real thread |
| U7b / U7c, U7d, U7f / U7e | 1 seed, div 1 / 2 / 4 | 16 rings; every area x one / two CPUs; 6 rings; each pool mode once |

## Output

```
KRPPCU case=U1a area=ops seed=1 n=<trials> fails=<n> first=<repro> result=pass|fail|skip ms=.. note=..
krppcu: cov case=U1a kind=add words=256 native=256 fallback=0 fails=0
KRPPCU summary build=.. cases=.. pass=.. fail=.. skip=.. result=pass|fail
```

`first` names the word, its kind, the trial and the first differing field as `field=<jit>:<interp>` (or
`mem=<address>:<jit>:<interp>`, `rows=`). Pass = n > 0 and no failure.

## Cases

| Case | Covers | Method |
|---|---|---|
| U0x | `krppcu_exec_blocks` on both cores: a count loop, call / return, store, `bra .`, budgets 1-200 cycles | contexts + memory equal |
| U0r | the scratch-register checker | planted misuse reported, correct use not; for 31 instruction forms exactly the registers they name |
| U1a | every decoded word (one-instruction block; branches with a nop slot) | random states, 4 trials x seeds |
| U1b | the same | edge states: 0, 1, -1, 0x7FFFFFFF, 0x80000000, 16/8-bit edges, MACH at the mac saturation edges |
| U1c | every word allowed in a delay slot, in bra, bsr, bt/s, bf/s, jmp, jsr, braf, bsrf, rts | one trial per branch x seeds |
| U1d | undecoded words | both equal, and the exception frame: R15 - 8, PC + 2 and SR pushed, PC from VBR + 16, 1 cycle |
| U1e | block-end words in a delay slot | krppc must leave the branch to its handler (no slot-illegal exception in Kronos) |
| U1f | memory words in a delay slot (all nine branches) with the bus flag clear at entry | regression: the slot's dry run hid the fetch's bus-flag test |
| U10 | mac.l / mac.w, all 512 words (folds in `krppc_selftest.c`, which stays for the console) | 300 trials x seeds |
| U2i | upstream gtests (`yabause/src/port/linux/test`, 231 tests) on the interpreter | upstream expectations |
| U2j | the same tests on krppc (one-instruction blocks) | same outcome and registers + cycles as U2i |
| H4a | random multi-block programs (`krppcu_gen.c`): loops, calls, every branch kind, T across blocks, loads / stores in High and Low Work RAM, mac, div, GBR / VBR, trapa, undecoded words, literals; code in High / Low Work RAM or BIOS, any mirror | `krppcu_exec_blocks` to the end, both cores; on a fail: lockstep trace (first differing block), shrink to a minimal program, print it (hex + disassembly) |
| H4b | the same programs | the dispatcher (`SH2Core->Exec` against `SH2KronosInterpreterExec`), 1-6 slices, tables cold or warm, master or slave; compared after every slice |
| H4c | any-register programs (knob `anyreg`): any of R0-R15 a destination of ALU ops and loads, addresses masked into the data windows; T producer / consumer pairs with a C call, a block end, a fallback, SR moves or trapa / rte between; fallbacks mid-block (addv, subv, cmp/str, tas, `#imm,@(R0,GBR)`, ldc SR); GBR rebased; short pressure runs | as H4a; notes count destinations per register, T pairs and pressure runs |
| H4d | H4c programs, a quarter of them with an interrupt handler and IRLs between slices | as H4b |
| H4e | pressure mode: long loop-free programs mostly of pressure runs (all free GPRs in a chain, GBR, MACH, MACL, PR live in one straight run, fallbacks, masked accesses and an R15 write inside) | blocks then the dispatcher |
| H4f | H4c / H4d programs in the other modes of the recompiler: the stop path (cores 11 and 13 discard a running block now and then), mac by its handlers, every measurement hook on (x86 only) | as H4a / H4b; the discards counted |
| U3a | block ends and length | `krblk_flags` against the manual (65536 words); the block built at a PC (pool): first end, 32-word limit, cut before a hook, end and slot; long straight programs |
| U3b | 256-byte pages and the 4 KB boundary (High, Low, BIOS) | branch as a page's last word (slot on the next page), slot as the last word, block across, branch as a first word; nine branch kinds |
| U3c | bt / bf | taken / fall-through, d = +127 and -128, T from the same block, the block before, or the state |
| U3d | a call into the middle of a compiled block | both blocks live after the run, state equal |
| U3e | one piece of code from two entries | two call sites, two mirrors (rebuilt: PC_MISMATCH), a loop entered in its middle |
| U4a | a block's cycles | one block (generated straight code + an end of each kind), unlimited budget |
| U4b | the budget at every cycle of a block | target = start + 1 .. block + 1, a block (and what `doNotInterrupt` lets run on) and the dispatcher |
| U4c | interrupts at block boundaries | 16 short slices, IRL raised after half of them (handler saves what the pieces write) |
| U4d | Work RAM rows | accesses on both sides of a High (1 KB) / Low (2 KB) row boundary, slot fetches between |
| H9a | master + slave on shared Work RAM | `MSH2` / `SSH2` in turn, input-capture writes to SINIT / MINIT (ICI interrupts), contexts + on-chip + memory per slice |
| H9b | an IRL interrupt after every budget 1-160 | then a long slice |
| H9c | FRT | FTCSR / FRC / OCRA / TCR accesses in code, OCIA due within a few accesses (interrupt mid-block), overflow; on-chip registers and FRC counters compared |
| H9d | a save state loaded mid-run | P1 on the JIT, `SH2SaveState` image of P2 (same addresses) loaded with the frontends' steps (notify both Work RAMs + `krblk_flush_all`, or the notify alone), against the interpreter after a fresh start |
| H9e | H9d with P1 inside its interrupt handler at the load, an IRL after it | against a load into a CPU in no handler: `SH2Reset` (in `SH2LoadState`) drops the interrupt-return address, its hook and the call depth |
| H14a | interrupt timing: H4c programs whose code raises interrupts from inside blocks through the test device (IRL by a store or a load, NMI; in delay slots, before instructions that set doNotInterrupt, before sleep, in the handler) and IRLs between slices | the handler logs the stacked PC and SR with the cycle count; the logs of both runs are compared entry by entry, then as H4b |
| H14b | every interrupt source of the SH-2 core (IRL store / load, NMI, the other CPU, FRT OCIA / OVI / input capture, WDT, DMAC, DIVU, ldc SR unmasking, TIER write) x six program shapes (linked ring, count loop, long code, sleep, call, delay slot) | slices are `SH2Exec` (FRT, WDT, DMAC run at the slice ends); logs, contexts, memory (`kl_diff`) |
| H6a | the lockstep harness (`wiiu/measure/krlock.h`; on game states: `wiiu/tools/krppc-lockstep.sh`): H14a-like programs, core 12 writes its state at every dispatcher entry, core 10 (the handlers) compares at the same slice, cycle and PC; links on and off | every record equal; one flipped bit in a record is reported at that record |
| P2a / P2b | playback (H16, above): a program for both CPUs on the test device (loads and stores of every size, DMA into data and into running code, IRL raised by stores for either CPU, the input capture), interrupts (also while a DMA holds the CPU off the bus), NMI and DMA between slices, half of the logs with slices cut by watched stores; recorded on core 12 and on the interpreter | the two logs are the same bytes; the log replayed on the interpreter (a), on core 12 with the jump cache on and off (b) |
| P3a | own program p_vdp1 (above): every VDP1 register in every size, VRAM, both pixel sizes of the frame buffer, a list drawn at once and one at the frame change | the log holds the accesses (by address and size), marks, interrupts, DMA bytes; replayed on the interpreter and on core 12 with the jump cache on and off |
| P3b | p_vdp2: every register, the four VRAM banks, colour RAM in its three modes, in the picture and the V-blank, the slave on the same RAMs (both held off the bus) | as P3a |
| P3c | p_scsp: sound RAM, slots, common and DSP registers, a 68000 program, sound requests by the SH-2 and by timer A | as P3a |
| P3d | p_scuirq: all 30 SCU vectors, by the devices where the core has one (13) and by the port; several waiting, the mask lowered in steps; the slave's two auto vectors, in sleep | as P3a |
| P3e | p_scudsp: a DSP program loaded through its ports, its DMA both ways, its end by interrupt and by polling | as P3a |
| P3f | p_smpc: all 15 commands of the core, INTBACK with continue and break, the ports, the slave started and stopped, the clock changed (NMI) | as P3a |
| P3g | p_cd: 23 CD block commands, the data port by words, longs and SCU DMA, its interrupt; the backup RAM cartridge (CS1), CS0 | as P3a |
| F2a | a fallback in the middle of a block with everything live: each of 1808 fallback words after a straight run that fills registers and T, the results used after it | one block; whole context, memory, rows |
| F2b | the free-running timer read several times in a block, after loads, row changes and stalls | every value and the cycle of every access logged and compared |
| F2c | the budget at every distance from a block's end, blocks whose cycles depend on the open rows | each target cycle, both rows at entry |
| F2d | condition-register logic, mcrf, mtcrf, mfcr, compares into every field, bc on any bit (what F2 will emit) | generated code against a model of the manual (on x86 this checks the simulator, on the console the CPU); encodings in U8 |
| F2e | dt loops next to the closed form krppc runs at once: lengths, nops, bodies with no or two dt, counters 0 and 1, bf and bf/s, the budget anywhere | dispatcher-level |
| F3a | returns that do not match their call: PR loaded, the stack changed, rts in a handler, PR of the caller's caller | dispatcher-level |
| F3b | recursion 1 to 40 deep (bsr, jsr, two routines, two call sites) | dispatcher-level |
| F3c | jmp / jsr / braf / bsrf through tables: backward, into a block's middle, through other mirrors of the PC, one or two CPUs | dispatcher-level; mirror targets counted |
| F3d | the target of a register jump changed by a store, an alias store, a DMA write, another thread, a flush, a full code area, a state load | dispatcher-level; each way counted |
| F3e | tight loops of register jumps take interrupts (between slices, FRT, WDT, raised in the slot) | stacked PC and cycle logged |
| F3f | static branches whose target is in no RAM or ROM (not taken), from the first words of each area | dispatcher-level |
| F3g | the jump cache's lookup, entry by entry: five jumps x CPU x slot (sets doNotInterrupt or not) x budget (used up, one left, wide) x entry (valid, cleared, another target of the slot, another mirror, the other CPU's) | hit, miss (`KRPPC_REC_JUMP`, PC and flag stored) or budget exit as expected; context |
| F3h | call / return / tail-call loops with the cache on and off | dispatcher-level; dispatcher entries counted |
| F4a / F4b | every on-chip address 0xFFFFFE00-FFF x 8 / 16 / 32 bits (aligned or not) x addressing forms, loads (two in a block) and stores (read back): stalls of the divide unit, the timer moved on, flags cleared by reads, interrupts raised, DMA started | one block; whole context, memory |
| F4c | loads of SCU registers, VDP1 / VDP2 / sound / colour RAM, BIOS, both Work RAMs, cached and cache-through, two in a block | one block; context, memory, the SCU's own state |
| F4d | loops that poll on-chip registers (CHCR, TCR, DAR, FRC, FTCSR) while the CPU's DMA runs, both CPUs | slices are `SH2Exec` |
| F4e | the cache emulation on (CCR: on, off, purge, ways; address array; associative purge; cached and cache-through accesses to the same lines): no block may be compiled; and off, CCR a plain register (x86 only: 32 MB of tags) | dispatcher-level; compiled blocks counted |
| F4La | the F4L turn count (`krppcu_turns.c`) on hand-made event lists with known answers: runs to the slice's end, left on a timer flag, a value changed in the slice, interrupts of the timer and of another source, two blocks, a store, a device read, a loop too long, cycles that change at the first turn and later | the counts of each loop |
| F4Lb | the closed form of poll loops (F4L) on the games' loop shapes and variants: mov.b/w/l, @Rm / @(disp,GBR) / @(R0,Rm), tst / tst # / cmp/eq # / cmp/eq / cmp/pz / and #, bt / bf / bt/s / bf/s, counter none / body / slot, High / Low Work RAM cached and cache-through, random rows and bus flag, budgets 1-64 one by one and random, the word changed between slices; f4l=1: every shape takes a closed form | dispatcher-level; f4l=0 and 1 |
| F4Lc | FTCSR polls: compare match A / B and overflow 0-40 ticks on, interrupt on / off (its cycle in the device log), counter clear, clocks 8 / 32 / 128, three read forms, bt / bt/s / bf; f4l=1: closed forms, some cut by the timer (`krppc_poll_limited`) | slices are `SH2Exec` |
| F4Ld | a polled word changed only from outside the slice: the other CPU, the store log redone between pieces (`kr_wl_redo`, into the code page too), DMA writes, the on-chip DMA at slice ends, interrupts at a slice's start, a slice cut by `kr_cut` (test device `KL_DEV_CUT`); f4l=1: each takes closed forms | dispatcher-level |
| F4Le | loops F4L must leave: a store, a device read, an SR write, a second read of a moving word, an uneven counter, a call, a poll of a device (its only read), a store in the delay slot; f4l=1: none takes a closed form, each twin without the offending word does | dispatcher-level |
| F4Lf | a log of both CPUs polling, recorded here on both cores at each key (the same bytes) and replayed; P3's logs replayed at each key; f4l=1: the own log takes closed forms | H16 playback |
| F5a | code copied by the on-chip DMA (both channels, 1 / 2 / 4 / 16-byte units) and the SCU DMA, started by the program: a routine, or the block that starts it; part of the copy at the store, the rest at slice ends | slices are `SH2Exec` (and `ScuExec`) |
| F5b | every store form into code: the running block before and after the store, its delay slot, across a page, all mirrors, both CPUs | dispatcher-level |
| F5c | 1300 linked blocks changed at once by another thread (its queue holds 1024), the code area full at any compile, flushes, a pool of 700 blocks with reuse / eviction on and off | dispatcher-level; overflow, flushes counted |
| F5d | the write-notify filter: after a filtered notify of any range in any address area the unfiltered one must find nothing | both CPUs' tables |
| F5e | a linked block discarded by another thread: its pool slot is not free until the queue is emptied | `krppc_reclaim`, `krppc_drain` between slices |
| F5w | the F5 measurement (krwhy.h, bench why=): hand-made compiles, discards and flushes get their class, the window counts; through the dispatcher a CPU store, a DMA write and the three interpreter hooks each give compiles of their own class | `krwhy_*`, the krblk_pool.c hooks |
| F5r | F5, a discarded compiled block taken back without a compile (bench f5=1): interrupts and hooks in revived blocks, one changed half-word or byte, or a changed delay slot (never revived), links into blocks discarded since, flushes (nothing revived after one), pool sweeps (a swept slot never revived), both CPUs, F4L poll loops (Work RAM and FTCSR with the timer limit) revived with their closed forms (f4l=1: >= 10 closed forms; f4l=0: none); each with F5 on (revive counts reached: it cannot pass without reviving) and off (nothing revived) | dispatcher-level; after every slice the jump cache, the tables and every link record and jump word audited |
| U5a | memory: 17 regions (Work RAM High / Low and mirrors, BIOS, on-chip, cache arrays and mirrors, unmapped, SMPC, SCU, VDP2 RAM / CRAM / registers, a test device) x 8 / 16 / 32 bits x load / store x misalignment, bus flag, rows, page tags | value, bus flag, cycles, rows, device side equal; the path taken (inline, Low Work RAM stub, C) checked per region (`cov` lines) |
| U5b | memory accesses in a loop with the bus flag cleared by a device read | dispatcher-level (`krppcu_loop.h`) |
| U5c | mac.l / mac.w whose first or second read raises an interrupt (the running block is discarded), the other read inline, by the Low Work RAM stub or in C; in a block, at its end, in a delay slot | dispatcher-level; stacked cycle logged |
| U6a-e | self-modifying code: the master writes (same block, same page, next page; 8 / 16 / 32; High / Low), the slave writes, a DMA write in C, between slices, from another thread; blocks crossing a page, a delay slot on the next page; a link target written | dispatcher-level; blocks discarded (and unlinked) |
| U7a | every exit (`krprof.h` KRX_*: test, link, link with dni, htest, pchg, dead, delay fetch / run, rts tail, dyn, last handler) | the exit cause and the whole context |
| U7b-f | a ring of blocks over every static branch kind: blocks discarded (b), lookups through mirrors (c), the code area full (d), the pool full: 24 / 64 blocks, reuse and eviction on / off (e), flushes while linked (f) | dispatcher-level; the scenario counted (links, unlinks, flushes, pc_mismatch) |
| U8 | every PowerPC form krppc emits (1879 encodings: operands at their edges, b / bc displacements to their reach, li32, lis_addr, jmp_abs, bc_fwd + patch) | `powerpc-eabi-as` makes the same word; `powerpc-eabi-objdump` prints the expected text / displacement |
| D1a | the SCU DSP fast run (scu.c ScuDspExecFast, scudsp=1, the default): 6000 random programs and states (every instruction class, DMA on / off, delayed jumps, CT increments, flags), 1-4 calls each | DSP state, SCU registers, the bus and its access log against ScuDspExec |
| D1b | its idle loop in closed form (NOP / JMP self / NOP from each phase, any count) and near misses (other words, DMA pending, X > 0xFD) | as D1a, and the closed form taken where it applies; ns per idle call, plain vs fast (note; monotonic clock) |
| D1c | a game-like job (bit work, multiply-accumulate, DMA in / out, outer loop in MD, then idle) in calls of 55 counts | state after every job; ns per count of each run (note; on the console: the sizing of scudsp=1) |
| S2a | B9b-2 (scsppos, wiiu/core/scsp_pos.c): a model sound frame (68000 writes, copies, SOUND_REQs per step) beside a model CPU frame (sound RAM reads / writes, MCIRE, MCIPD reads, another register), the sound thread simulated fast / slow / mixed; scsppos=3 too | every read value, sound RAM, the registers and each request's deciline against the contract (Kronos's order, requests at kr_sp_due); no register but MCIRE logged; note: requests moved against Kronos (mean / largest decilines) |
| S2b | as S2a, the 68000 also writing granules for the first time that the SH-2 reads early | a frame that differs from the contract has counted a miss; such frames occur |
| S2c | the limits: write log full, early-read list full, request queue full | exact where the contract applies; the extra requests counted and the held ones in order |
| S2d | kr_sp_due / kr_sp_smax, NTSC and PAL, every step | due = the first deciline whose last due step reaches it |
| S2e | the frame start: mode x deferrable x carry x cycles x scspsync | overlap, positional requests and the log on exactly where they should be; off after the frame end |
| S2f | S2a with a real sound thread (YabThreadStart; on the console another core) | as S2a (the order of step count and request stamps across cores) |
| H13 | the emitted code itself: stubs, 65536 words alone, 65536 in nine delay slots, 900 programs; the profiler, hotness and ledger hooks on too | hashes per unit against `h13_golden.h` (x86 only) |

H4, U3, U4 and H9 build programs with `krppcu_gen.c`: generated (`krg_generate`, knobs in `krppcu_gen.h`)
or hand-made (`krg_begin` / `krg_word` / `krg_ref` / `krg_finish`), every word tagged with its group so a failing
program shrinks group by group. Registers: R0-R7 data, R8 / R9 High / Low bases, R10 GBR, R11 / R12 pointers, R13 / R14
loop counters, R15 stack. With knob `anyreg` (H4c-e) no register is reserved: addresses are masked into the data
windows (`stc GBR,Rt; extu.b; shll2; add`), GBR stays a window centre, R15 is written only in main code and the stack
is rebuilt right after, loop counters are two random registers of R1-R14 (busy for the program), the interrupt handler
saves R0-R14 (details in `krppcu_gen.h`). Every case varies the bus flag, the open rows, the page tags and the mirrors at entry and
compares per-run cycles (never running totals). `KRPPCU_H4_SEED=<n>` offsets the H4 program seeds (parallel soaks),
`KRPPCU_H4_SHOW=<prog_seed>` prints one program.

H9 runs on the thin bus: no SCU, VDP, SCSP or CD block, no on-chip DMA / WDT (they run in `SH2Exec`, not
`SH2Core->Exec`: H14b, F3e, F4d and F5a run them, F5a the SCU DMA too), and `YabLoadStateStream` needs all of them: H9d loads the CPU part (`SH2LoadState`)
and the Work RAM images itself. Not run: a load without the notify (the flush alone, or neither, as
`YabLoadStateStream` by itself does): the interpreter's table keeps the old program's handlers for the new words, and
such a run may never end.

Every U1 trial: state from `krppcu_state` (address registers pointed into the data windows: High Work RAM, Low Work
RAM, their mirrors, BIOS, 1 in 8 unaligned; bus flag; open rows; page tags; interrupt-return tracking; a budget that
often ends right after the block), generated code on one copy, the handlers on another, whole `SH2_struct` compared
(but `instruction`), data windows and both open rows compared; every 256 words the rest of Work RAM is hashed (stray
stores). U5b-U7: `krppcu_loop.h`: `kl_diff` runs one or two CPUs (slices interleaved, a hook between
slices) through `SH2Core->Exec` twice: the interpreter (`SH2KronosInterpreter`, no write filter) and krppc
(core 12), and compares contexts, Work RAM, rows and the test device (`0x21000000`: latch, DMA writes, a
bus-flag-clearing read). F4 and F5 reach the on-chip DMA, the WDT, the cache, SCU registers and DMA and
the VDP1 / sound RAM reads (the SCU's and the RAMs' memory allocated by the case). The devices that need the
emulator's init (renderer, 68000, CD) are reached through recorded logs: P3 runs SCU interrupts by vector, the SCU DSP, VDP1 /
VDP2 registers and RAMs, the SCSP, the SMPC commands, the CD block and CS1 once on the emulator, the suite replays what they
answered. The devices themselves are not run or tested here. Not reached: CD commands that write or copy sectors, read files or
drive an MPEG card, the cartridges other than the backup RAM, SMPC SETTIME (the core has none). U2 uses
`gtest_shim/`) (TEST_F, EXPECT_EQ): no googletest in the image; the upstream files build unchanged.

## Layout

| File | Role |
|---|---|
| `krppcu_cases.h` | registry: one `KRPPC_CASE(id, area, seed, flags)` line a case |
| `case_*.c`, `case_*.cpp` | cases (`krppcu_<id>(struct krppcu_res *, uint32_t seed)`); the build takes every one |
| `krppcu_run.c` | runner, result lines, summary, the console profile; all output through `krppcu_sink` |
| `krppcu_env.c` | the thin bus (contexts, RAM, memory map, pool: no emulator boot), test blocks, runs, compares |
| `krppcu_words.c` | word facts: kind, block end, delay slot, address registers, random states |
| `krppcu_gen.c`, `krppcu_gen.h` | program generator / builder, loader, starting states, runs, compares, shrinking, listings |
| `krppcu_x86.c` | x86 main (sink = stdout) |
| `krppcu_wiiu.c` | Wii U main (H7): a test thread on the codegen core, sink = a ring drained by an sd thread (heartbeat, watchdog, crashes) and a udp thread, 30 s hold, the Wii U Menu |
| `krppcu_loop.c/h` | dispatcher-level runs against the interpreter, a small SH-2 assembler, the test device |
| `krppcu_play.c/h` | the player of `krplay` logs, P2a and P2b; `krppcu_record` (F4Lf) |
| `krppcu_progs.c/h`, `case_p3.c` | the own programs, what their logs must hold; the P3 cases |
| `krppcu_logs.c`, `play/` | their logs, linked in as data |
| `krppcu_game.c` | `-g`: a game's log from a file, the report of its reads and poll loops (x86 only) |
| `krppcu_turns.c/h`, `case_f4l.c` | the F4L turn count; F4La-F4Lf |
| `h13_golden.h`, `h13_games*.txt` | the H13 reference hashes (fuzzer and sweeps; game states per key set: `krppc-codegen-golden.sh`) |
| `krppcu_nolink.c` | `krppc_unit_nolink`: `krppc_link` a no-op |
| `coverage-waivers.txt` | lines of the recompiler the suite does not reach, each with its reason |
| `mutations/` | planted faults for `krppc-mutate.sh` |
| `gtest_shim/` | the googletest subset the upstream tests use |

Generated code runs only through `krppc_run` (the simulator on x86, the code itself on the Wii U), so a console
runner needs a main with another sink. `krppcu_exec_blocks(core, ctx, n)` runs n blocks from a state on the JIT or the
interpreter (for a fuzzer or a lockstep trace compare).

## Adding a case

Write `case_<x>.c` with `void krppcu_<id>(struct krppcu_res *r, uint32_t seed)` and add one `KRPPC_CASE` line. Count
items in `r->n`, call `krppcu_fail(r, ...)` per failure (the first is kept as `first=`), add `krppcu_note`. Each case
starts from `krppcu_env_reset` (tables decode, pool and code area flushed, RAM zero).
