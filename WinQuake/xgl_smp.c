/* CPU preparation worker for the XGL renderer. GPL-2.0-or-later. */
#include <pthread.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "quakedef.h"
#include "xgl_render.h"
#include "xgl_profile.h"
#include "xgl_audio.h"
#include "xgl_smp.h"

/* Large enough for every job the renderer prepares in one frame. */
#define XGL_SMP_QUEUE_SIZE 32

typedef struct {
    void (*function)(void *);
    void *argument;
    int profile;
} xgl_smp_job_t;

static cvar_t xgl_smp = {"xgl_smp", "-1", true, false, 0, NULL};
static int xgl_smp_registered, xgl_smp_initialized, xgl_smp_active;
/* The mode the worker was last started or stopped for, and the mode last
 * reported: the first map may load, and want the worker, before the screen
 * reports anything. */
static int xgl_smp_applied_mode, xgl_smp_reported_mode, xgl_smp_start_error;
static long xgl_smp_online;
static pthread_t xgl_smp_worker;
/* The thread that called Init: written before any worker exists, and only
 * read afterwards. */
static pthread_t xgl_smp_main;
static int xgl_smp_main_known;

/* The mutex protects the queue, the in-flight flag, and the stop request.
 * The worker releases it during computation. The main thread owns the
 * configuration, worker handle, and engine console. */
static pthread_mutex_t xgl_smp_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t xgl_smp_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t xgl_smp_idle = PTHREAD_COND_INITIALIZER;
static xgl_smp_job_t xgl_smp_queue[XGL_SMP_QUEUE_SIZE];
static int xgl_smp_head, xgl_smp_count, xgl_smp_running, xgl_smp_stop;
static unsigned long xgl_smp_profiled_jobs;
static double xgl_smp_profiled_seconds;
/* The background jobs, under the same mutex: those waiting, whether one is
 * running, and the arguments of those that have run, until collected. */
static pthread_cond_t xgl_smp_background_idle = PTHREAD_COND_INITIALIZER;
static xgl_smp_job_t xgl_smp_background[XGL_SMP_BACKGROUND];
static void *xgl_smp_finished[XGL_SMP_BACKGROUND];
static int xgl_smp_background_head, xgl_smp_background_count, xgl_smp_background_running;
static int xgl_smp_finished_head, xgl_smp_finished_count;
static unsigned long xgl_smp_background_jobs;
static double xgl_smp_background_seconds;
/* XGL_SMPLock: its users' own, and nothing to do with the queues. */
static pthread_mutex_t xgl_smp_users = PTHREAD_MUTEX_INITIALIZER;
/* The work XGL_SMPShare is handing out. */
static struct {
    void (*function)(void *, int, int);
    void *context;
    int count, next;
} xgl_smp_share;

/* The buffer switch thread. The switch does not return until the display's
 * next retrace; on a thread of its own, the main thread computes meanwhile.
 * It sleeps while it waits, so one processor is enough. The main thread
 * owns everything here but the three variables the mutex protects. */
static cvar_t xgl_swapthread = {"xgl_swapthread", "1", true, false, 0, NULL};
static pthread_t xgl_switch_thread;
static pthread_mutex_t xgl_switch_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t xgl_switch_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t xgl_switch_done = PTHREAD_COND_INITIALIZER;
static void (*xgl_switch_function)(void);
static int xgl_switch_busy, xgl_switch_stop;
static int xgl_switch_active, xgl_switch_applied, xgl_switch_reported, xgl_switch_error;

static void *xgl_switch_main(void *unused)
{
    void (*function)(void);
    (void)unused;
    pthread_mutex_lock(&xgl_switch_mutex);
    for (;;) {
        while (!xgl_switch_function && !xgl_switch_stop)
            pthread_cond_wait(&xgl_switch_work, &xgl_switch_mutex);
        function = xgl_switch_function;
        if (!function) break;
        xgl_switch_function = NULL;
        pthread_mutex_unlock(&xgl_switch_mutex);
        function();
        pthread_mutex_lock(&xgl_switch_mutex);
        xgl_switch_busy = 0;
        pthread_cond_signal(&xgl_switch_done);
    }
    pthread_mutex_unlock(&xgl_switch_mutex);
    return NULL;
}

int XGL_SMPSwitchActive(void)
{
    return xgl_switch_active;
}

int XGL_SMPSwitch(void (*function)(void))
{
    if (!xgl_switch_active || !function) return 0;
    pthread_mutex_lock(&xgl_switch_mutex);
    if (xgl_switch_busy) {
        pthread_mutex_unlock(&xgl_switch_mutex);
        return 0;
    }
    xgl_switch_busy = 1;
    xgl_switch_function = function;
    pthread_cond_signal(&xgl_switch_work);
    pthread_mutex_unlock(&xgl_switch_mutex);
    return 1;
}

int XGL_SMPSwitchBusy(void)
{
    int busy;
    if (!xgl_switch_active) return 0;
    pthread_mutex_lock(&xgl_switch_mutex);
    busy = xgl_switch_busy;
    pthread_mutex_unlock(&xgl_switch_mutex);
    return busy;
}

void XGL_SMPSwitchWait(void)
{
    if (!xgl_switch_active) return;
    pthread_mutex_lock(&xgl_switch_mutex);
    while (xgl_switch_busy) pthread_cond_wait(&xgl_switch_done, &xgl_switch_mutex);
    pthread_mutex_unlock(&xgl_switch_mutex);
}

static void xgl_switch_stop_thread(void)
{
    /* The call in progress, if any, is finished first. */
    pthread_mutex_lock(&xgl_switch_mutex);
    xgl_switch_stop = 1;
    pthread_cond_signal(&xgl_switch_work);
    pthread_mutex_unlock(&xgl_switch_mutex);
    pthread_join(xgl_switch_thread, NULL);
    xgl_switch_active = 0;
}

/* Start or stop the switch thread as the setting stands. */
static void xgl_switch_apply(void)
{
    pthread_attr_t attributes;
    int wanted, error;
    wanted = xgl_swapthread.value != 0;
    if (wanted == xgl_switch_applied) return;
    xgl_switch_applied = wanted;
    xgl_switch_error = 0;
    if (!wanted) {
        if (xgl_switch_active) xgl_switch_stop_thread();
        return;
    }
    if (xgl_switch_active) return;
    error = pthread_attr_init(&attributes);
    if (!error) {
#if defined(__sun) || defined(__sun__)
        /* Its own LWP: Solaris 2.6 would otherwise not run it while the
         * main thread computes. */
        error = pthread_attr_setscope(&attributes, PTHREAD_SCOPE_SYSTEM);
#endif
        if (!error) {
            xgl_switch_stop = 0;
            xgl_switch_busy = 0;
            xgl_switch_function = NULL;
            error = pthread_create(&xgl_switch_thread, &attributes, xgl_switch_main, NULL);
        }
        pthread_attr_destroy(&attributes);
    }
    xgl_switch_active = !error;
    xgl_switch_error = error;
}

static void xgl_switch_report(void)
{
    if (xgl_switch_applied == xgl_switch_reported) return;
    xgl_switch_reported = xgl_switch_applied;
    if (xgl_switch_error)
        Con_SafePrintf("XGL buffer switch thread startup failed: %s\n", strerror(xgl_switch_error));
    Con_SafePrintf("XGL buffer switch: %s\n",
                   xgl_switch_active ? "on a thread of its own" : "on the main thread");
}

static void *xgl_smp_worker_main(void *unused)
{
    xgl_smp_job_t job;
    struct timeval start, end;
    double elapsed;
    int timed, background;
    (void)unused;
    pthread_mutex_lock(&xgl_smp_mutex);
    for (;;) {
        while (!xgl_smp_count && !xgl_smp_background_count && !xgl_smp_stop)
            pthread_cond_wait(&xgl_smp_work, &xgl_smp_mutex);
        /* A frame's jobs come before any background job. Asked to stop, the
         * worker first finishes whatever of either kind was accepted. */
        background = !xgl_smp_count;
        if (!background) {
            job = xgl_smp_queue[xgl_smp_head];
            xgl_smp_head = (xgl_smp_head + 1) % XGL_SMP_QUEUE_SIZE;
            --xgl_smp_count;
            xgl_smp_running = 1;
        } else if (xgl_smp_background_count) {
            job = xgl_smp_background[xgl_smp_background_head];
            xgl_smp_background_head = (xgl_smp_background_head + 1) % XGL_SMP_BACKGROUND;
            --xgl_smp_background_count;
            xgl_smp_background_running = 1;
        } else break;
        pthread_mutex_unlock(&xgl_smp_mutex);
        timed = job.profile && gettimeofday(&start, NULL) == 0;
        job.function(job.argument);
        elapsed = 0;
        if (timed && gettimeofday(&end, NULL) == 0)
            elapsed = (end.tv_sec - start.tv_sec) + (end.tv_usec - start.tv_usec) * 1e-6;
        pthread_mutex_lock(&xgl_smp_mutex);
        if (background) {
            if (job.profile) {
                ++xgl_smp_background_jobs;
                if (elapsed > 0) xgl_smp_background_seconds += elapsed;
            }
            /* Submit leaves room for every job it accepts to finish. */
            xgl_smp_finished[(xgl_smp_finished_head + xgl_smp_finished_count) % XGL_SMP_BACKGROUND] =
                job.argument;
            ++xgl_smp_finished_count;
            xgl_smp_background_running = 0;
            pthread_cond_broadcast(&xgl_smp_background_idle);
            continue;
        }
        if (job.profile) {
            ++xgl_smp_profiled_jobs;
            if (elapsed > 0) xgl_smp_profiled_seconds += elapsed;
        }
        xgl_smp_running = 0;
        if (!xgl_smp_count) pthread_cond_signal(&xgl_smp_idle);
    }
    pthread_mutex_unlock(&xgl_smp_mutex);
    return NULL;
}

static int xgl_smp_start_worker(void)
{
    pthread_attr_t attributes;
    int error;
    error = pthread_attr_init(&attributes);
    if (error) return error;
#if defined(__sun) || defined(__sun__)
    /* Solaris 2.6 multiplexes default user threads over LWPs. Give this
     * worker its own LWP so CPU work can actually overlap the main thread. */
    error = pthread_attr_setscope(&attributes, PTHREAD_SCOPE_SYSTEM);
#endif
    if (!error) {
        xgl_smp_stop = 0;
        error = pthread_create(&xgl_smp_worker, &attributes, xgl_smp_worker_main, NULL);
    }
    pthread_attr_destroy(&attributes);
    xgl_smp_active = !error;
    return error;
}

static void xgl_smp_stop_worker(void)
{
    pthread_mutex_lock(&xgl_smp_mutex);
    xgl_smp_stop = 1;
    pthread_cond_signal(&xgl_smp_work);
    pthread_mutex_unlock(&xgl_smp_mutex);
    pthread_join(xgl_smp_worker, NULL);
    xgl_smp_profiled_jobs = 0;
    xgl_smp_profiled_seconds = 0;
    xgl_smp_active = 0;
}

/* The mode the settings ask for: -1 automatic, 0 off, 1 on. */
static int xgl_smp_mode(void)
{
    int mode;
    mode = xgl_smp.value < 0 ? -1 : xgl_smp.value > 0;
    /* Also by name. A command-line option ends at a minus sign, so -1
     * cannot be given there, and "auto" can. */
    if (xgl_smp.string) {
        if (!Q_strcasecmp(xgl_smp.string, "auto")) mode = -1;
        else if (!Q_strcasecmp(xgl_smp.string, "on")) mode = 1;
        else if (!Q_strcasecmp(xgl_smp.string, "off")) mode = 0;
    }
    return mode;
}

/* Start or stop the worker for a mode, if it is not the one last applied. */
static void xgl_smp_apply(int mode)
{
    int wanted;
    if (mode == xgl_smp_applied_mode) return;
    xgl_smp_applied_mode = mode;
    wanted = mode == -1 ? xgl_smp_online > 1 : mode;
    xgl_smp_start_error = 0;
    if (wanted && !xgl_smp_active) xgl_smp_start_error = xgl_smp_start_worker();
    if (!wanted && xgl_smp_active) xgl_smp_stop_worker();
}

void XGL_SMPPrepare(void)
{
    if (!xgl_smp_initialized) return;
    xgl_switch_apply();
    xgl_smp_apply(xgl_smp_mode());
}

void XGL_SMPUpdate(void)
{
    const char *name, *status;
    int mode;
    if (!xgl_smp_initialized) return;
    xgl_switch_apply();
    xgl_switch_report();
    mode = xgl_smp_mode();
    xgl_smp_apply(mode);
    if (mode == xgl_smp_reported_mode) return;
    xgl_smp_reported_mode = mode;
    name = mode == -1 ? "auto" : mode ? "forced on" : "forced off";

    /* SafePrintf writes to the terminal and the game console without
     * triggering a nested screen update during startup or a mode change. */
    status = xgl_smp_active ? "one preparation worker active" : "single-threaded";
    if (xgl_smp_online > 0)
        Con_SafePrintf("XGL SMP: %s, %ld online CPU(s), %s\n", name, xgl_smp_online, status);
    else
        Con_SafePrintf("XGL SMP: %s, online CPU count unavailable, %s\n", name, status);
    if (xgl_smp_start_error)
        Con_SafePrintf("XGL SMP worker startup failed: %s\n", strerror(xgl_smp_start_error));
}

void XGL_SMPInit(void)
{
    if (xgl_smp_initialized) return;
    if (!xgl_smp_registered) {
        Cvar_RegisterVariable(&xgl_smp);
        Cvar_RegisterVariable(&xgl_swapthread);
        xgl_smp_registered = 1;
    }
    xgl_smp_online = sysconf(_SC_NPROCESSORS_ONLN);
    xgl_smp_main = pthread_self();
    xgl_smp_main_known = 1;
    xgl_smp_applied_mode = xgl_smp_reported_mode = -2;
    xgl_switch_applied = xgl_switch_reported = -1;
    xgl_switch_error = 0;
    xgl_smp_start_error = 0;
    xgl_smp_initialized = 1;
    /* The mode is taken up by the first XGL_SMPPrepare or XGL_SMPUpdate and
     * reported by the first XGL_SMPUpdate: the screen calls that once the
     * startup commands have run, so that a saved setting the command line
     * overrides is not reported. */
}

void XGL_SMPShutdown(void)
{
    if (xgl_smp_active) xgl_smp_stop_worker();
    if (xgl_switch_active) xgl_switch_stop_thread();
    xgl_smp_initialized = 0;
}

int XGL_SMPActive(void)
{
    return xgl_smp_active;
}

int XGL_SMPParallel(void)
{
    return xgl_smp_active && xgl_smp_online > 1;
}

int XGL_SMPOnWorker(void)
{
    return xgl_smp_main_known && !pthread_equal(pthread_self(), xgl_smp_main);
}

int XGL_SMPSubmit(void (*function)(void *), void *argument)
{
    int tail, accepted;
    if (!xgl_smp_active || !function) return 0;
    /* The worker holds this lock for a few instructions only, so waiting is
     * cheaper than refusing a job the main thread would then run itself. */
    pthread_mutex_lock(&xgl_smp_mutex);
    accepted = xgl_smp_count < XGL_SMP_QUEUE_SIZE;
    if (accepted) {
        tail = (xgl_smp_head + xgl_smp_count) % XGL_SMP_QUEUE_SIZE;
        xgl_smp_queue[tail].function = function;
        xgl_smp_queue[tail].argument = argument;
        xgl_smp_queue[tail].profile = XGL_ProfileDetailEnabled();
        ++xgl_smp_count;
        pthread_cond_signal(&xgl_smp_work);
    }
    pthread_mutex_unlock(&xgl_smp_mutex);
    return accepted;
}

int XGL_SMPTake(void (**function)(void *), void **argument)
{
    int tail, taken;
    if (!xgl_smp_active || !function || !argument) return 0;
    pthread_mutex_lock(&xgl_smp_mutex);
    taken = xgl_smp_count > 0;
    if (taken) {
        /* Newest first: the worker continues in order from the other end. */
        tail = (xgl_smp_head + xgl_smp_count - 1) % XGL_SMP_QUEUE_SIZE;
        *function = xgl_smp_queue[tail].function;
        *argument = xgl_smp_queue[tail].argument;
        --xgl_smp_count;
    }
    pthread_mutex_unlock(&xgl_smp_mutex);
    return taken;
}

void XGL_SMPWait(void)
{
    double start, seconds;
    unsigned long jobs;
    int pending;
    if (!xgl_smp_active) return;
    pthread_mutex_lock(&xgl_smp_mutex);
    pending = xgl_smp_count || xgl_smp_running;
    start = pending ? XGL_ProfileDetailNow() : 0;
    while (xgl_smp_count || xgl_smp_running)
        pthread_cond_wait(&xgl_smp_idle, &xgl_smp_mutex);
    jobs = xgl_smp_profiled_jobs;
    seconds = xgl_smp_profiled_seconds;
    xgl_smp_profiled_jobs = 0;
    xgl_smp_profiled_seconds = 0;
    pthread_mutex_unlock(&xgl_smp_mutex);
    if (pending) XGL_ProfileAdd(XGL_PROFILE_SMP_WAIT, start);
    if (jobs) XGL_ProfileSMPWork(jobs, seconds);
}

/* Wait a fiftieth of a second, or less, for the worker to finish the
 * frame jobs it has. Returns whether it has finished them. */
static int xgl_smp_wait_briefly(void)
{
    struct timeval now;
    struct timespec until;
    int done;
    pthread_mutex_lock(&xgl_smp_mutex);
    if ((xgl_smp_count || xgl_smp_running) && gettimeofday(&now, NULL) == 0) {
        until.tv_sec = now.tv_sec;
        until.tv_nsec = (now.tv_usec + 20000) * 1000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_nsec -= 1000000000L;
            ++until.tv_sec;
        }
        pthread_cond_timedwait(&xgl_smp_idle, &xgl_smp_mutex, &until);
    }
    done = !xgl_smp_count && !xgl_smp_running;
    pthread_mutex_unlock(&xgl_smp_mutex);
    return done;
}

/* What the worker does for XGL_SMPShare: its part of the indices. */
static void xgl_smp_share_job(void *unused)
{
    int index;
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&xgl_smp_mutex);
        index = xgl_smp_share.next < xgl_smp_share.count ? xgl_smp_share.next++ : -1;
        pthread_mutex_unlock(&xgl_smp_mutex);
        if (index < 0) return;
        xgl_smp_share.function(xgl_smp_share.context, index, 1);
    }
}

void XGL_SMPShare(void (*function)(void *context, int index, int second),
                  void *context, int count)
{
    int index, helped;
    if (!function || count <= 0) return;
    pthread_mutex_lock(&xgl_smp_mutex);
    xgl_smp_share.function = function;
    xgl_smp_share.context = context;
    xgl_smp_share.count = count;
    xgl_smp_share.next = 0;
    pthread_mutex_unlock(&xgl_smp_mutex);
    helped = count > 1 && XGL_SMPSubmit(xgl_smp_share_job, &xgl_smp_share);
    for (;;) {
        pthread_mutex_lock(&xgl_smp_mutex);
        index = xgl_smp_share.next < xgl_smp_share.count ? xgl_smp_share.next++ : -1;
        pthread_mutex_unlock(&xgl_smp_mutex);
        if (index < 0) break;
        function(context, index, 0);
    }
    /* The worker may still be in a call, or not have begun: it finds
     * nothing left then, and is done at once. A call can be long, a large
     * texture examined, and sound is serviced while this thread waits. */
    if (helped) {
        while (!xgl_smp_wait_briefly()) XGL_AudioUpdate();
        XGL_SMPWait();
    }
    pthread_mutex_lock(&xgl_smp_mutex);
    xgl_smp_share.count = xgl_smp_share.next = 0;
    pthread_mutex_unlock(&xgl_smp_mutex);
}

int XGL_SMPBackgroundSubmit(void (*function)(void *), void *argument)
{
    int tail, accepted;
    if (!xgl_smp_active || !function || !argument) return 0;
    pthread_mutex_lock(&xgl_smp_mutex);
    accepted = xgl_smp_background_count + xgl_smp_background_running + xgl_smp_finished_count <
               XGL_SMP_BACKGROUND;
    if (accepted) {
        tail = (xgl_smp_background_head + xgl_smp_background_count) % XGL_SMP_BACKGROUND;
        xgl_smp_background[tail].function = function;
        xgl_smp_background[tail].argument = argument;
        xgl_smp_background[tail].profile = XGL_ProfileDetailEnabled();
        ++xgl_smp_background_count;
        pthread_cond_signal(&xgl_smp_work);
    }
    pthread_mutex_unlock(&xgl_smp_mutex);
    return accepted;
}

void *XGL_SMPBackgroundFinished(void)
{
    void *argument;
    unsigned long jobs;
    double seconds;
    argument = NULL;
    pthread_mutex_lock(&xgl_smp_mutex);
    if (xgl_smp_finished_count) {
        argument = xgl_smp_finished[xgl_smp_finished_head];
        xgl_smp_finished_head = (xgl_smp_finished_head + 1) % XGL_SMP_BACKGROUND;
        --xgl_smp_finished_count;
    }
    jobs = xgl_smp_background_jobs;
    seconds = xgl_smp_background_seconds;
    xgl_smp_background_jobs = 0;
    xgl_smp_background_seconds = 0;
    pthread_mutex_unlock(&xgl_smp_mutex);
    if (jobs) XGL_ProfileSMPBackground(jobs, seconds);
    return argument;
}

void XGL_SMPBackgroundStop(void)
{
    pthread_mutex_lock(&xgl_smp_mutex);
    xgl_smp_background_count = 0;
    while (xgl_smp_background_running)
        pthread_cond_wait(&xgl_smp_background_idle, &xgl_smp_mutex);
    xgl_smp_finished_count = 0;
    xgl_smp_background_jobs = 0;
    xgl_smp_background_seconds = 0;
    pthread_mutex_unlock(&xgl_smp_mutex);
}

void XGL_SMPLock(void)
{
    pthread_mutex_lock(&xgl_smp_users);
}

void XGL_SMPUnlock(void)
{
    pthread_mutex_unlock(&xgl_smp_users);
}
