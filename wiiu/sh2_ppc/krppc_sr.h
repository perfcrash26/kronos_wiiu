/*  Wii U port of Kronos: the status register in generated code of the SH-2 to PowerPC recompiler. Every read and
    write of SR by the emitters, T above all, goes through these helpers (wiiu/tools/krppc-lint.sh fails the build of
    the unit tests otherwise), so that where T lives can change here alone.

    SR is in the context; the helpers load it into X9 (X10 where X9 is taken) and the register mirrors (krppc.c) drop
    the load when the register still holds it. load_t() only places that load: call it where the first T access of an
    instruction should read SR, and the get_t / ins_t / set_t after it cost no load of their own.

    Part of krppc_int.h. This file is part of the Wii U port of Kronos (GPL-2.0-or-later).
*/

#ifndef KRPPC_SR_H
#define KRPPC_SR_H

/* SR: T bit 0, S bit 1, I bits 4-7, Q bit 8, M bit 9 */
#define SR_T 0x001
#define SR_S 0x002
#define SR_Q 0x100
#define SR_M 0x200

static INLINE void load_t(void)
{
   const int sr = get_x(X9, OFF_SR);
   rput(sr);
}

/* r = T; r stays held */
static INLINE int get_t(int r)
{
   const int sr = get_x(X9, OFF_SR);
   rget(r);
   ppc_rlwinm(r, sr, 0, 31, 31);
   rput(sr);
   return r;
}

/* bit 0 or 31 of v (PowerPC numbering) = T; v stays held */
static INLINE void ins_t(int v, int bit)
{
   const int sr = get_x(X9, OFF_SR);
   ppc_rlwimi(v, sr, 31 - bit, bit, bit);
   rput(sr);
}

/* cr0 EQ: T == 0 */
static INLINE void test_t(void)
{
   const int sr = get_x(X9, OFF_SR), z = rget(X0);
   ppc_andi(z, sr, SR_T);
   rput2(z, sr);
}

/* T = h (0 or 1); gives h back */
static INLINE void set_t(int h)
{
   const int sr = get_x(X9, OFF_SR);
   ppc_rlwimi(sr, h, 0, 31, 31);
   rput(h);
   put_x(sr, OFF_SR);
}

static INLINE void set_t_const(int t)
{
   const int sr = get_x(X9, OFF_SR);
   if (t)
      ppc_ori(sr, sr, SR_T);
   else
      ppc_rlwinm(sr, sr, 0, 0, 30);
   put_x(sr, OFF_SR);
}

/* r = Q, r = M; r stays held */
static INLINE int get_q(int r)
{
   const int sr = get_x(X9, OFF_SR);
   rget(r);
   ppc_rlwinm(r, sr, 24, 31, 31);
   rput(sr);
   return r;
}

static INLINE int get_m(int r)
{
   const int sr = get_x(X9, OFF_SR);
   rget(r);
   ppc_rlwinm(r, sr, 23, 31, 31);
   rput(sr);
   return r;
}

/* Q = q, M = m (-1: as it is), T = t (each 0 or 1); gives them back */
static INLINE void set_qmt(int q, int m, int t)
{
   const int sr = get_x(X9, OFF_SR);
   ppc_rlwimi(sr, q, 8, 23, 23);
   if (m >= 0)
      ppc_rlwimi(sr, m, 9, 22, 22);
   ppc_rlwimi(sr, t, 0, 31, 31);
   rput2(q, t);
   if (m >= 0)
      rput(m);
   put_x(sr, OFF_SR);
}

/* M = Q = T = 0 */
static INLINE void clear_qmt(void)
{
   const int sr = get_x(X9, OFF_SR), z = rget(X0);
   ppc_li(z, ~(SR_M | SR_Q | SR_T));
   ppc_and(sr, sr, z);
   rput(z);
   put_x(sr, OFF_SR);
}

/* S for test_s: load_s loads SR into r (held: the caller gives it back), T in it is not valid */
static INLINE int load_s(int r)
{
   return get_x(r, OFF_SR);
}

/* cr0 EQ: S == 0 */
static INLINE void test_s(int sr)
{
   const int z = rget(X0);
   ppc_andi(z, sr, SR_S);
   rput(z);
}

/* r = the whole register, T included (stc SR); r stays held */
static INLINE int get_sr(int r)
{
   return get_x(r, OFF_SR);
}

#endif
