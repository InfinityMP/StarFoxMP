// The mod's log: <mod_dir>/starfoxmp.log, new at each start, flushed per line (a crash keeps everything before it).
// sfmp_log also goes to the runtime's recomp_run.log, which the launcher's bug report collects.
#include "sfmp.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
static SRWLOCK g_lock = SRWLOCK_INIT;
#define LOCK() AcquireSRWLockExclusive(&g_lock)
#define UNLOCK() ReleaseSRWLockExclusive(&g_lock)
#else
#include <pthread.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK() pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
#endif

static FILE *g_file;

void sfmp_log_open(void) {
    if (g_file || !g_api || !g_api->mod_dir) return;
    char path[1024];
    // instance N > 1 of the runtime (RECOMP_INSTANCE) keeps its own log next to the first's: starfoxmp-N.log
    const char *inst = g_api->cfg_get ? g_api->cfg_get("RECOMP_INSTANCE") : NULL;
    int n = inst ? atoi(inst) : 0;
    if (n > 1) snprintf(path, sizeof path, "%s/starfoxmp-%d.log", g_api->mod_dir, n);
    else snprintf(path, sizeof path, "%s/starfoxmp.log", g_api->mod_dir);
    g_file = fopen(path, "w");
}

void sfmp_log_close(void) {
    LOCK();
    if (g_file) fclose(g_file);
    g_file = NULL;
    UNLOCK();
}

static volatile long g_lines;   // lines written (the frame-hitch report says how many fell in a slow frame)
unsigned sfmp_log_lines(void) { return (unsigned)g_lines; }

static void vwrite(int runtime, const char *fmt, va_list ap) {
    char line[2048];
    static int prof = -2;   // the time spent here, for the frame-hitch report (prof.c)
    if (prof == -2) prof = prof_id(PROF_LOG);
    ProfScope timed = prof_enter(prof);
    g_lines++;
    vsnprintf(line, sizeof line, fmt, ap);
    if (runtime && g_api && g_api->log) g_api->log("%s", line);
    LOCK();
    if (g_file) {
        uint64_t ticks = 0, ns = 0;
        if (g_api && g_api->game_clock && g_api->size > offsetof(SarPluginApi, game_clock)) g_api->game_clock(&ticks, &ns);
        fprintf(g_file, "[%10.3f] %s\n", (double)ns / 1e9, line);
        fflush(g_file);
    }
    UNLOCK();
    prof_leave(&timed, 0);
}

void sfmp_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vwrite(1, fmt, ap);
    va_end(ap);
}

void sfmp_trace(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vwrite(0, fmt, ap);
    va_end(ap);
}
