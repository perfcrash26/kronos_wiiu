/*  Wii U port of Kronos: block hotness, the per-block entry counts of the SH-2 block cache (krblk.c) and its
    recompiler (krppc.c). The hotness input a tier-2 compiler reads; for now a measurement (bench hot=1).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later).

    CONTRACT

    Switch    krhot_on (bench hot=1, default 0). Set it before the first block is built (the bench sets it before the
              game loads); a change while blocks are live needs krblk_flush_all. With krhot_on 0 nothing below runs:
              generated code is word for word what it is without this file. The C block loop and the table
              calls (cores 10/11, and blocks the recompiler leaves to their handlers) test it once per run, beside
              the other measurement tests; KR_MEASURE=0 builds make it the constant 0.
    Counting  Recompiler (cores 12/13): a block compiled while krhot_on is 1 starts with a counter of its own (4
              PowerPC instructions: lis, lwz, addi, stw on r11/r12, before anything else of the block), so every
              entry of its code counts, from the dispatcher or through a linked jump. The counter is
              krhot_cnt[slot], slot = the block's pool index (krblk_pool_base). Block cache without code (cores
              10/11, exact): the dispatcher calls krhot_note per block run, with the instructions that ran, and
              krhot_note_table per table call (hooks); krhot also keeps the edges out of blocks that end in a jump
              through a register (jmp jsr braf bsrf rts rte) or that an interrupt left.
    Owner     The emulation thread, only. krhot_bind (krppc_compile) gives a slot to a newly compiled block and
              first folds the slot's previous block into the per-PC totals; krhot_fold_all (krblk_flush_all, and
              before a report) folds every slot. A block's counter is stable once it is discarded (no code leads
              into it any more), so a late fold loses nothing.
    Totals    Per (PC & ~1) | CPU: entries; n, the instruction count of the block last compiled there; insn =
              entries x (n + ds), ds 1 when the last instruction has a delay slot: an upper bound for tier 1
              (a run that leaves mid-block is not taken off); x, the exact
              instructions (cores 10/11 only, else 0). Up to KRHOT_MAX_PCS PCs; more are counted in krhot_lost.
    Read      krhot_entries(b): entries of live block b since it was compiled (what a tier-2 promoter tests);
              krhot_get(cpu, pc): the totals. krhot_top(...): the hottest PCs by insn (by x when exact counts exist).
    Window    krhot_begin() zeroes the totals and the live counters (the bench calls it at profstart);
              krhot_report() prints the HOT summary lines; krhot_dump() writes every PC (and the edges) to a file.
*/
#ifndef KRHOT_H
#define KRHOT_H

#include <stdint.h>
#include <stdio.h>
#include "krblk.h"

#define KRHOT_MAX_PCS (1u << 16)

typedef struct
{
   uint32_t key;      /* (pc & ~1) | cpu; 0xFFFFFFFF: empty */
   uint16_t n;        /* instructions of the block (its last compile / run) */
   uint8_t area;      /* KRBLK_AREA_* */
   uint8_t ds;        /* 1: its last instruction has a delay slot (run inside that instruction: one more instruction) */
   uint64_t entries;
   uint64_t x;        /* exact instructions run (cores 10/11) */
   uint16_t insn[KRBLK_MAX_INSNS + 1];   /* its words (+ the delay slot of the last), for the function analysis */
} krhot_pc;

#if KR_MEASURE
extern int krhot_on;
#else
#define krhot_on 0   /* KR_MEASURE=0 (wiiu/kronos.mk, the release player): never on, its tests drop out */
#endif
/* the live counter of each pool slot (generated code adds to it); NULL until the first krhot_bind */
extern uint32_t *krhot_cnt;
extern uint32_t krhot_lost;

/* recompiler: block b got slot `slot`; returns the address of its counter (NULL: no counter, krhot off) */
uint32_t *krhot_bind(uint32_t slot, const krblk *b);
void krhot_fold_all(void);
/* cores 10/11, the dispatcher: block b ran `ran` of its instructions (exact); a table call ran at pc */
void krhot_note(SH2_struct *sh, const krblk *b, int ran);
void krhot_note_table(SH2_struct *sh, uint32_t pc);

uint32_t krhot_entries(const krblk *b);
/* the totals of all PCs: entries and instructions (the report's weights: x where exact, else entries x n) */
uint64_t krhot_total(uint64_t *entries);
const krhot_pc *krhot_get(int cpu, uint32_t pc);
/* the k hottest PCs (by x if any exact counts were taken, else by insn) into out; returns how many */
int krhot_top(const krhot_pc **out, int k);

void krhot_begin(void);
void krhot_report(const char *label, unsigned frames, void (*line)(const char *));
void krhot_dump(FILE *f, const char *label, unsigned frames);

#endif
