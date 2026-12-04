/* XGLQuake standalone benchmark. GPL-2.0-or-later; see COPYING.
 * Runs the threaded buffer-switch probe against mock XGL calls: switches come
 * from a second thread, everything else from the first, and never at once. */
#if !defined(__sun) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <assert.h>
#include <stdarg.h>
#include <time.h>
#include "../xglbench_xgl.c"

static int context_token;
static pthread_t first_thread;
static int actions, inside, cancel;
static int clears, thread_switches, first_switches, flushes;
static int fail_at_switch;

int xb_cancel_requested(void) { return cancel; }
double xb_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1.0e-9;
}

/* Every mock XGL call checks that no other call is in progress. */
static void enter(int from_first)
{
    assert(__sync_add_and_fetch(&inside, 1) == 1);
    assert(!pthread_equal(pthread_self(), first_thread) == !from_first);
}
static void leave(void) { __sync_sub_and_fetch(&inside, 1); }

void xgl_object_set(Xgl_object object, ...)
{
    va_list args;
    int attribute;
    assert(object == b.ctx);
    enter(1);
    va_start(args, object);
    while ((attribute = va_arg(args, int)) != 0) {
        switch (attribute) {
        case XGL_CTX_NEW_FRAME_ACTION: actions = va_arg(args, int); break;
        case XGL_3D_CTX_HLHSR_MODE: (void)va_arg(args, int); break;
        default: assert(!"unmodeled switch probe attribute");
        }
    }
    va_end(args);
    leave();
}

void xgl_context_new_frame(Xgl_ctx context)
{
    struct timespec retrace;
    int from_first;
    assert(context == b.ctx);
    from_first = pthread_equal(pthread_self(), first_thread);
    enter(from_first);
    if (actions == XGL_CTX_NEW_FRAME_SWITCH_BUFFER) {
        if (from_first) ++first_switches;
        else if (++thread_switches == fail_at_switch) {
            b.errors = 1; b.failure = XB_FAILURE_API;
            copy_text(b.error, sizeof(b.error), "mock switch error");
        }
        retrace.tv_sec = 0; retrace.tv_nsec = 1000000;
        nanosleep(&retrace, NULL);
    } else {
        /* Drawing belongs to the first thread alone. */
        assert(from_first && (actions & XGL_CTX_NEW_FRAME_CLEAR));
        ++clears;
    }
    leave();
}

void xgl_context_flush(Xgl_ctx context, Xgl_flush_action action)
{
    assert(context == b.ctx && action == XGL_FLUSH_SYNCHRONIZE);
    enter(1);
    ++flushes;
    leave();
}

static void reset(void)
{
    memset(&b, 0, sizeof(b));
    b.ctx = (Xgl_ctx)&context_token;
    b.buffers = 2; b.current_z = 1;
    actions = inside = cancel = 0;
    clears = thread_switches = first_switches = flushes = 0;
    fail_at_switch = 0;
}

int main(void)
{
    char note[160];
    first_thread = pthread_self();

    /* A full run: 201 switches by the second thread, drawing in between by
     * the first, and the draw buffer left where it started. */
    reset();
    assert(probe_swap_thread(note, sizeof(note)));
    assert(!b.errors && !b.error[0]);
    assert(thread_switches == XB_SWAP_SAMPLES + 1);
    assert(first_switches == 3 && clears == 2 + XB_SWAP_SAMPLES + 1);
    assert(!((thread_switches + first_switches) & 1));
    assert(!strncmp(note, "200 switches by a second thread: period med ", 44));
    assert(strstr(note, "% (min ") && strstr(note, " CPUs"));
    assert(strlen(note) < sizeof(note) - 1);
    printf("%s\n", note);

    /* An XGL error during a switch ends the probe, with the thread stopped. */
    reset();
    fail_at_switch = 5;
    assert(!probe_swap_thread(note, sizeof(note)));
    assert(thread_switches == 5 && b.failure == XB_FAILURE_API);
    assert(!strcmp(b.error, "mock switch error"));

    /* A single-buffered window cannot switch at all. */
    reset();
    b.buffers = 1;
    assert(!probe_swap_thread(note, sizeof(note)));
    assert(b.failure == XB_FAILURE_UNSUPPORTED && !thread_switches && !clears);

    /* A cancelled run starts no thread and issues no switch. */
    reset();
    cancel = 1;
    assert(!probe_swap_thread(note, sizeof(note)));
    assert(!thread_switches);
    puts("native thread contract tests passed");
    return 0;
}
