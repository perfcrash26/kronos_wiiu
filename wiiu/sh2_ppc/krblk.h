/*  Wii U port of Kronos: the SH-2 block cache core (SH2CORE_KRONOS_BLOCK).

    This file is part of the Wii U port of Kronos (GPL-2.0-or-later, as Kronos and Yabause). The design comes
    from the block cache of our Yabause Wii U port (yabause/src/sh2_ppc/sh2blk.c there); the rules below are
    new, because here the reference is Kronos's own interpreter and the result must be identical to it.

    WHAT THE INTERPRETER DOES (core/sh2/sh2_kronos/src/sh2int.c)

    Per CPU and per fetch area it keeps a table with one function per halfword. An entry is either the
    handler of the instruction that was there when it was first run (opcodeTable[word]: handlers are
    specialised per instruction word and never read sh->instruction), or a hook: decode (not run yet, or
    written since), decodeInt (an interrupt waits after this instruction), outOfInt (end of an interrupt
    handler), the BIOS backup-library HLE entries, SH2undecoded (no memory). Hooks fetch the word again,
    through the memory handlers, so they add the Work RAM row-change cycles and move the global row; a
    handler in the table does not. Its loop is

        target = cycles + budget; SH2HandleInterrupts;
        while (cycles < target || doNotInterrupt) { doNotInterrupt = 0; table[PC](); }

    THE BLOCK CACHE

    A block is a run of consecutive table entries of one CPU that all hold handlers (entry ==
    opcodeTable[word in memory now]), in the BIOS, Low or High Work RAM, up to and including the first
    block-end instruction (branches, rte, trapa, sleep, ldc to SR) or KRBLK_MAX_INSNS entries. Running it
    calls those handlers in order with the loop test of the interpreter between any two of them, and leaves
    as soon as PC is not the next entry. Where the entry at PC is a hook (or a handler that no longer matches
    memory), the entry itself is called, exactly as the interpreter calls it. So the sequence of calls is the
    interpreter's, as long as no entry changes under a live block.

    That is kept by the tables themselves: every write of a hook into a table goes through krblk_touch (the
    marked lines of sh2int.c, and WriteNotify of this core), which discards the blocks of that CPU that
    hold the entry (page counts make the test cheap). A handler is only ever written over a hook, which no
    live block holds. A discarded block's functions are replaced by a stop function that leaves PC alone, so
    a block that is running stops before its next entry and the loop goes on from the table. Table resets
    (SH2 init) flush everything.

    Timing is the interpreter's by construction: no budget, slice or cycle rule is changed. */

#ifndef KRBLK_H
#define KRBLK_H

#include "sh2core.h"
#include "sh2int_kronos.h"

#define SH2CORE_KRONOS_BLOCK 10
#define SH2CORE_KRONOS_BLOCK_TEST 11   /* 10, and one running block in 61 is discarded after its first entry */
#define SH2CORE_KRONOS_PPC 12          /* 10 with the blocks compiled to PowerPC code (krppc.h) */
#define SH2CORE_KRONOS_PPC_TEST 13     /* 12, and the test of 11 in generated code */
#define KRBLK_MAX_INSNS 32

#define KRBLK_END   1	/* krblk_flags: the block ends after this instruction */
#define KRBLK_DELAY 2	/* it has a delay slot */

/* fetch areas that hold blocks; the interpreter's table ids are 0 (BIOS), 1 (Low Work RAM), 6 (High Work RAM) */
#define KRBLK_AREA_NONE 0xFF
#define KRBLK_AREA_BIOS 0
#define KRBLK_AREA_LWRAM 1
#define KRBLK_AREA_HWRAM 2
#define KRBLK_PAGE_SHIFT 7	/* in table entries (halfwords): 256 bytes */

typedef struct krblk
{
   u32 pc;        /* PC of the first instruction, with its mirror bits */
   u32 idx;       /* its table index */
   u32 end;       /* table index after the last entry the block depends on (with a final delay slot) */
   u16 n;         /* instructions */
   u8 cpu;
   u8 area;       /* KRBLK_AREA_* */
   u8 dead;
   u8 nocomp;     /* the recompiler left it to the handlers */
   u16 dslot;     /* delay slot word of the last instruction when it has one */
   void *code;    /* compiled code (stage 2), NULL until compiled */
   u32 in_head;   /* recompiler: first link record that jumps to this block */
   u32 link[2][5];/* recompiler: direct branches out of this block (krppc.c LNK_*) */
   opcode_func fn[KRBLK_MAX_INSNS];
   u16 insn[KRBLK_MAX_INSNS];
   u8 loopcls;    /* krloop_class of the block, 0 not known yet */
   u8 watch;      /* kr_sched 2: 1 once its Work RAM poll pages were marked watched (busy-wait loops), or not one */
   u8 swept;      /* its slot was listed by the pool sweep (krppc_reclaim took its links back): never revived */
} krblk;

extern SH2Interface_struct SH2KronosBlock, SH2KronosBlockTest, SH2KronosPPC, SH2KronosPPCTest;
extern u8 krblk_flags[0x10000];
extern u32 krblk_stats[8];
enum { KRBLK_ST_BUILT, KRBLK_ST_DISCARDED, KRBLK_ST_TOUCH_HITS, KRBLK_ST_FLUSHES, KRBLK_ST_RUNS,
       KRBLK_ST_TABLE_CALLS, KRBLK_ST_STOPPED, KRBLK_ST_PC_MISMATCH };

/* sh2int.c: a hook was written into table entry idx of table id (cacheId) of CPU cpu */
/* 1 while one of the block cache cores runs: the interpreter alone skips krblk_touch and krblk_decoded */
extern int krblk_on;
void krblk_touch(int cpu, int id, u32 idx);
/* sh2int.c: decode() put a handler into entry idx of table id of CPU cpu */
void krblk_decoded(int cpu, int id, u32 idx);
/* Page tags: per 256-byte page of Low (KRBLK_AREA_LWRAM - 1 = 0) and High Work RAM (1). Bit KRBLK_PG_CODE_M
   (master) / KRBLK_PG_CODE_S (slave) is set once an entry of that CPU's table on the page has been anything but
   decode, and stays set. A store to a page with neither code bit leaves both tables as they are, so generated
   code may do it without SH2WriteNotify (lbzx of the tag + andi. with a mask fixed when the store is compiled).
   Watch bits (span scheduler, kr_sched 2): a page that CPU polls in a busy-wait loop (krblk_exec marks them at the loop's
   first entry) or a seed page (bench watch=); a store by the other CPU goes through C there (kr_after_write: the
   master's quantum is cut, a slave store starts a hot window). */
#define KRBLK_PG_CODE_M  0x01
#define KRBLK_PG_CODE_S  0x02
#define KRBLK_PG_WATCH_M 0x04
#define KRBLK_PG_WATCH_S 0x08
#define KRBLK_PG_CODE (KRBLK_PG_CODE_M | KRBLK_PG_CODE_S)
extern u8 krblk_codepg[2][0x1000];
/* Write-notify filter: SH2WriteNotify asks this before it calls the core's WriteNotify for both
   CPUs; 0 when that would change nothing: every halfword the notify visits is decode or outOfInt in both
   CPUs' tables (Low / High Work RAM: no code bit in the page tag; elsewhere the entries are read). One pass
   over the page tags of the range (the place for a watch-bit hook later). On by default; bench wnfilter=0. */
extern int kr_wn_filter;
int krblk_notify_needed(u32 start, u32 length);
/* for the recompiler: the block pool (and its size in bytes when bytes is not NULL), discarding a block */
krblk *krblk_pool_base(u32 *bytes);
void krblk_discard(krblk *b);
/* for the tests: the block a lookup of pc on that CPU finds now, NULL when it would build one */
krblk *krblk_at(SH2_struct *sh, u32 pc);
/* every block goes (and the code area is emptied): state loads, a full pool or code area, measurement replays */
void krblk_flush_all(void);
/* F5, bench f5=0|1 (default 1): a discarded compiled block is taken back as it was (no compile) when a lookup finds it
   again with the same words and nothing else changed (krblk.c blk_revive). krblk_revived counts them, krblk_revive_miss the
   lookups that found its old block but other words. */
extern int krblk_revive;
extern u32 krblk_revived[2], krblk_revive_miss;	/* revived: per CPU */
/* for the tests: pool slots in use (index 0 never) */
u32 krblk_pool_used(void);

/* What sh2int.c lends this core (defined at its end): its tables and hooks, all static there */
typedef struct
{
   opcode_func *(*code)[9];	/* cacheCode[cpu][id] */
   const u8 *id;		/* cacheId[(PC >> 20) & 0xFFF] */
   const int *mask;		/* cacheMask[id] */
   opcode_func decode;
   opcode_func out_of_int;
   void (*notify_interrupt)(SH2_struct *context);
} krblk_interp_view;
extern const krblk_interp_view krblk_interp;
int SH2KronosInterpreterInit(void);
void SH2KronosInterpreterDeInit(void);
void SH2KronosInterpreterReset(SH2_struct *context);
void FASTCALL SH2KronosInterpreterExecSave(SH2_struct *context, u32 cycles, sh2regs_struct *oldRegs);
void FASTCALL SH2KronosInterpreterTestExec(SH2_struct *context, u32 cycles);
void FASTCALL SH2KronosInterpreterAddCycles(SH2_struct *context, u32 value);
void SH2KronosUpdateInterruptReturnHandling(SH2_struct *context);
void SH2KronosIOnFrame(SH2_struct *context);
void SH2InfiniteLoop(SH2_struct *sh);
void SH2HandleInterrupts(SH2_struct *context);

#endif
