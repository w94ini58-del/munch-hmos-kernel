/* Minimal libffrt.so replacement for musl userland (K40S HMOS bring-up)
 * Implements only the 19 ffrt_* entry points referenced by hilogd,
 * libressched_client.z.so and libipc_single.z.so, on top of musl pthreads.
 * Build: aarch64-linux-gnu-gcc -shared -fPIC -nostdlib -O2 -o libffrt.so ffrt-shim.c
 */
typedef unsigned long usize;
typedef unsigned long long u64;
typedef long long i64;
typedef unsigned int u32;
typedef int i32;
typedef char i8;

/* ---- libc prototypes (musl at runtime) ---- */
extern void *malloc(usize);
extern void *calloc(usize, usize);
extern int pthread_mutex_init(void *, const void *);
extern int pthread_mutex_lock(void *);
extern int pthread_mutex_unlock(void *);
extern int pthread_mutex_trylock(void *);
extern int pthread_mutex_destroy(void *);
extern int pthread_cond_init(void *, const void *);
extern int pthread_cond_wait(void *, void *);
extern int pthread_cond_timedwait(void *, void *, const void *);
extern int pthread_cond_broadcast(void *);
extern int pthread_cond_signal(void *);
extern int pthread_cond_destroy(void *);
extern int pthread_create(usize *, const void *, void *(*)(void *), void *);
extern int pthread_detach(usize);
extern usize pthread_self(void);
extern int nanosleep(const void *, void *);

#define OBJ_BYTES 96          /* >= sizeof(pthread_mutex_t)/sizeof(pthread_cond_t) in musl */
#define NEEDED 1

typedef struct { u64 x[OBJ_BYTES / 8]; } obj_t;

/* opaque handles: first 8 bytes of the caller object hold a pointer */
static void *get_or_make(void **slot, int is_cond)
{
    void *p = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (p) return p;
    obj_t *n = (obj_t *)calloc(1, sizeof(obj_t));
    if (!n) return 0;
    if (is_cond) pthread_cond_init(n, 0); else pthread_mutex_init(n, 0);
    void *expect = 0;
    if (!__atomic_compare_exchange_n(slot, &expect, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* lost the race: someone else installed one; free ours */
        return expect;
    }
    return n;
}

/* ---------------- mutex ---------------- */
void ffrt_mutex_init(void *m, const void *attr) { (void)attr; get_or_make((void **)m, 0); }
int ffrt_mutex_lock(void *m) { void *p = get_or_make((void **)m, 0); return p ? pthread_mutex_lock(p) : -1; }
int ffrt_mutex_unlock(void *m) { void *p = get_or_make((void **)m, 0); return p ? pthread_mutex_unlock(p) : -1; }
int ffrt_mutex_trylock(void *m) { void *p = get_or_make((void **)m, 0); return p ? pthread_mutex_trylock(p) : -1; }
int ffrt_mutex_destroy(void *m) { (void)m; return 0; }
int ffrt_mutex_lock_wait(void *m, u32 t) { (void)t; return ffrt_mutex_lock(m); }
int ffrt_mutex_unlock_wake(void *m) { return ffrt_mutex_unlock(m); }

/* ---------------- cond ---------------- */
void ffrt_cond_init(void *c, const void *attr) { (void)attr; get_or_make((void **)c, 1); }
int ffrt_cond_wait(void *c, void *m)
{
    void *pc = get_or_make((void **)c, 1), *pm = get_or_make((void **)m, 0);
    if (!pc || !pm) return -1;
    return pthread_cond_wait(pc, pm);
}
int ffrt_cond_timedwait(void *c, void *m, const void *ts)
{
    void *pc = get_or_make((void **)c, 1), *pm = get_or_make((void **)m, 0);
    if (!pc || !pm) return -1;
    return pthread_cond_timedwait(pc, pm, ts);
}
int ffrt_cond_signal(void *c) { void *p = get_or_make((void **)c, 1); return p ? pthread_cond_signal(p) : -1; }
int ffrt_cond_broadcast(void *c) { void *p = get_or_make((void **)c, 1); return p ? pthread_cond_broadcast(p) : -1; }
int ffrt_cond_destroy(void *c) { (void)c; return 0; }

/* ---------------- task attr (opaque, we only stash the delay) ---------------- */
void ffrt_task_attr_init(void *a) { *(u64 *)a = 0; }
void ffrt_task_attr_destroy(void *a) { (void)a; }
void ffrt_task_attr_set_name(void *a, const char *n) { (void)a; (void)n; }
void ffrt_task_attr_set_qos(void *a, int q) { (void)a; (void)q; }
void ffrt_task_attr_set_delay(void *a, u64 us) { (void)a; (void)us; }
void ffrt_task_attr_set_timeout(void *a, u64 us) { (void)a; (void)us; }

/* ---------------- tiny async task pool ---------------- */
#define QN 256
typedef struct { void *fn; } job_t;
static job_t q[QN];
static volatile int qh, qt;
static volatile int started;
static void *pool_slot[8];   /* unused, keeps obj_t referenced */

static void queue_push(void *fn)
{
    int t = qt;
    q[t % QN].fn = fn;
    __atomic_store_n(&qt, t + 1, __ATOMIC_RELEASE);
}
static void *worker(void *arg)
{
    (void)arg;
    int seen = __atomic_load_n(&qt, __ATOMIC_ACQUIRE);
    for (;;) {
        int h = __atomic_load_n(&qh, __ATOMIC_ACQUIRE);
        int t = __atomic_load_n(&qt, __ATOMIC_ACQUIRE);
        if (h == t) { /* idle spin with short sleep */
            struct { i64 s; i64 ns; } ts = { 0, 2000000 };
            nanosleep(&ts, 0);
            continue;
        }
        job_t *j = &q[h % QN];
        void *fn = j->fn;
        __atomic_store_n(&qh, h + 1, __ATOMIC_RELEASE);
        if (fn) {
            /* ffrt_function_header_t: { void (*exec)(void*); void (*destroy)(void*); } */
            void **hdr = (void **)fn;
            void (*exec)(void *) = (void (*)(void *))hdr[0];
            if (exec) exec(fn);
        }
        (void)seen;
    }
    return 0;
}
static void pool_start(void)
{
    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE)) return;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&started, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    for (int i = 0; i < 2; i++) {
        usize th;
        if (pthread_create(&th, 0, worker, 0) == 0) pthread_detach(th);
    }
}
void *ffrt_alloc_auto_managed_function_storage_base(int kind)
{
    (void)kind;
    return calloc(1, 128);
}
void ffrt_submit_base(void *fn, const void *in, const void *out, const void *attr)
{
    (void)in; (void)out; (void)attr;
    if (!fn) return;
    pool_start();
    queue_push(fn);
}
/* ---------------- misc ---------------- */
u64 ffrt_this_task_get_id(void) { return (u64)pthread_self(); }
void ffrt_this_task_set_legacy_mode(int on) { (void)on; }
int ffrt_timer_start(int qos, u64 timeout, void *data, void *cb, void *user, int repeat)
{
    (void)qos; (void)timeout; (void)data; (void)cb; (void)user; (void)repeat;
    return 0;
}
int ffrt_this_task_update_active(int q) { (void)q; return 0; }

/* libbacktrace_local.so 需要（BIND_NOW，缺了会直接 127） */
void *ffrt_get_current_coroutine_stack(void) { return 0; }
