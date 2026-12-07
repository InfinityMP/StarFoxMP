// Vendored from MKWMP 7d3682a (native/probe/src/online/bugreport.h) by native/vendor_mkwmp.py; do not edit here.
// The old launcher's "Found a Bug?" and its performance log, in the mod (Options > Support: ui/page_support.c).
//
// The report: one zip, on the Desktop (else in mkw-recomp's logs folder), named mkwmp-bug-<UTC time>.zip, with
//   report.txt     what the GitHub issue says (versions, system, time, Debug mode and Performance log)
//   system.txt     the same facts, one per line
//   mkwmp.log      the mod's log of this session (flushed first in the game)
//   mkw-recomp/    logs/mkw.log and its older copies, launcher.log, setup.log, warm.log, mkw.ini, setup-state.json
//   crash/         mkwmp-crash.log and the newest crash dumps, with every secret overwritten
//   perf/          the performance log's files (logs/perf: the runtime's frame-time trace and slow-frame dumps)
//   index.txt      every file, its size, and what was left out to stay under GitHub's 25 MB
// Text files are redacted: the PIN wherever it appears, the value after "pin", "ticket", "token", "password",
// "secret", "authorization", "bearer" or "cookie", and the account's name in folder paths. Then the new-issue page of
// the bug form opens with the versions, the platform and the time filled in, asking for the zip.
//
// The performance log: lines in mkw.ini, between "# mkwmp: performance log" and "# mkwmp: end", that the runtime reads
// at the next start: trace = perf (frame timings in logs/mkw.log every second; left out when mkw.ini sets trace
// itself), profile = <game>/logs/perf/run.prof and profile_slow = 50 (for each frame of 50 ms or more, what every
// thread did in the half second before it). Turned off, the lines go and the rest of the file is untouched.
#ifndef SFMP_BUGREPORT_H
#define SFMP_BUGREPORT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *mod_dir;                                  // mods/mkwmp: its mkwmp.log
    const char *mod_version, *recomp_version;
    const char *network;                                  // "Nextendo Network", "MKWMP server <address>" or ""
    const char *secrets[4];                               // the PIN... (NULL or shorter than 4: none)
    int debug_mode, perf_log, in_game;
} BugReportIn;

typedef struct {
    int ok;                 // the zip was written
    char zip[1024];         // its path
    int on_desktop;
    char url[2048];         // the GitHub issue to open (also when the zip could not be written)
    char why[256];          // when not ok: why
    int files, left_out;
    uint64_t bytes;
} BugReportOut;

enum { BUGREPORT_BUDGET = 24000000 };   // GitHub takes attachments up to 25 MB

// Writes the zip and fills out. Slow (reads and compresses some megabytes): a worker's job, never the UI's or the
// game's thread. game_dir: mkw-recomp's folder (NULL: the executable's).
void bugreport_make(const BugReportIn *in, const char *game_dir, BugReportOut *out);

// The redaction of a text, in place (same length): the tests'.
void bugreport_redact(char *text, size_t n, const char *const *secrets, int n_secrets, const char *user);
// The new-issue link for a zip named zip_name (bug form, versions, platform, time): the tests'.
void bugreport_url(const BugReportIn *in, const char *zip_name, const char *utc_time, char *out, size_t cap);

// ---- the performance log (mkw.ini at game_dir; NULL: the executable's folder)
int perflog_state(const char *game_dir);           // 1 on, 0 off, -1 no mkw.ini to read
int perflog_set(const char *game_dir, int on);     // 1 done
// At a game start with the log on: the files of earlier runs in logs/perf go (each run's dumps are named by frame).
void perflog_fresh(const char *game_dir);

// ---- StarFoxMP (native/vendor_mkwmp.py, patch_bugreport_h): the runtime's own files
// MKWMP fixes them to mkw-recomp's (logs/mkw.log, mkw.1-4.log, launcher.log, setup.log, warm.log, mkw.ini,
// setup-state.json; the performance log's lines in mkw.ini). Here they are a setting; the default is
// SpaceAnimalsRecomp's: recomp_run.log, then recomp_run_precedent.log (the run before, kept by its launcher)
// and preparation.log while they fit, in the folder the runtime reports (log_dir; default the game's), and
// recomp.ini; no performance log (that runtime reads no such lines: perflog_state says -1, perflog_set 0).
typedef struct {
    const char *log_dir;               // the logs' folder: absolute, or under game_dir; NULL or "": game_dir
    const char *const *logs;           // in log_dir, always taken; NULL-terminated (the first: the one to attach)
    const char *const *old_logs;       // in log_dir, taken while they fit; NULL-terminated
    const char *const *game_files;     // in game_dir, always taken; NULL-terminated
    const char *settings;              // the settings file in game_dir that holds the performance log's lines
    int perf_log;                      // 1: the runtime reads them (mkw-recomp's trace, profile, profile_slow)
} BugReportRuntime;
// rt is copied; its strings and lists must outlive the reports. NULL: SpaceAnimalsRecomp's. Call it before
// any report or performance-log call, not during one.
void bugreport_set_runtime(const BugReportRuntime *rt);

#endif
