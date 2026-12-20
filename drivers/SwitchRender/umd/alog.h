/*
 * Log lines that never make the caller wait for the disk.
 * SPDX-License-Identifier: MIT
 *
 * Measured 2026-12-20 on the Switch: while another program read the SD card at full
 * speed, writing one log line took 8.3 s. It was a thread of the frame path in dwm.exe,
 * so the desktop stood still. Lines now go into memory and a thread pool callback
 * writes them. When the memory is full, lines are dropped and counted.
 *
 * The same file is in swrumd (drivers/SwitchRender/umd) and in NVK (nvkmd/swgpu).
 */
#ifndef SWR_ALOG_H
#define SWR_ALOG_H

#include <windows.h>
#include <stdio.h>
#include <string.h>

#define ALOG_SIZE (128u * 1024u)

struct alog {
   SRWLOCK lock;
   void (*write)(const char *data, DWORD size);   /* called by one thread at a time */
   BOOL busy;                                     /* a callback is queued or running */
   unsigned cur, len, dropped;
   char (*buf)[ALOG_SIZE];                        /* two, apart so they take no room in the DLL */
};

/* Takes the pending lines; the lock is held. */
static unsigned alog_take(struct alog *a, char **p)
{
   unsigned n = a->len;
   *p = a->buf[a->cur];
   a->cur ^= 1;
   a->len = 0;
   if (a->dropped && n) {
      /* alog_put keeps 64 bytes free for this */
      int k = snprintf(*p + n, 64, "(%u log lines dropped)\r\n", a->dropped);
      if (k > 0 && k < 64) n += (unsigned)k;
      a->dropped = 0;
   }
   return n;
}

static VOID CALLBACK alog_cb(PTP_CALLBACK_INSTANCE instance, PVOID param)
{
   struct alog *a = (struct alog *)param;
   CallbackMayRunLong(instance);
   for (;;) {
      char *p;
      unsigned n;
      AcquireSRWLockExclusive(&a->lock);
      n = alog_take(a, &p);
      if (n == 0) a->busy = FALSE;
      ReleaseSRWLockExclusive(&a->lock);
      if (n == 0) return;
      a->write(p, n);
   }
}

static void alog_put(struct alog *a, const char *line, unsigned n)
{
   BOOL start = FALSE;
   AcquireSRWLockExclusive(&a->lock);
   if (a->len + n + 64 > ALOG_SIZE) {
      a->dropped++;
   } else {
      memcpy(a->buf[a->cur] + a->len, line, n);
      a->len += n;
   }
   if (!a->busy) a->busy = start = TRUE;
   ReleaseSRWLockExclusive(&a->lock);
   if (start) {
      TP_CALLBACK_ENVIRON env;
      HMODULE mod = NULL;
      InitializeThreadpoolEnvironment(&env);
      /* the DLL stays loaded until the callback has returned */
      if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCSTR)(ULONG_PTR)alog_cb, &mod))
         SetThreadpoolCallbackLibrary(&env, mod);
      if (!TrySubmitThreadpoolCallback(alog_cb, a, &env)) {
         AcquireSRWLockExclusive(&a->lock);
         a->busy = FALSE;                         /* the next line tries again */
         ReleaseSRWLockExclusive(&a->lock);
      }
      DestroyThreadpoolEnvironment(&env);
   }
}

/* Before a crash report: waits until everything is written, at most ms. */
static inline void alog_wait(struct alog *a, unsigned ms)
{
   ULONGLONG end = GetTickCount64() + ms;
   for (;;) {
      BOOL busy = TRUE;
      if (TryAcquireSRWLockExclusive(&a->lock)) {
         busy = a->busy;
         ReleaseSRWLockExclusive(&a->lock);
      }
      if (!busy || GetTickCount64() >= end) return;
      Sleep(5);
   }
}

/* In DLL_PROCESS_DETACH: the other threads are gone, so write what is left here. */
static inline void alog_exit(struct alog *a)
{
   char *p;
   unsigned n;
   if (!TryAcquireSRWLockExclusive(&a->lock)) return;
   n = alog_take(a, &p);
   a->busy = TRUE;
   ReleaseSRWLockExclusive(&a->lock);
   if (n) a->write(p, n);
}

#endif
