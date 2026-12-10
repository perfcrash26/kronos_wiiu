/*  Kronos thread layer for the Wii U (wut, coreinit). Wii U port.

    Each thread is created on a fixed core: Cafe OS does not move a running thread between cores, so the core is
    chosen here. The emulation runs on the main thread (core 1); helper threads go to cores 0 and 2 in turn, or to
    the core set in kronos_wiiu_thread_core[] (core + 1) before the thread starts.

    The queue, semaphore, mutex and condition calls keep the behaviour of ctrl/threads/thr-linux.c exactly,
    including YabThreadCondWait taking the mutex itself, so both builds behave the same.

    Based on the Yabause Wii U port's thr-wiiu.c. GPL-2.0-or-later, as Kronos.
*/
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <coreinit/thread.h>
#include <coreinit/mutex.h>
#include <coreinit/condition.h>
#include <coreinit/semaphore.h>
#include <coreinit/time.h>

#include "core.h"
#include "threads.h"

#define THR_STACK (512 * 1024)

struct thd_s {
   int running;
   OSThread *thd;
   void *stack;
   void *(*func)(void *);
   void *arg;
};

static struct thd_s thread_handle[YAB_NUM_THREADS];
static int next_core;

int kronos_wiiu_thread_core[YAB_NUM_THREADS];   /* core + 1; 0 = alternate between cores 0 and 2 */
int kronos_wiiu_thread_prio = 16;

static int thread_entry(int argc, const char **argv)
{
   struct thd_s *h = (struct thd_s *)argv;
   (void)argc;
   h->func(h->arg);
   return 0;
}

int YabThreadStart(unsigned int id, void *(*func)(void *), void *arg)
{
   struct thd_s *h = &thread_handle[id];
   int core;
   OSThreadAttributes attr;

   if (h->running == 1)
      return -1;
   core = kronos_wiiu_thread_core[id] - 1;
   if (core < 0 && id == YAB_THREAD_SCSP)
      core = 2;   /* sound on core 2 (design: core 0 = GX2 replay and present, core 1 = emulation) */
   if (core < 0 || core > 2) {
      core = next_core ? 2 : 0;
      next_core ^= 1;
   }
   attr = core == 0 ? OS_THREAD_ATTRIB_AFFINITY_CPU0 : core == 1 ? OS_THREAD_ATTRIB_AFFINITY_CPU1
                                                                 : OS_THREAD_ATTRIB_AFFINITY_CPU2;
   h->thd = memalign(16, sizeof(OSThread));
   h->stack = memalign(16, THR_STACK);
   if (!h->thd || !h->stack)
      return -1;
   memset(h->thd, 0, sizeof(OSThread));
   h->func = func;
   h->arg = arg;
   if (!OSCreateThread(h->thd, thread_entry, 0, (char *)h, (char *)h->stack + THR_STACK, THR_STACK,
                       kronos_wiiu_thread_prio, attr))
      return -1;
   OSSetThreadName(h->thd, "kronos");
   h->running = 1;
   OSResumeThread(h->thd);
   return 0;
}

void YabThreadWait(unsigned int id)
{
   struct thd_s *h = &thread_handle[id];
   int result;

   if (h->running != 1)
      return;
   OSJoinThread(h->thd, &result);
   free(h->thd);
   free(h->stack);
   h->running = 0;
}

void YabThreadYield(void)
{
   /* thr-linux.c does nothing here (its comment: meaningless under SCHED_OTHER). On Cafe OS threads are not
      time-sliced against equal priorities on one core, so a spin that yields must really yield. */
   OSYieldThread();
}

u32 YabThreadUSleep(unsigned int stime)
{
   OSSleepTicks(OSMicrosecondsToTicks(stime));
   return 0;
}

void YabThreadWake(unsigned int id)
{
   (void)id;   /* thr-linux.c sends SIGUSR1, which only interrupts a sleep; nothing in the libretro build sleeps on it */
}

/* event queue: a ring buffer under a mutex, as thr-linux.c */
typedef struct {
   void **buffer;
   int capacity, size, in, out;
   OSMutex mutex;
   OSCondition cond_full, cond_empty;
} queue_s;

YabEventQueue *YabThreadCreateQueue(int qsize)
{
   queue_s *q = (queue_s *)calloc(1, sizeof(queue_s));
   q->buffer = (void **)malloc(sizeof(void *) * qsize);
   q->capacity = qsize;
   OSInitMutex(&q->mutex);
   OSInitCond(&q->cond_full);
   OSInitCond(&q->cond_empty);
   return (YabEventQueue *)q;
}

void YabThreadDestoryQueue(YabEventQueue *queue_t)
{
   queue_s *q = (queue_s *)queue_t;
   OSLockMutex(&q->mutex);
   while (q->size == q->capacity)
      OSWaitCond(&q->cond_full, &q->mutex);
   OSUnlockMutex(&q->mutex);
   free(q->buffer);
   free(q);
}

void YabAddEventQueue(YabEventQueue *queue_t, void *evcode)
{
   queue_s *q = (queue_s *)queue_t;
   OSLockMutex(&q->mutex);
   while (q->size == q->capacity)
      OSWaitCond(&q->cond_full, &q->mutex);
   q->buffer[q->in] = evcode;
   ++q->size;
   q->in = (q->in + 1) % q->capacity;
   OSUnlockMutex(&q->mutex);
   OSSignalCond(&q->cond_empty);   /* wakes all waiters, as pthread_cond_broadcast */
}

void YabWaitEmptyQueue(YabEventQueue *queue_t)
{
   queue_s *q = (queue_s *)queue_t;
   OSLockMutex(&q->mutex);
   while (q->size != 0)
      OSWaitCond(&q->cond_full, &q->mutex);
   OSUnlockMutex(&q->mutex);
}

void *YabWaitEventQueue(YabEventQueue *queue_t)
{
   queue_s *q = (queue_s *)queue_t;
   void *value;
   OSLockMutex(&q->mutex);
   while (q->size == 0)
      OSWaitCond(&q->cond_empty, &q->mutex);
   value = q->buffer[q->out];
   --q->size;
   q->out = (q->out + 1) % q->capacity;
   OSUnlockMutex(&q->mutex);
   OSSignalCond(&q->cond_full);
   return value;
}

int YaGetQueueSize(YabEventQueue *queue_t)
{
   queue_s *q = (queue_s *)queue_t;
   int size;
   OSLockMutex(&q->mutex);
   size = q->size;
   OSUnlockMutex(&q->mutex);
   return size;
}

void YabSemPost(YabSem *s) { OSSignalSemaphore((OSSemaphore *)s); }
void YabSemWait(YabSem *s) { OSWaitSemaphore((OSSemaphore *)s); }
int YabSemTryWait(YabSem *s) { return OSTryWaitSemaphore((OSSemaphore *)s) > 0 ? 0 : -1; }   /* sem_trywait: 0 = taken */

YabSem *YabThreadCreateSem(int val)
{
   OSSemaphore *s = (OSSemaphore *)calloc(1, sizeof(OSSemaphore));
   OSInitSemaphore(s, val);
   return (YabSem *)s;
}

void YabThreadFreeSem(YabSem *s) { free(s); }

void YabThreadLock(YabMutex *m) { OSLockMutex((OSMutex *)m); }
void YabThreadUnLock(YabMutex *m) { OSUnlockMutex((OSMutex *)m); }

YabMutex *YabThreadCreateMutex(void)
{
   OSMutex *m = (OSMutex *)calloc(1, sizeof(OSMutex));
   OSInitMutex(m);
   return (YabMutex *)m;
}

void YabThreadFreeMutex(YabMutex *m) { free(m); }

void YabThreadCondWait(YabCond *c, YabMutex *m)
{
   if (c == NULL || m == NULL)
      return;
   OSLockMutex((OSMutex *)m);   /* as thr-linux.c: the wait takes the mutex itself */
   OSWaitCond((OSCondition *)c, (OSMutex *)m);
   OSUnlockMutex((OSMutex *)m);
}

void YabThreadCondSignal(YabCond *c)
{
   if (c != NULL)
      OSSignalCond((OSCondition *)c);
}

YabCond *YabThreadCreateCond(void)
{
   OSCondition *c = (OSCondition *)calloc(1, sizeof(OSCondition));
   OSInitCond(c);
   return (YabCond *)c;
}

void YabThreadFreeCond(YabCond *c) { free(c); }
