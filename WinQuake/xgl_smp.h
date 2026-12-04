/* CPU preparation worker for the XGL renderer. GPL-2.0-or-later. */
#ifndef XGL_SMP_H
#define XGL_SMP_H

/* These functions belong to the main thread. Update applies cvar changes
 * at a frame boundary. Shutdown drains accepted jobs and joins the worker. */
void XGL_SMPInit(void);
void XGL_SMPUpdate(void);
void XGL_SMPShutdown(void);
int XGL_SMPActive(void);
/* Whether the worker runs beside the main thread on a processor of its own:
 * it is active and more than one processor is known to be online. A worker
 * forced on where there is one processor only takes its turn with the main
 * thread, and is given nothing that the main thread does not wait for. */
int XGL_SMPParallel(void);

/* Submit returns zero if the worker is off or the queue is full. The
 * caller then owns the job and can run it inline. An accepted function runs
 * exactly once, on the worker, with no engine, X11, or XGL calls. Keep its
 * inputs stable and its outputs private until Wait returns. */
int XGL_SMPSubmit(void (*function)(void *), void *argument);
/* Remove the most recently submitted job that the worker has not started.
 * Returns zero when none remains. The caller then owns that job and runs it
 * on its own thread, with its own scratch storage, before calling Wait. */
int XGL_SMPTake(void (**function)(void *), void **argument);
void XGL_SMPWait(void);

/* Take up the mode as the settings stand, starting or stopping the worker,
 * without saying so: for work that wants the worker before the screen has
 * first called Update, as the loading of the first map does. Update still
 * reports the mode once. */
void XGL_SMPPrepare(void);
/* Whether the caller is a thread other than the main one: the worker.
 * Code that both may run asks before it touches what is the main thread's
 * alone, such as sound. */
int XGL_SMPOnWorker(void);

/* Call function(context, index, second) once for every index below count
 * and return when all the calls have. They are made on this thread and,
 * when there is a worker, on that as well, each thread taking the next
 * index not yet taken; `second` is nonzero for those the worker makes,
 * which must keep to scratch storage of their own and make no engine, X11
 * or XGL calls. Nothing else may be waiting for the worker meanwhile. */
void XGL_SMPShare(void (*function)(void *context, int index, int second),
                  void *context, int count);

/* Background jobs waiting, running, or finished and not yet collected, at
 * the most. */
#define XGL_SMP_BACKGROUND 32

/* Background jobs need not finish in any frame. The worker runs one when no
 * job submitted with XGL_SMPSubmit is waiting, so they never hold those up
 * by more than the one in progress; Take and Wait pass them by. Submit
 * returns zero when the worker is off or as many as it has room for are
 * waiting, running or finished and not yet collected. The argument must not
 * be NULL. An accepted function runs once, on the worker, unless Stop takes
 * it back first. */
int XGL_SMPBackgroundSubmit(void (*function)(void *), void *argument);
/* The argument of a background job that has run, oldest first; NULL when
 * none is left to collect. Whatever the job wrote may be read from then on. */
void *XGL_SMPBackgroundFinished(void);
/* Take back every background job that has not started, wait for the one in
 * progress, and forget those finished and not collected. None is running
 * when this returns, nor will be until another is submitted: whatever they
 * read may then be changed. Their owner frees what they wrote. */
void XGL_SMPBackgroundStop(void);

/* One lock for whatever a background job and the main thread must not use
 * at the same time: which is the business of the two of them. It serves
 * with no worker too. Whoever holds it calls nothing else declared here: a
 * Stop would wait for a job that waits for the lock. */
void XGL_SMPLock(void);
void XGL_SMPUnlock(void);

/* The buffer switch thread, which exists while xgl_swapthread is set, on any
 * number of processors, and has nothing to do with the worker above. Switch
 * hands it one call and returns at once, or returns zero if there is no such
 * thread or it is busy: the caller then makes the call itself. Until Busy
 * returns zero or Wait returns, the function is running on that thread, and
 * the main thread must leave alone whatever the function uses. Stopping the
 * thread, by the setting or by Shutdown, waits for the call in progress. */
int XGL_SMPSwitchActive(void);
int XGL_SMPSwitch(void (*function)(void));
int XGL_SMPSwitchBusy(void);
void XGL_SMPSwitchWait(void);

#endif
