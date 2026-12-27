// The render job's command lists and frees from another thread (runtime/render_lists.c): the game's functions are
// stand-ins that note what was called, and "another thread" is mostly this one with in_job put down; one free comes
// from a real second thread, so that in_job has to be per thread.
#include "../runtime/render_lists.c"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum { JOB_THREAD = 1, MAIN_THREAD, GRAPHICS_THREAD };
static int thread = MAIN_THREAD, locked, fails, checks, open_list, frees_in_job, frees_after_close;
static char trace[4096];
static uint64_t next_free = 100, last_made;
static int made, disordered, job_sets, free_at_unlock, in_injection;

static void check(int ok, const char *what) {
    checks++;
    if (!ok) fails++, printf("FAIL %s; trace: %s\n", what, trace);
}
static void note(const char *fmt, ...) {
    size_t n = strlen(trace);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(trace + n, sizeof trace - n, fmt, ap);
    va_end(ap);
}

// A free as the game's main thread makes it, through the hooked entry.
static void main_thread_frees(uint64_t resource) {
    Cpu c = {0};
    int was = in_job, who = thread;
    in_job = 0, thread = MAIN_THREAD;
    c.x[0] = resource;
    if (!rt_render_list_free(&c)) note("[main recorded %d]", (int)resource);
    check(c.x[0] == resource, "the caller's registers are kept");
    in_job = was, thread = who;
}

static void job(Cpu *c) {
    for (int list = 0; list < 2; list++) {
        rt_render_list_open(c);
        open_list = 1;
        note("(");
        for (int i = 0; i < frees_in_job; i++) main_thread_frees(next_free++);
        note("job");
        rt_render_list_close(c);
        open_list = 0;
        note(")");
        for (int i = 0; i < frees_after_close; i++) main_thread_frees(next_free++);
    }
}

uint64_t rt_call(Cpu *c, uint64_t f, int n, ...) {
    if (n) {
        va_list ap;
        va_start(ap, n);
        c->x[0] = va_arg(ap, uint64_t);
        va_end(ap);
    }
    check(!locked, "no lock is held while game code runs");
    if (f == F_JOB) job(c);
    else if (f == F_THREAD) c->x[0] = (uint64_t)thread;
    else if (f == F_GRAPHICS_KIND) c->x[0] = 3;
    else if (f == F_THREAD_OF_KIND) c->x[0] = c->x[0] == 3 ? GRAPHICS_THREAD : 0;
    else if (f == F_FREE_NOW) note("now%d ", (int)c->x[0]);
    else if (f == F_FREE) {
        made++;
        if (c->x[0] != last_made + 1) disordered++;
        last_made = c->x[0];
        check(in_job && !rt_render_list_free(c), "the job's own free runs the game's recorder");
        check(open_list, "a free is recorded only with a list open");
        note(" rec%d", (int)c->x[0]);
    } else check(0, "an unknown function");
    return c->x[0];
}
void plat_mutex_lock(PlatMutex *m) { (void)m; check(!locked, "the lock is free"); locked = 1; }
// free_at_unlock: the main thread frees once, right after that unlock of the job (counted from 1).
void plat_mutex_unlock(PlatMutex *m) {
    (void)m;
    check(locked, "the lock was taken");
    locked = 0;
    if (in_injection || !in_job || ++job_sets != free_at_unlock) return;
    in_injection = 1;
    main_thread_frees(next_free++);
    in_injection = 0;
}
void plat_yield(void) {}
void plat_sleep_ms(uint32_t ms) { (void)ms; }
uint64_t plat_now_ns(void) { return 0; }
int kern_core_away(void) { return 0; }
void kern_core_back(int *away) { (void)away; }
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal(const char *fmt, ...) { printf("FATAL %s\n", fmt); exit(1); }
int test_key_set(const char *key) { (void)key; return 0; }
const char *test_key(const char *key) { (void)key; return NULL; }

static void *second_thread(void *arg) {
    Cpu c = {0};
    c.x[0] = 9;
    check(rt_render_list_free(&c) == 1, "the hook took the second thread's free");
    return arg;
}

static void run_job(void) {
    Cpu c = {0};
    trace[0] = 0;
    thread = JOB_THREAD;
    check(rt_render_job(&c) == 1, "the hook ran the job");
    thread = MAIN_THREAD;
}

int main(void) {
    main_thread_frees(7);
    check(!strcmp(trace, "now7 "), "without a job the free is made at once");

    Cpu c = {0};
    thread = GRAPHICS_THREAD;
    check(!rt_render_list_free(&c), "the graphics thread's free is left to the game");
    thread = MAIN_THREAD;

    run_job();
    check(!strcmp(trace, "(job)(job)"), "a job without frees");

    frees_in_job = 2;
    run_job();
    check(!strcmp(trace, "(job rec100 rec101)(job rec102 rec103)"),
          "frees are recorded by the job, in order, at the close");

    frees_in_job = 0, frees_after_close = 2, next_free = 200;
    run_job();
    check(!strcmp(trace, "(job)now200 now201 (job)now202 now203 "), "with no list open the game's own direct free, job or not");

    trace[0] = 0;
    main_thread_frees(8);
    check(!strcmp(trace, "now8 "), "after the job a free is made at once again");

    frees_in_job = 300, frees_after_close = 0, next_free = 1000;
    made = disordered = 0, last_made = 999;
    run_job();
    check(made == 600 && !disordered && last_made == 1599, "a queue that grows loses nothing and keeps the order");
    check(!n_frees && !frees, "the queue is empty after the job");

    frees_in_job = 1, next_free = 2000;
    run_job();
    check(!strcmp(trace, "(job rec2000)(job rec2001)"), "a queue of one");

    // the job's unlocks: one per open and close of its two lists
    for (int at = 1; at <= 4; at++) {
        frees_in_job = 0, next_free = 3000 + (uint64_t)at, job_sets = 0, free_at_unlock = at;
        run_job();
        char id[8];
        snprintf(id, sizeof id, "%d", 3000 + at);
        const char *first = strstr(trace, id);
        check(job_sets >= 4, "the job took its lock at every step");
        check(first && !strstr(first + 1, id), "a free at any step of a list is made once");
        check(!n_frees && !frees, "and none waits for the next job");
    }
    // one free waits, and another comes right after the close has taken the queue: the list is still open
    frees_in_job = 1, next_free = 4000, job_sets = 0, free_at_unlock = 2;
    run_job();
    check(!strcmp(trace, "(job rec4000 rec4001)(job rec4002)"), "a free during the close goes into the same list");
    free_at_unlock = 0;

    pthread_t other;
    trace[0] = 0, in_job = 1, list_open = 1, thread = MAIN_THREAD;
    check(!pthread_create(&other, NULL, second_thread, NULL) && !pthread_join(other, NULL), "a second thread ran");
    check(n_frees == 1 && frees[0] == 9 && !trace[0], "a free from a real second thread waits while a list is open");
    in_job = list_open = 0;

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
