// Where a slow frame's time went: the time spent inside the mod's functions, per thread, for the frame-hitch report.
//
// Every function the mod installs in the game (override_symbol, override_address) runs through one of this file's
// trampolines (prof_wrap), which times it: two reads of the host's clock a call, added to the calling thread's own
// table, so the cost is the same with or without a hitch and needs no setting. A blocking call the mod makes on the
// game's behalf (a poll with a timeout, a blocking recv or connect, a name lookup, the wait for the seat's ticket) is
// marked with prof_wait_begin / prof_wait_end, and shows as the "waiting" part of the function it happened in.
// The frame thread's hook (online.c's hitch_frame) calls prof_frame once a frame: it empties the tables, into a text
// when the frame was slow.
//
// What the numbers are:
//   - a call counts in the frame it returns in, with its whole duration: a thread that waits in poll for a second
//     (gRPC's poller) shows one second in one frame. The frame thread's own line cannot exceed the frame;
//   - a function's time includes what it calls: the game's own code where it passes the call on (call_original) and
//     the log lines it writes. Log writes are also summed on their own;
//   - a call that comes back on another thread (a fiber the game moved) is not counted. nn::os::SwitchToFiber is not
//     timed at all: it "returns" when the fiber is resumed.
#include "sfmp.h"
#include "common/plat.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#ifndef _WIN32
#include <time.h>
#endif

enum {
    PROF_ENTRIES = 512,     // timed functions (one trampoline each)
    PROF_THREADS = 48,      // threads with a table of their own; the rest share one
    PROF_SHARED = PROF_THREADS,
    PROF_FRAME = PROF_THREADS + 1,   // the frame thread's, should it come after all the others
    PROF_TABLES = PROF_THREADS + 2,
    PROF_TOP = 5,           // functions listed per thread
    PROF_OTHERS = 3,        // threads listed besides the frame thread
};

uint64_t prof_ticks(void) {
#ifdef _WIN32
    LARGE_INTEGER n;
    QueryPerformanceCounter(&n);
    return (uint64_t)n.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}
double prof_ms(uint64_t ticks) {
#ifdef _WIN32
    static double per;
    if (per == 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        per = 1000.0 / (double)f.QuadPart;
    }
    return (double)ticks * per;
#else
    return (double)ticks / 1e6;
#endif
}

// ---- the timed functions ---------------------------------------------------------------------------------------------
typedef struct { const char *name, *tag; SarGuestFn fn; } Entry;
static Entry g_entries[PROF_ENTRIES];
static atomic_int g_count;
static atomic_flag g_reg = ATOMIC_FLAG_INIT;

// the entry of (name, fn), made when new; -1 when the table is full
static int entry(const char *name, const char *tag, SarGuestFn fn) {
    while (atomic_flag_test_and_set(&g_reg)) {}
    int n = atomic_load(&g_count), id = -1;
    for (int i = 0; i < n && id < 0; i++)
        if (g_entries[i].fn == fn && !strcmp(g_entries[i].name, name)) id = i;
    if (id < 0 && n < PROF_ENTRIES) {
        g_entries[n].name = name;
        g_entries[n].tag = tag;
        g_entries[n].fn = fn;
        id = n;
        atomic_store(&g_count, n + 1);
    }
    atomic_flag_clear(&g_reg);
    return id;
}
int prof_id(const char *name) { return entry(name, NULL, NULL); }

// ---- the threads' tables ---------------------------------------------------------------------------------------------
typedef struct {
    atomic_uint calls;
    atomic_ullong ticks, wait, longest, caller;   // caller: x30 of the longest call (0: not a guest call)
} Cell;
typedef struct {
    atomic_ulong os_id;
    atomic_int dirty;   // something was added since the last prof_frame
    Cell cells[PROF_ENTRIES];
} Table;
static Table g_tables[PROF_TABLES];
static atomic_int g_nthreads;
static _Atomic(Table *) g_frame_table;
static _Thread_local Table *t_table;
static _Thread_local uint64_t t_waited;   // this thread's time in prof_wait_begin..end so far

static Table *table(void) {
    Table *t = t_table;
    if (t) return t;
    int i = atomic_fetch_add(&g_nthreads, 1);
    if (i >= PROF_THREADS) {
        atomic_store(&g_nthreads, PROF_THREADS);
        i = PROF_SHARED;
    } else {
        atomic_store(&g_tables[i].os_id, plat_thread_id());
    }
    return t_table = &g_tables[i];
}

ProfScope prof_enter(int id) {
    ProfScope s = {id, NULL, 0, 0};
    if (id < 0) return s;
    s.table = table();
    s.waited = t_waited;
    s.start = prof_ticks();
    return s;
}
void prof_leave(const ProfScope *s, uint64_t caller) {
    if (s->id < 0) return;
    uint64_t dt = prof_ticks() - s->start;
    Table *t = table();
    if (t != s->table) return;   // resumed on another thread
    uint64_t w = t_waited - s->waited;
    if (w > dt) w = dt;
    Cell *c = &t->cells[s->id];
    atomic_fetch_add_explicit(&c->calls, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&c->ticks, dt, memory_order_relaxed);
    if (w) atomic_fetch_add_explicit(&c->wait, w, memory_order_relaxed);
    if (dt >= atomic_load_explicit(&c->longest, memory_order_relaxed)) {
        atomic_store_explicit(&c->longest, dt, memory_order_relaxed);
        atomic_store_explicit(&c->caller, caller, memory_order_relaxed);
    }
    if (!atomic_load_explicit(&t->dirty, memory_order_relaxed)) atomic_store(&t->dirty, 1);
}
uint64_t prof_wait_begin(void) { return prof_ticks(); }
void prof_wait_end(uint64_t began) { t_waited += prof_ticks() - began; }

// ---- the trampolines: the runtime passes an override no user data, so the entry is in the function ---------------------
static void timed(int i, SarCpu *c) {
    uint64_t caller = c->x[30];
    ProfScope s = prof_enter(i);
    g_entries[i].fn(c);
    prof_leave(&s, caller);
}
#define T(H, A, B) static void t_##H##A##B(SarCpu *c) { timed(0x##H##A##B, c); }
#define ROW(H, A) T(H, A, 0) T(H, A, 1) T(H, A, 2) T(H, A, 3) T(H, A, 4) T(H, A, 5) T(H, A, 6) T(H, A, 7) \
                  T(H, A, 8) T(H, A, 9) T(H, A, a) T(H, A, b) T(H, A, c) T(H, A, d) T(H, A, e) T(H, A, f)
#define PAGE(H) ROW(H, 0) ROW(H, 1) ROW(H, 2) ROW(H, 3) ROW(H, 4) ROW(H, 5) ROW(H, 6) ROW(H, 7) \
                ROW(H, 8) ROW(H, 9) ROW(H, a) ROW(H, b) ROW(H, c) ROW(H, d) ROW(H, e) ROW(H, f)
PAGE(0) PAGE(1)
#undef T
#define T(H, A, B) t_##H##A##B,
static const SarGuestFn kTimed[PROF_ENTRIES] = {PAGE(0) PAGE(1)};
#undef T
#undef ROW
#undef PAGE
_Static_assert(PROF_ENTRIES == 0x200, "one trampoline per entry");

SarGuestFn prof_wrap(const char *name, const char *tag, SarGuestFn fn) {
    if (!name || !fn) return fn;
    int id = entry(name, tag, fn);
    return id < 0 ? fn : kTimed[id];
}

// ---- the report ------------------------------------------------------------------------------------------------------
// "_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE" -> "nn::account::GetNickname"; any other name (a C name,
// a template's, a destructor's) as it is, cut to the room.
static void pretty(char *out, size_t cap, const char *name) {
    const char *p = name;
    size_t o = 0;
    int parts = 0;
    if (!strncmp(p, "_ZN", 3)) {
        p += 3;
        if (*p == 'K') p++;
        while (*p >= '1' && *p <= '9') {
            size_t len = 0;
            while (*p >= '0' && *p <= '9') len = len * 10 + (size_t)(*p++ - '0');
            if (strlen(p) < len || o + len + 3 >= cap) { parts = 0; break; }
            if (parts++) { out[o++] = ':'; out[o++] = ':'; }
            memcpy(out + o, p, len);
            o += len;
            p += len;
        }
        if (parts && *p == 'E') { out[o] = 0; return; }
    }
    snprintf(out, cap, "%s", name);
}

typedef struct { int id; unsigned calls; uint64_t ticks, wait, longest, caller; } Row;
typedef struct { Table *t; uint64_t ticks, wait; unsigned calls; Row rows[PROF_TOP]; int nrows; } Line;

// Empties t into l (NULL: only emptied); the log's own entry goes to *log_ticks instead.
static void drain(Table *t, int n, int log_id, Line *l, uint64_t *log_ticks) {
    if (l) { memset(l, 0, sizeof *l); l->t = t; }
    for (int i = 0; i < n; i++) {
        Cell *c = &t->cells[i];
        if (!atomic_load_explicit(&c->calls, memory_order_relaxed)) continue;
        Row r = {i, atomic_exchange(&c->calls, 0), atomic_exchange(&c->ticks, 0), atomic_exchange(&c->wait, 0),
                 atomic_exchange(&c->longest, 0), atomic_load(&c->caller)};
        if (!l) continue;
        if (i == log_id) { *log_ticks += r.ticks; continue; }
        l->ticks += r.ticks;
        l->wait += r.wait;
        l->calls += r.calls;
        int at = l->nrows;
        while (at > 0 && l->rows[at - 1].ticks < r.ticks) at--;
        if (at >= PROF_TOP) continue;
        if (l->nrows < PROF_TOP) l->nrows++;
        for (int k = l->nrows - 1; k > at; k--) l->rows[k] = l->rows[k - 1];
        l->rows[at] = r;
    }
}

static size_t put(char *out, size_t cap, size_t o, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static size_t put(char *out, size_t cap, size_t o, const char *fmt, ...) {
    if (o + 1 >= cap) return o;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + o, cap - o, fmt, ap);
    va_end(ap);
    if (n < 0) return o;
    return o + (size_t)n >= cap ? cap - 1 : o + (size_t)n;
}

static size_t put_line(char *out, size_t cap, size_t o, const Line *l, const char *who) {
    o = put(out, cap, o, "%s", who);
    if (l->t - g_tables < PROF_THREADS) o = put(out, cap, o, " %lu", (unsigned long)atomic_load(&l->t->os_id));
    if (!l->calls) return put(out, cap, o, ": no time in the mod's functions\n");
    o = put(out, cap, o, ": %.1f ms in %u calls of the mod's functions (%.1f ms waiting):", prof_ms(l->ticks), l->calls,
            prof_ms(l->wait));
    for (int i = 0; i < l->nrows; i++) {
        const Row *r = &l->rows[i];
        const Entry *e = &g_entries[r->id];
        char name[72];
        pretty(name, sizeof name, e->name);
        o = put(out, cap, o, "%s %s%s%s%s x%u %.1f ms (longest %.1f", i ? ";" : "", name, e->tag ? " [" : "",
                e->tag ? e->tag : "", e->tag ? "]" : "", r->calls, prof_ms(r->ticks), prof_ms(r->longest));
        if (r->wait) o = put(out, cap, o, ", waiting %.1f", prof_ms(r->wait));
        if (r->caller) o = put(out, cap, o, ", caller %#llx", (unsigned long long)r->caller);
        o = put(out, cap, o, ")");
    }
    return put(out, cap, o, "\n");
}

size_t prof_frame(char *out, size_t cap) {
    static Line frame_line, lines[PROF_OTHERS], one;   // the frame thread only
    Table *me = table();
    if (me == &g_tables[PROF_SHARED]) me = t_table = &g_tables[PROF_FRAME];
    atomic_store(&g_frame_table, me);
    int n = atomic_load(&g_count), log_id = -1, nlines = 0, more = 0;
    uint64_t log_all = 0, log_frame = 0, more_ticks = 0;
    if (!out || !cap) out = NULL;
    if (out)
        for (int i = 0; i < n && log_id < 0; i++)
            if (!g_entries[i].fn && !strcmp(g_entries[i].name, PROF_LOG)) log_id = i;
    memset(&frame_line, 0, sizeof frame_line);
    frame_line.t = me;
    for (int k = 0; k < PROF_TABLES; k++) {
        Table *t = &g_tables[k];
        if (!atomic_load_explicit(&t->dirty, memory_order_relaxed)) continue;
        atomic_store(&t->dirty, 0);
        if (!out) { drain(t, n, -1, NULL, NULL); continue; }
        uint64_t log_ticks = 0;
        if (t == me) {
            drain(t, n, log_id, &frame_line, &log_ticks);
            log_frame = log_ticks;
        } else {
            drain(t, n, log_id, &one, &log_ticks);
            int at = nlines;
            while (at > 0 && lines[at - 1].ticks < one.ticks) at--;
            if (prof_ms(one.ticks) < 1.0 || at >= PROF_OTHERS) {   // too little to list, or less than those listed
                if (one.calls) { more++; more_ticks += one.ticks; }
            } else {
                if (nlines == PROF_OTHERS) { more++; more_ticks += lines[nlines - 1].ticks; }
                else nlines++;
                for (int j = nlines - 1; j > at; j--) lines[j] = lines[j - 1];
                lines[at] = one;
            }
        }
        log_all += log_ticks;
    }
    if (!out) return 0;
    size_t o = 0;
    out[0] = 0;
    o = put(out, cap, o, "log writes: %.1f ms (%.1f ms on the frame thread)\n", prof_ms(log_all), prof_ms(log_frame));
    o = put_line(out, cap, o, &frame_line, "frame thread");
    for (int i = 0; i < nlines; i++)
        o = put_line(out, cap, o, &lines[i], lines[i].t - g_tables < PROF_THREADS ? "thread" : "the other threads");
    if (more) o = put(out, cap, o, "%d more thread%s: %.1f ms\n", more, more == 1 ? "" : "s", prof_ms(more_ticks));
    return o;
}
