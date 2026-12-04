/* Exercise the real pthread worker and queue with controlled platform probes. */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static long online_cpus;
static int creation_error, threads_created;

static long test_sysconf(int name)
{
    assert(name == _SC_NPROCESSORS_ONLN);
    return online_cpus;
}

static int test_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
                               void *(*entry)(void *), void *argument)
{
    int error;
    if (creation_error) return creation_error;
    error = pthread_create(thread, attributes, entry, argument);
    if (!error) ++threads_created;
    return error;
}

#define sysconf test_sysconf
#define pthread_create test_pthread_create
#include "../xgl_smp.c"
#undef pthread_create
#undef sysconf

#include "xgl_profile.h"

static cvar_t *mode_variable;
static pthread_t owner;
static unsigned long reported_jobs;
static int detail_enabled;

static cvar_t *switch_variable;

void Cvar_RegisterVariable(cvar_t *variable)
{
    if (!strcmp(variable->name, "xgl_swapthread")) {
        /* On unless switched off, and kept with the configuration. These
         * tests begin with it off: the switch thread has a test of its own. */
        assert(!switch_variable && !strcmp(variable->string, "1") && variable->archive);
        variable->value = 0;
        switch_variable = variable;
        return;
    }
    assert(!mode_variable && !strcmp(variable->name, "xgl_smp"));
    variable->value = (float)atof(variable->string);
    assert(variable->value == -1);
    mode_variable = variable;
}

static char console_message[512];
static char console_error[512];

void Con_SafePrintf(char *format, ...)
{
    va_list args;
    char message[512];
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    if (strstr(message, "startup failed"))
        strcpy(console_error, message);
    else
        strcpy(console_message, message);
}

int Q_strcasecmp(char *a, char *b) { return strcasecmp(a, b); }

static void check_status(const char *mode, const char *cpus, const char *status)
{
    assert(strstr(console_message, "XGL SMP:"));
    assert(strstr(console_message, mode));
    assert(strstr(console_message, cpus));
    assert(strstr(console_message, status));
}

static void set_mode(int value)
{
    mode_variable->value = (float)value;
    XGL_SMPUpdate();
}

int XGL_ProfileDetailEnabled(void)
{
    assert(pthread_equal(pthread_self(), owner));
    return detail_enabled;
}

double XGL_ProfileDetailNow(void)
{
    assert(pthread_equal(pthread_self(), owner));
    return detail_enabled ? 1.0 : 0.0;
}

void XGL_ProfileAdd(xgl_profile_section_t section, double start)
{
    assert(pthread_equal(pthread_self(), owner));
    assert(section == XGL_PROFILE_SMP_WAIT);
    (void)start;
}

void XGL_ProfileSMPWork(unsigned long jobs, double seconds)
{
    assert(pthread_equal(pthread_self(), owner));
    assert(seconds >= 0);
    reported_jobs += jobs;
}

/* Sound, serviced by a main thread that waits for shared work to end. */
static int audio_updates;
void XGL_AudioUpdate(void)
{
    assert(pthread_equal(pthread_self(), owner));
    ++audio_updates;
}

static unsigned long reported_background;
static double reported_background_seconds;
void XGL_ProfileSMPBackground(unsigned long jobs, double seconds)
{
    assert(pthread_equal(pthread_self(), owner));
    assert(jobs > 0 && seconds >= 0);
    reported_background += jobs;
    reported_background_seconds = seconds;
}

static pthread_mutex_t gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed = PTHREAD_COND_INITIALIZER;
static int entered, released;

static void hold_worker(void *unused)
{
    (void)unused;
    assert(!pthread_equal(pthread_self(), owner));
    pthread_mutex_lock(&gate_mutex);
    entered = 1;
    pthread_cond_signal(&gate_changed);
    while (!released) pthread_cond_wait(&gate_changed, &gate_mutex);
    pthread_mutex_unlock(&gate_mutex);
}

static int completed;
static void check_sequence(void *value)
{
    assert(!pthread_equal(pthread_self(), owner));
    assert(*(int *)value == completed);
    ++completed;
}

static void submit_eventually(void (*work)(void *), void *argument)
{
    while (!XGL_SMPSubmit(work, argument)) sched_yield();
}

static void test_queue(void)
{
    int tickets[4096], i, queued;
    void (*taken_function)(void *);
    void *taken_argument;

    detail_enabled = 1;
    submit_eventually(hold_worker, NULL);
    pthread_mutex_lock(&gate_mutex);
    while (!entered) pthread_cond_wait(&gate_changed, &gate_mutex);
    /* The worker has released its queue lock and is blocked in hold_worker. */
    for (queued = 0; queued < 4096; ++queued) {
        tickets[queued] = queued;
        if (!XGL_SMPSubmit(check_sequence, &tickets[queued])) break;
    }
    assert(queued == XGL_SMP_QUEUE_SIZE);
    /* The owner can reclaim the newest unstarted job to run it itself. The
     * worker keeps the remaining jobs in their original order. */
    assert(XGL_SMPTake(&taken_function, &taken_argument));
    assert(taken_function == check_sequence && taken_argument == &tickets[queued - 1]);
    assert(!XGL_SMPTake(NULL, &taken_argument) && !XGL_SMPTake(&taken_function, NULL));
    --queued;
    assert(completed == 0);
    released = 1;
    pthread_cond_signal(&gate_changed);
    pthread_mutex_unlock(&gate_mutex);
    XGL_SMPWait();
    assert(completed == queued);
    assert(reported_jobs == (unsigned long)queued + 1);
    XGL_SMPWait();
    assert(reported_jobs == (unsigned long)queued + 1);
    assert(!XGL_SMPTake(&taken_function, &taken_argument));
    detail_enabled = 0;

    /* Wrap the ring repeatedly. Switching off must finish all accepted work. */
    for (i = queued; i < 4096; ++i) {
        tickets[i] = i;
        submit_eventually(check_sequence, &tickets[i]);
    }
    set_mode(0);
    assert(!XGL_SMPActive());
    check_status("forced off", "1 online CPU", "single-threaded");
    assert(completed == 4096);
    assert(!XGL_SMPSubmit(check_sequence, &tickets[0]));
    assert(!XGL_SMPTake(&taken_function, &taken_argument));
}

/* What ran, in the order it ran: a letter for the kind of job and its number. */
static char ran_log[256];
static int ran_count;
static void note_ran(char kind, int number)
{
    pthread_mutex_lock(&gate_mutex);
    assert(ran_count + 2 < (int)sizeof(ran_log));
    ran_log[ran_count++] = kind;
    ran_log[ran_count++] = (char)('0' + number);
    ran_log[ran_count] = 0;
    pthread_mutex_unlock(&gate_mutex);
}

/* How much has run, and whether it is just this. */
static int ran_length(void)
{
    int length;
    pthread_mutex_lock(&gate_mutex);
    length = ran_count;
    pthread_mutex_unlock(&gate_mutex);
    return length;
}

static int ran_is(const char *wanted)
{
    int same;
    pthread_mutex_lock(&gate_mutex);
    same = !strcmp(ran_log, wanted);
    pthread_mutex_unlock(&gate_mutex);
    return same;
}

static void ran_clear(void)
{
    pthread_mutex_lock(&gate_mutex);
    ran_count = 0;
    ran_log[0] = 0;
    pthread_mutex_unlock(&gate_mutex);
}

static void frame_job(void *value)
{
    assert(XGL_SMPOnWorker() && !pthread_equal(pthread_self(), owner));
    note_ran('f', *(int *)value);
}

static void background_job(void *value)
{
    assert(XGL_SMPOnWorker() && !pthread_equal(pthread_self(), owner));
    note_ran('b', *(int *)value);
}

static void slow_job(void *value)
{
    usleep(100000);
    (void)value;
}

/* A job that waits at the gate, and says when it has left. */
static int hold_left;
static void hold_job(void *value)
{
    hold_worker(NULL);
    pthread_mutex_lock(&gate_mutex);
    hold_left = 1;
    pthread_mutex_unlock(&gate_mutex);
    (void)value;
}

static void wait_entered(void)
{
    pthread_mutex_lock(&gate_mutex);
    while (!entered) pthread_cond_wait(&gate_changed, &gate_mutex);
    pthread_mutex_unlock(&gate_mutex);
}

static void open_gate(void)
{
    pthread_mutex_lock(&gate_mutex);
    released = 1;
    pthread_cond_broadcast(&gate_changed);
    pthread_mutex_unlock(&gate_mutex);
}

static void close_gate(void)
{
    pthread_mutex_lock(&gate_mutex);
    entered = released = hold_left = 0;
    pthread_mutex_unlock(&gate_mutex);
}

/* Opens the gate a little later, for a main thread that is itself waiting. */
static void *open_gate_later(void *unused)
{
    (void)unused;
    usleep(20000);
    open_gate();
    return NULL;
}

/* The next finished background job, waited for. */
static void *collect_eventually(void)
{
    void *argument;
    while ((argument = XGL_SMPBackgroundFinished()) == NULL) sched_yield();
    return argument;
}

static void test_background(void)
{
    static int numbers[XGL_SMP_BACKGROUND + 4];
    static int marker;
    void (*taken_function)(void *);
    void *taken_argument;
    pthread_t opener;
    unsigned long frame_jobs;
    int i, accepted, left;
    for (i = 0; i < XGL_SMP_BACKGROUND + 4; ++i) numbers[i] = i;
    assert(XGL_SMPActive() && !XGL_SMPOnWorker());
    assert(!XGL_SMPBackgroundFinished());
    assert(!XGL_SMPBackgroundSubmit(NULL, &marker) && !XGL_SMPBackgroundSubmit(background_job, NULL));

    /* A frame's jobs come first: with the worker held, background jobs are
     * submitted and then a frame's; the frame's run before any of them. Wait
     * returns when the frame's are done, whatever the background ones are
     * doing, and Take finds nothing of theirs to take. */
    close_gate();
    ran_clear();
    detail_enabled = 1;
    frame_jobs = reported_jobs;
    reported_background = 0;
    submit_eventually(hold_worker, NULL);
    wait_entered();
    for (i = 0; i < 4; ++i) assert(XGL_SMPBackgroundSubmit(background_job, &numbers[i]));
    assert(!XGL_SMPTake(&taken_function, &taken_argument));
    for (i = 0; i < 3; ++i) assert(XGL_SMPSubmit(frame_job, &numbers[i]));
    open_gate();
    XGL_SMPWait();
    pthread_mutex_lock(&gate_mutex);
    assert(ran_count >= 6 && !strncmp(ran_log, "f0f1f2", 6));
    pthread_mutex_unlock(&gate_mutex);
    /* They finish in the order submitted, and are collected so, once each. */
    for (i = 0; i < 4; ++i) assert(collect_eventually() == &numbers[i]);
    assert(!XGL_SMPBackgroundFinished());
    assert(ran_is("f0f1f2b0b1b2b3"));
    assert(reported_background == 4);
    /* They are counted as what they are: the frame's four jobs were
     * reported by the Wait above, and the next reports no more. */
    assert(reported_jobs == frame_jobs + 4);
    XGL_SMPWait();
    assert(reported_jobs == frame_jobs + 4);
    /* The time each took on the worker is reported with it, and once. */
    assert(XGL_SMPBackgroundSubmit(slow_job, &marker));
    assert(collect_eventually() == &marker);
    assert(reported_background == 5 && reported_background_seconds >= .09);
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[0]));
    assert(collect_eventually() == &numbers[0]);
    assert(reported_background == 6 && reported_background_seconds < .09);
    detail_enabled = 0;

    /* Wait does not wait for a background job, and Take does not take one. */
    close_gate();
    assert(XGL_SMPBackgroundSubmit(hold_job, &marker));
    wait_entered();
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[5]));
    XGL_SMPWait();
    assert(!XGL_SMPTake(&taken_function, &taken_argument));
    pthread_mutex_lock(&gate_mutex);
    left = hold_left;
    pthread_mutex_unlock(&gate_mutex);
    assert(!left);
    /* There is room for so many, waiting, running and finished together. */
    accepted = 2;
    while (XGL_SMPBackgroundSubmit(background_job, &numbers[accepted])) ++accepted;
    assert(accepted == XGL_SMP_BACKGROUND);
    open_gate();
    assert(collect_eventually() == &marker);
    assert(collect_eventually() == &numbers[5]);
    /* Those finished and not collected still take up their places. */
    for (;;) {
        pthread_mutex_lock(&xgl_smp_mutex);
        left = xgl_smp_background_count + xgl_smp_background_running;
        pthread_mutex_unlock(&xgl_smp_mutex);
        if (!left) break;
        sched_yield();
    }
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[0]));
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[1]));
    assert(!XGL_SMPBackgroundSubmit(background_job, &numbers[2]));
    for (i = 2; i < XGL_SMP_BACKGROUND; ++i) assert(collect_eventually() == &numbers[i]);
    assert(collect_eventually() == &numbers[0] && collect_eventually() == &numbers[1]);
    assert(!XGL_SMPBackgroundFinished());

    /* Stop takes back what has not started, waits for the one in progress
     * and forgets what had finished. */
    close_gate();
    ran_clear();
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[7]));
    assert(collect_eventually() == &numbers[7]);
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[8]));
    while (ran_length() < 4) sched_yield();
    assert(XGL_SMPBackgroundSubmit(hold_job, &marker));
    wait_entered();
    for (i = 0; i < 3; ++i) assert(XGL_SMPBackgroundSubmit(background_job, &numbers[i]));
    assert(!pthread_create(&opener, NULL, open_gate_later, NULL));
    XGL_SMPBackgroundStop();
    pthread_mutex_lock(&gate_mutex);
    left = hold_left;
    pthread_mutex_unlock(&gate_mutex);
    assert(left);
    pthread_join(opener, NULL);
    assert(!XGL_SMPBackgroundFinished());
    usleep(2000);
    assert(!XGL_SMPBackgroundFinished() && ran_is("b7b8"));
    /* With nothing to stop it returns at once, and others may follow. */
    XGL_SMPBackgroundStop();
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[9]));
    assert(collect_eventually() == &numbers[9]);
    assert(ran_is("b7b8b9"));
    /* None of these was to be timed, and none was reported. Nor is what a
     * job took reported once it has been stopped: not with a later one. */
    assert(reported_background == 6);
    detail_enabled = 1;
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[6]));
    for (;;) {
        pthread_mutex_lock(&xgl_smp_mutex);
        left = xgl_smp_finished_count;
        pthread_mutex_unlock(&xgl_smp_mutex);
        if (left) break;
        sched_yield();
    }
    detail_enabled = 0;
    XGL_SMPBackgroundStop();
    assert(XGL_SMPBackgroundSubmit(background_job, &numbers[6]));
    assert(collect_eventually() == &numbers[6]);
    assert(reported_background == 6);

    /* Switched off, the worker first finishes what it accepted; what it
     * finished can still be collected, and nothing more is accepted. */
    ran_clear();
    for (i = 0; i < 5; ++i) assert(XGL_SMPBackgroundSubmit(background_job, &numbers[i]));
    set_mode(0);
    assert(!XGL_SMPActive() && ran_is("b0b1b2b3b4"));
    assert(!XGL_SMPBackgroundSubmit(background_job, &numbers[5]));
    for (i = 0; i < 5; ++i) assert(XGL_SMPBackgroundFinished() == &numbers[i]);
    assert(!XGL_SMPBackgroundFinished());
    /* And Stop is harmless with no worker at all. */
    XGL_SMPBackgroundStop();
    assert(reported_background == 6);
    set_mode(1);
    assert(XGL_SMPActive());
}

/* Work shared out between the two threads. */
#define SHARED 600
static struct {
    int seen[SHARED], second[SHARED];
    int calls, second_calls, main_waited;
} shared;

static void share_item(void *context, int index, int second)
{
    assert(context == &shared && index >= 0 && index < SHARED);
    assert(XGL_SMPOnWorker() == (second != 0));
    assert(pthread_equal(pthread_self(), owner) == !second);
    ++shared.seen[index];
    shared.second[index] = second;
    pthread_mutex_lock(&gate_mutex);
    ++shared.calls;
    if (second) {
        ++shared.second_calls;
        pthread_cond_broadcast(&gate_changed);
    } else if (shared.main_waited < 0) {
        /* The main thread's first call waits for the worker's second, so
         * that both are seen to take part, and the worker to go on to
         * another call after its first. */
        shared.main_waited = 1;
        while (shared.second_calls < 2) pthread_cond_wait(&gate_changed, &gate_mutex);
    }
    pthread_mutex_unlock(&gate_mutex);
}

/* Two calls: the worker's sleeps, and the caller's waits until the worker
 * has taken the other, so that the caller is left waiting for it. */
static void share_slowly(void *context, int index, int second)
{
    assert(context == &shared && index >= 0 && index < 2);
    ++shared.seen[index];
    pthread_mutex_lock(&gate_mutex);
    ++shared.calls;
    if (second) {
        ++shared.second_calls;
        pthread_cond_broadcast(&gate_changed);
    } else while (!shared.second_calls) pthread_cond_wait(&gate_changed, &gate_mutex);
    pthread_mutex_unlock(&gate_mutex);
    if (second) usleep(100000);
}

static void test_share(void)
{
    static int marker;
    void (*taken_function)(void *);
    void *taken_argument;
    pthread_t opener;
    int i, seconds;
    /* Every index once; both threads take part; each call is told which
     * thread it is on. */
    memset(&shared, 0, sizeof(shared));
    shared.main_waited = -1;
    XGL_SMPShare(share_item, &shared, SHARED);
    seconds = 0;
    for (i = 0; i < SHARED; ++i) {
        assert(shared.seen[i] == 1);
        seconds += shared.second[i];
    }
    assert(shared.calls == SHARED && seconds == shared.second_calls);
    assert(seconds > 1 && seconds < SHARED);
    /* The worker is done with it when it returns. */
    assert(!XGL_SMPTake(&taken_function, &taken_argument));
    pthread_mutex_lock(&xgl_smp_mutex);
    assert(!xgl_smp_count && !xgl_smp_running);
    pthread_mutex_unlock(&xgl_smp_mutex);
    /* While the caller waits for the worker's last call to end it services
     * sound: here the worker's one call takes a tenth of a second. */
    memset(&shared, 0, sizeof(shared));
    audio_updates = 0;
    XGL_SMPShare(share_slowly, &shared, 2);
    assert(shared.calls == 2 && shared.seen[0] == 1 && shared.seen[1] == 1);
    assert(shared.second_calls == 1 && audio_updates >= 2 && audio_updates < 50);
    /* One call is the caller's own, and none is none. */
    memset(&shared, 0, sizeof(shared));
    XGL_SMPShare(share_item, &shared, 1);
    assert(shared.calls == 1 && shared.seen[0] == 1 && !shared.second[0]);
    XGL_SMPShare(share_item, &shared, 0);
    XGL_SMPShare(NULL, &shared, 5);
    assert(shared.calls == 1);
    /* With the worker held up in a background job the caller does what the
     * worker does not get to, and returns once the worker has let go. */
    memset(&shared, 0, sizeof(shared));
    close_gate();
    assert(XGL_SMPBackgroundSubmit(hold_job, &marker));
    wait_entered();
    assert(!pthread_create(&opener, NULL, open_gate_later, NULL));
    XGL_SMPShare(share_item, &shared, SHARED);
    for (i = 0; i < SHARED; ++i) assert(shared.seen[i] == 1);
    pthread_join(opener, NULL);
    assert(collect_eventually() == &marker);
    /* Without a worker the caller makes every call. */
    set_mode(0);
    memset(&shared, 0, sizeof(shared));
    XGL_SMPShare(share_item, &shared, SHARED);
    for (i = 0; i < SHARED; ++i) assert(shared.seen[i] == 1 && !shared.second[i]);
    assert(shared.calls == SHARED && !shared.second_calls);
    set_mode(1);
}

/* A job that wants the lock once the gate is open, and says when it has
 * had it. */
static int lock_passed;
static void lock_job(void *value)
{
    hold_worker(NULL);
    XGL_SMPLock();
    pthread_mutex_lock(&gate_mutex);
    lock_passed = 1;
    pthread_mutex_unlock(&gate_mutex);
    XGL_SMPUnlock();
    (void)value;
}

/* A job that takes the lock and waits at the gate with it. */
static void lock_hold_job(void *value)
{
    XGL_SMPLock();
    hold_job(value);
    XGL_SMPUnlock();
}

static void test_lock(void)
{
    static int marker;
    pthread_t opener;
    int passed, left;
    assert(XGL_SMPActive());
    /* The main thread has it: a background job that wants it waits, and
     * has it once the main thread lets it go. */
    close_gate();
    lock_passed = 0;
    assert(XGL_SMPBackgroundSubmit(lock_job, &marker));
    wait_entered();
    XGL_SMPLock();
    open_gate();
    usleep(20000);
    pthread_mutex_lock(&gate_mutex);
    passed = lock_passed;
    pthread_mutex_unlock(&gate_mutex);
    assert(!passed);
    XGL_SMPUnlock();
    assert(collect_eventually() == &marker);
    pthread_mutex_lock(&gate_mutex);
    passed = lock_passed;
    pthread_mutex_unlock(&gate_mutex);
    assert(passed);
    /* A background job has it: the main thread waits until the job has
     * let it go. */
    close_gate();
    assert(XGL_SMPBackgroundSubmit(lock_hold_job, &marker));
    wait_entered();
    assert(pthread_mutex_trylock(&xgl_smp_users) == EBUSY);
    assert(!pthread_create(&opener, NULL, open_gate_later, NULL));
    XGL_SMPLock();
    pthread_mutex_lock(&gate_mutex);
    left = hold_left;
    pthread_mutex_unlock(&gate_mutex);
    assert(left);
    XGL_SMPUnlock();
    pthread_join(opener, NULL);
    assert(collect_eventually() == &marker);
    /* It is its users' own, and not the queue's. */
    XGL_SMPLock();
    assert(!pthread_mutex_trylock(&xgl_smp_mutex));
    pthread_mutex_unlock(&xgl_smp_mutex);
    XGL_SMPUnlock();
    /* And it serves with no worker at all. */
    set_mode(0);
    assert(!XGL_SMPActive());
    XGL_SMPLock();
    assert(pthread_mutex_trylock(&xgl_smp_users) == EBUSY);
    XGL_SMPUnlock();
    assert(!pthread_mutex_trylock(&xgl_smp_users));
    pthread_mutex_unlock(&xgl_smp_users);
    set_mode(1);
}

static pthread_t switch_caller;
static int switch_calls;

static void switch_call(void)
{
    /* Made on a thread that is neither the main one nor the worker. */
    assert(!pthread_equal(pthread_self(), owner));
    assert(!pthread_equal(pthread_self(), xgl_smp_worker) || !XGL_SMPActive());
    switch_caller = pthread_self();
    pthread_mutex_lock(&gate_mutex);
    entered = 1;
    ++switch_calls;
    pthread_cond_broadcast(&gate_changed);
    while (!released) pthread_cond_wait(&gate_changed, &gate_mutex);
    pthread_mutex_unlock(&gate_mutex);
}

/* The buffer switch thread: on by its own setting, whatever the number of
 * processors and whether or not there is a worker. */
static void test_switch(void)
{
    pthread_t opener;
    int before, i;
    assert(switch_variable && !XGL_SMPSwitchActive());
    /* Without the thread nothing is taken, and nothing is ever busy. */
    assert(!XGL_SMPSwitch(switch_call) && !XGL_SMPSwitchBusy());
    XGL_SMPSwitchWait();
    assert(!switch_calls);
    before = threads_created;
    switch_variable->value = 1;
    XGL_SMPUpdate();
    assert(XGL_SMPSwitchActive() && threads_created == before + 1);
    assert(strstr(console_message, "XGL buffer switch: on a thread of its own"));
    assert(online_cpus == 1);
    /* Said once, and the thread started once. */
    console_message[0] = 0;
    XGL_SMPUpdate();
    assert(!console_message[0] && threads_created == before + 1);
    assert(!XGL_SMPSwitch(NULL) && !XGL_SMPSwitchBusy());
    /* Handed over, the call is in progress there while this thread goes on,
     * and a second is refused until it has returned. */
    close_gate();
    assert(XGL_SMPSwitch(switch_call));
    wait_entered();
    assert(XGL_SMPSwitchBusy() && switch_calls == 1);
    assert(!XGL_SMPSwitch(switch_call));
    assert(!pthread_create(&opener, NULL, open_gate_later, NULL));
    XGL_SMPSwitchWait();
    assert(!XGL_SMPSwitchBusy() && switch_calls == 1);
    pthread_join(opener, NULL);
    /* The same thread serves every call. */
    for (i = 0; i < 50; ++i) {
        opener = switch_caller;
        assert(XGL_SMPSwitch(switch_call));
        XGL_SMPSwitchWait();
        assert(pthread_equal(opener, switch_caller));
    }
    assert(switch_calls == 51 && threads_created == before + 1);
    /* It is apart from the worker: there with the worker off, and still
     * there when the worker comes and goes. */
    set_mode(0);
    assert(!XGL_SMPActive() && XGL_SMPSwitchActive());
    assert(XGL_SMPSwitch(switch_call));
    XGL_SMPSwitchWait();
    set_mode(1);
    assert(XGL_SMPActive() && XGL_SMPSwitchActive());
    assert(XGL_SMPSwitch(switch_call));
    XGL_SMPSwitchWait();
    assert(switch_calls == 53);
    /* Switched off while a call is in progress: the call is finished
     * before the thread is gone. */
    close_gate();
    assert(XGL_SMPSwitch(switch_call));
    wait_entered();
    assert(!pthread_create(&opener, NULL, open_gate_later, NULL));
    switch_variable->value = 0;
    XGL_SMPUpdate();
    assert(!XGL_SMPSwitchActive() && !XGL_SMPSwitchBusy() && switch_calls == 54);
    assert(strstr(console_message, "XGL buffer switch: on the main thread"));
    pthread_join(opener, NULL);
    open_gate();
    assert(!XGL_SMPSwitch(switch_call) && switch_calls == 54);
    /* A thread that cannot be started is said so, and the caller makes its
     * own calls. It is not tried for again with every frame. */
    creation_error = EAGAIN;
    console_error[0] = 0;
    switch_variable->value = 1;
    XGL_SMPUpdate();
    assert(!XGL_SMPSwitchActive() && strstr(console_error, "buffer switch thread"));
    assert(strstr(console_error, strerror(EAGAIN)));
    assert(strstr(console_message, "XGL buffer switch: on the main thread"));
    assert(!XGL_SMPSwitch(switch_call));
    creation_error = 0;
    before = threads_created;
    XGL_SMPUpdate();
    assert(!XGL_SMPSwitchActive() && threads_created == before);
    /* Shutdown ends it, call in progress and all. */
    switch_variable->value = 0;
    XGL_SMPUpdate();
    switch_variable->value = 1;
    XGL_SMPPrepare();
    assert(XGL_SMPSwitchActive() && threads_created == before + 1);
    close_gate();
    assert(XGL_SMPSwitch(switch_call));
    wait_entered();
    assert(!pthread_create(&opener, NULL, open_gate_later, NULL));
    XGL_SMPShutdown();
    assert(!XGL_SMPSwitchActive() && switch_calls == 55);
    pthread_join(opener, NULL);
    switch_variable->value = 0;
    XGL_SMPInit();
    XGL_SMPUpdate();
    assert(!XGL_SMPSwitchActive());
    set_mode(1);
}

int main(void)
{
    int before;
    owner = pthread_self();
    /* Bound deadlock regressions instead of hanging the whole test suite. */
    alarm(30);
    online_cpus = 1;
    /* Before anything is set up there is no worker for this to be. */
    assert(!XGL_SMPOnWorker());
    XGL_SMPInit();
    /* Nothing is taken up or said until the first update: the startup
     * commands may yet change the mode. */
    assert(mode_variable && !console_message[0]);
    XGL_SMPUpdate();
    assert(mode_variable && !XGL_SMPActive() && !threads_created);
    check_status("auto", "1 online CPU", "single-threaded");
    assert(!XGL_SMPParallel());
    XGL_SMPWait();
    set_mode(1);
    assert(XGL_SMPActive() && threads_created == 1);
    check_status("forced on", "1 online CPU", "one preparation worker active");
    assert(!XGL_SMPOnWorker());
    /* Forced on with one processor it takes its turn with the main thread:
     * it does not run beside it. */
    assert(!XGL_SMPParallel());
    test_queue();
    set_mode(1);
    test_background();
    test_share();
    test_lock();
    test_switch();
    set_mode(0);
    set_mode(-1);
    assert(!XGL_SMPActive());
    /* "auto" is -1 spelled so that a command line can carry it. */
    set_mode(1);
    assert(XGL_SMPActive());
    mode_variable->string = "auto"; mode_variable->value = 0;
    XGL_SMPUpdate();
    assert(!XGL_SMPActive());
    check_status("auto", "1 online CPU", "single-threaded");
    /* And "on" and "off", in any case, whatever number they read as. */
    mode_variable->string = "On";
    XGL_SMPUpdate();
    assert(XGL_SMPActive());
    check_status("forced on", "1 online CPU", "one preparation worker active");
    mode_variable->string = "off"; mode_variable->value = 1;
    XGL_SMPUpdate();
    assert(!XGL_SMPActive());
    check_status("forced off", "1 online CPU", "single-threaded");
    mode_variable->string = "-1"; mode_variable->value = -1;
    XGL_SMPShutdown();

    online_cpus = -1;
    XGL_SMPInit();
    XGL_SMPUpdate();
    check_status("auto", "online CPU count unavailable", "single-threaded");
    assert(!XGL_SMPActive() && !XGL_SMPParallel());
    /* Nor is it known to where the count of processors is not. */
    set_mode(1);
    check_status("forced on", "online CPU count unavailable", "one preparation worker active");
    assert(XGL_SMPActive() && !XGL_SMPParallel());
    set_mode(-1);
    assert(!XGL_SMPActive());
    XGL_SMPShutdown();

    online_cpus = 2;
    creation_error = EAGAIN;
    XGL_SMPInit();
    /* A worker is not started before the first update either. */
    assert(!threads_created || !XGL_SMPActive());
    XGL_SMPUpdate();
    check_status("auto", "2 online CPU", "single-threaded");
    assert(strstr(console_error, strerror(EAGAIN)));
    assert(!XGL_SMPActive() && !XGL_SMPParallel());
    XGL_SMPWait();
    assert(!XGL_SMPSubmit(check_sequence, NULL));
    creation_error = 0;
    /* A worker is tried for once when a mode is taken up, not again with
     * every frame after. */
    before = threads_created;
    XGL_SMPUpdate();
    XGL_SMPPrepare();
    assert(!XGL_SMPActive() && threads_created == before);
    /* And the failure is said of the mode it happened in, not of the next. */
    console_error[0] = 0;
    set_mode(0);
    check_status("forced off", "2 online CPU", "single-threaded");
    assert(!console_error[0]);
    assert(!XGL_SMPParallel());
    set_mode(-1);
    assert(XGL_SMPActive() && !console_error[0]);
    check_status("auto", "2 online CPU", "one preparation worker active");
    /* With a second processor online the worker runs beside the main
     * thread, whether asked for or taken up by itself. */
    assert(XGL_SMPParallel());
    set_mode(1);
    assert(XGL_SMPActive() && XGL_SMPParallel());
    set_mode(0);
    assert(!XGL_SMPActive() && !XGL_SMPParallel());
    set_mode(-1);
    assert(XGL_SMPActive() && XGL_SMPParallel());
    before = threads_created;
    XGL_SMPUpdate();
    assert(XGL_SMPActive() && threads_created == before);
    XGL_SMPShutdown();
    XGL_SMPShutdown();
    assert(!XGL_SMPActive());

    XGL_SMPInit();
    assert(!XGL_SMPActive());
    XGL_SMPUpdate();
    assert(XGL_SMPActive());
    XGL_SMPShutdown();

    /* Prepare takes the mode up without a word, for the map that loads
     * before the screen first reports; the report still comes once. */
    console_message[0] = console_error[0] = 0;
    before = threads_created;
    XGL_SMPPrepare();
    assert(!XGL_SMPActive() && threads_created == before);
    /* Not before Init, whatever mode is then asked for. */
    mode_variable->value = 1;
    XGL_SMPPrepare();
    assert(!XGL_SMPActive() && threads_created == before && !console_message[0]);
    mode_variable->value = -1;
    XGL_SMPInit();
    XGL_SMPPrepare();
    assert(XGL_SMPActive() && threads_created == before + 1 && !console_message[0]);
    XGL_SMPPrepare();
    assert(threads_created == before + 1 && !console_message[0]);
    XGL_SMPUpdate();
    check_status("auto", "2 online CPU", "one preparation worker active");
    console_message[0] = 0;
    XGL_SMPUpdate();
    XGL_SMPPrepare();
    assert(!console_message[0] && threads_created == before + 1);
    /* A change of mode is taken up by either and reported by Update. */
    mode_variable->value = 0;
    XGL_SMPPrepare();
    assert(!XGL_SMPActive() && !console_message[0]);
    XGL_SMPUpdate();
    check_status("forced off", "2 online CPU", "single-threaded");
    mode_variable->value = -1;
    XGL_SMPShutdown();
    /* A worker that will not start is said so when the mode is reported. */
    creation_error = EAGAIN;
    console_message[0] = console_error[0] = 0;
    XGL_SMPInit();
    XGL_SMPPrepare();
    assert(!XGL_SMPActive() && !console_message[0] && !console_error[0]);
    XGL_SMPUpdate();
    check_status("auto", "2 online CPU", "single-threaded");
    assert(strstr(console_error, strerror(EAGAIN)));
    creation_error = 0;
    XGL_SMPShutdown();
    alarm(0);
    puts("SMP worker tests passed (CPU detection, overrides, startup failure, FIFO, saturation, reclaiming, draining, restart, background jobs, shared work and the users' lock)");
    return 0;
}
