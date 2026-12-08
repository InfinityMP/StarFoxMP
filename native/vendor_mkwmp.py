#!/usr/bin/env python3
"""Copy MKWMP's game-independent C modules (and their tests) into StarFoxMP, renamed to StarFoxMP.

    python native/vendor_mkwmp.py [--mkwmp PATH] [--check]

Reads a fixed list of files from MKWMP's native/probe/ at its HEAD commit (`git show HEAD:...`, so a dirty working
tree there changes nothing), and writes them under native/src/common/ and native/tests/common/ with their relative
layout kept. Each file gets one first line naming the MKWMP commit, then:

  1. StarFoxMP's patch hooks (PATCHES below): a function per file for what renaming cannot fix (mkw-recomp's file
     names, MKWMP's UI headers, tests of UI pages). Each replacement is explicit, anchored on MKWMP's own text, and
     fails loudly when its anchor is not there (MKWMP changed: look at the hook again).
  2. The product-identity table (SUBSTITUTIONS below), in order, on string literals and identifiers (C comments are
     left as MKWMP wrote them; a Python file is renamed whole). Every count is printed per file.
  3. Tests only: their includes "../src/..." become "../../src/common/...".

The vendored files are MKWMP's: never edit them here. Change MKWMP, or a hook, and run this again. Re-running with the
same MKWMP commit writes identical files. --check writes nothing and exits 1 when the tree differs from what this would
write (a changed, missing or extra file).

Every #include "..." of a vendored file must be vendored too or removed by a hook: the run stops otherwise. Not
vendored: the UI (ui/*, ingame/*, Dear ImGui), the PS5 and mbedTLS platform files (plat_*_ps5.c, plat_tls_mbedtls.c),
the updater's shell script (mkwmp-updater.sh: mkw-recomp's install layout; Linux gets the program too).

The updater program (updater/updater.c) is vendored with the largest hook, patch_updater_c: StarFoxMP's release key
from the build, SpaceAnimalsRecomp's layout (no runtime of a fixed name, no runtime.pin), the release host of
SFMP_UPDATE_API. native/build_plugin.py builds it into the mod's folder as starfoxmp-updater(.exe).
"""
import argparse
import pathlib
import re
import shutil
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
DEFAULT_MKWMP = HERE.parent.parent / "mkwmp"
PROBE = "native/probe"
SRC_OUT = HERE / "src" / "common"
TESTS_OUT = HERE / "tests" / "common"

# ---- what is vendored (paths relative to native/probe/src and native/probe/tests)
SOURCES = [
    "unqual.h", "plat.h", "plat_win.c", "plat_posix.c",
    "plat_net.h", "plat_net_win.c", "plat_net_posix.c",
    "plat_http.h", "plat_http_win.c", "plat_http_posix.c",
    "plat_tls.h", "plat_tls_win.c", "plat_tls_posix.c",
    "plat_files.h", "plat_files_win.c", "plat_files_posix.c",
    "plat_secret_win.c", "plat_secret_posix.c",
    "zipw.h", "zipw.c",
    "online/core.h", "online/core.c", "online/servers.h", "online/servers.c", "online/update.h", "online/update.c",
    "online/bugreport.h", "online/bugreport.c", "online/nx_json.h", "online/nx_json.c",
    "seatapi.h", "seatapi.c",
    "updater/upd_crypto.h", "updater/upd_crypto.c", "updater/upd_semver.h", "updater/upd_semver.c",
    "updater/upd_zip.h", "updater/upd_zip.c", "updater/upd_tables.h", "updater/updater.c",
]
TESTS = ["test_zipw.c", "test_bugreport.c", "test_servers.c", "test_update.c", "fake_beholder.py"]

# MKWMP tests not ported, with the reason (build_plugin.py --test-common prints these)
SKIPPED = [
    ("tests/test_seatapi.c",
     "it runs over tests/rtapi.h (mkw-recomp's plugin API); StarFoxMP's tests/test_plugin.c covers the seat sign-in "
     "through native/src/seat.c instead"),
    ("tests/test_update.c (all but its semver part)",
     "the rest drives ui/page_about.c, ui/page_whatsnew.c and online/nextendo_auth.c through tests/fake_ui.c (MKWMP's "
     "\"ui\" extension of mkw-recomp): UI code is not vendored"),
    ("tests/test_servers.c (its test_pages)",
     "Options > Servers is ui/page_servers.c over tests/fake_ui.c: UI code is not vendored"),
    ("tests/test_updater.py",
     "it runs MKWMP's updater on mkw-recomp's install layout (mkw.exe, mkwgame.*, a pinned mkw-recomp, the shell "
     "script); StarFoxMP's tests/test_updater.py runs the vendored program on SpaceAnimalsRecomp's layout instead"),
]

# ---- the product-identity table: (pattern, replacement, regex?), applied in this order
SUBSTITUTIONS = [
    ("InfinityMP/mkwmp", "InfinityMP/starfoxmp", False),           # the repository: releases, issues
    ("/v2/mkwmp/listings", "/v2/starfoxmp/listings", False),       # the beholder's listing of this game
    ("mkwmp-mod-", "starfoxmp-mod-", False),                       # the release's package
    ("mkwmp-updater", "starfoxmp-updater", False),                 # the updater's program
    (".mkwmp-update", ".starfoxmp-update", False),                 # the updater's work folder
    ("mkwmp-bug-", "starfoxmp-bug-", False),                       # the bug report's zip
    ("mkwmp.log", "starfoxmp.log", False),                         # the mod's log
    ("libmkwmp-", "libstarfoxmp-", False),                         # the mod's side libraries on Linux
    (r"\bMKWMP_", "SFMP_", True),                                  # environment variables, macros, include guards
    (r"_MKWMP\b", "_SFMP", True),                                  # identifiers ending in the name (SERVERS_TYPED_NOT_MKWMP)
    ("mkw-recomp", "SpaceAnimalsRecomp", False),                   # the runtime's display name
    (r"\bMKWMP\b", "StarFoxMP", True),                             # the visible product name
    (r'"mkwmp"', '"starfoxmp"', False),                            # the user data folder's name, the HTTP user agent
    (r"\bmkwmp\b", "starfoxmp", True),                             # the rest of the lowercase name (files, markers)
]


def git(repo, *args):
    exe = shutil.which("git") or "git"
    return subprocess.run([exe, "-C", str(repo), *args], capture_output=True, check=True).stdout


def anchor_replace(text, old, new, name, count=1):
    """text with `old` replaced by `new`; stops the run when `old` is not there exactly `count` times."""
    found = text.count(old)
    if found != count:
        sys.exit(f"vendor_mkwmp.py: {name}: anchor found {found} times (want {count}), MKWMP changed: {old[:120]!r}")
    return text.replace(old, new)


def cut_between(text, start, end, new, name):
    """text with everything from `start` up to (not including) `end` replaced by `new`; both must be there once."""
    for a in (start, end):
        if text.count(a) != 1:
            sys.exit(f"vendor_mkwmp.py: {name}: anchor found {text.count(a)} times (want 1), MKWMP changed: {a[:120]!r}")
    i, j = text.index(start), text.index(end)
    if j < i:
        sys.exit(f"vendor_mkwmp.py: {name}: anchors out of order")
    return text[:i] + new + text[j:]


# ================================================================ StarFoxMP's patch hooks
# Each takes MKWMP's text (before the renaming) and returns StarFoxMP's. What they insert is StarFoxMP's own code.

def patch_update_c(t):
    # ui/strings.h is MKWMP's UI (its catalogs are read through mkw-recomp's "ui" extension): TR(key, English) comes
    # from native/src/common_shims.c instead, which answers the English text.
    return anchor_replace(t, '#include "../ui/strings.h"\n',
                          "// StarFoxMP (native/vendor_mkwmp.py, patch_update_c): not MKWMP's ui/strings.h; TR() is\n"
                          "// native/src/common_shims.c's: the English text.\n"
                          "const char *sfmp_common_tr(const char *key, const char *en) __attribute__((format_arg(2)));\n"
                          "#define TR(key, en) sfmp_common_tr(key, en)\n", "update.c")


def patch_plat_tls_win_c(t):
    # ghost.h is MKWMP's ghost transfers (game code); the TLS client only uses its certificate name match, which
    # native/src/common_shims.c provides (the same rules: RFC 6125 left-most "*" for one label).
    return anchor_replace(t, '#include "ghost.h"\n',
                          "// StarFoxMP (native/vendor_mkwmp.py, patch_plat_tls_win_c): not MKWMP's ghost.h (game code);\n"
                          "// the certificate name match is native/src/common_shims.c's.\n"
                          "int ghost_name_match(const char *pattern, const char *host);\n", "plat_tls_win.c")


def patch_bugreport_h(t):
    # The runtime's files become a setting (bugreport_set_runtime) instead of mkw-recomp's fixed names.
    return anchor_replace(t, "void perflog_fresh(const char *game_dir);\n\n#endif\n",
                          "void perflog_fresh(const char *game_dir);\n\n"
                          "// ---- StarFoxMP (native/vendor_mkwmp.py, patch_bugreport_h): the runtime's own files\n"
                          "// MKWMP fixes them to mkw-recomp's (logs/mkw.log, mkw.1-4.log, launcher.log, setup.log, warm.log, mkw.ini,\n"
                          "// setup-state.json; the performance log's lines in mkw.ini). Here they are a setting; the default is\n"
                          "// SpaceAnimalsRecomp's: recomp_run.log, then recomp_run_precedent.log (the run before, kept by its launcher)\n"
                          "// and preparation.log while they fit, in the folder the runtime reports (log_dir; default the game's), and\n"
                          "// recomp.ini; no performance log (that runtime reads no such lines: perflog_state says -1, perflog_set 0).\n"
                          "typedef struct {\n"
                          "    const char *log_dir;               // the logs' folder: absolute, or under game_dir; NULL or \"\": game_dir\n"
                          "    const char *const *logs;           // in log_dir, always taken; NULL-terminated (the first: the one to attach)\n"
                          "    const char *const *old_logs;       // in log_dir, taken while they fit; NULL-terminated\n"
                          "    const char *const *game_files;     // in game_dir, always taken; NULL-terminated\n"
                          "    const char *settings;              // the settings file in game_dir that holds the performance log's lines\n"
                          "    int perf_log;                      // 1: the runtime reads them (mkw-recomp's trace, profile, profile_slow)\n"
                          "} BugReportRuntime;\n"
                          "// rt is copied; its strings and lists must outlive the reports. NULL: SpaceAnimalsRecomp's. Call it before\n"
                          "// any report or performance-log call, not during one.\n"
                          "void bugreport_set_runtime(const BugReportRuntime *rt);\n\n#endif\n", "bugreport.h")


def patch_bugreport_c(t):
    name = "bugreport.c"
    t = anchor_replace(t, 'static const char kPerfEnd[] = "# mkwmp: end";\n',
                       'static const char kPerfEnd[] = "# mkwmp: end";\n\n'
                       "// StarFoxMP (native/vendor_mkwmp.py, patch_bugreport_c): the runtime's files (bugreport.h, BugReportRuntime)\n"
                       "static const char *const kSarLogs[] = {\"recomp_run.log\", NULL};\n"
                       "static const char *const kSarOldLogs[] = {\"recomp_run_precedent.log\", \"preparation.log\", NULL};\n"
                       "static const char *const kSarGame[] = {\"recomp.ini\", NULL};\n"
                       "static const BugReportRuntime kSar = {.logs = kSarLogs, .old_logs = kSarOldLogs, .game_files = kSarGame,\n"
                       "                                      .settings = \"recomp.ini\", .perf_log = 0};\n"
                       "static BugReportRuntime g_rt_set;\n"
                       "static const BugReportRuntime *g_rt = &kSar;\n\n"
                       "void bugreport_set_runtime(const BugReportRuntime *rt) {\n"
                       "    if (rt) g_rt_set = *rt, g_rt = &g_rt_set;\n"
                       "    else g_rt = &kSar;\n"
                       "}\n\n"
                       "static const char *rt_main_log(void) { return g_rt->logs && g_rt->logs[0] ? g_rt->logs[0] : \"the runtime's log\"; }\n\n"
                       "static int rt_absolute(const char *p) {\n"
                       "    return p[0] == '/' || p[0] == '\\\\' || (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':');\n"
                       "}\n", name)
    # the link's words when no zip could be written: the runtime's log by its name
    t = anchor_replace(t, 'snprintf(text, sizeof text, "The mod could not save the zip: attach mods/mkwmp/mkwmp.log and logs/mkw.log '
                          'from mkw-recomp\'s folder.");\n',
                       'snprintf(text, sizeof text, "The mod could not save the zip: attach mods/mkwmp/mkwmp.log and %s from '
                       'mkw-recomp\'s folder.",\n                 rt_main_log());   // StarFoxMP: the runtime\'s log by its name\n',
                       name)
    # the runtime's logs and files in the zip: the setting's names (MKWMP: mkw-recomp's)
    t = cut_between(t, "    // mkw-recomp's own: this session's log first, the older ones while they fit\n",
                    "    // the crash records (crash.c: the game's folder), the newest dumps while they fit\n",
                    "    // StarFoxMP (patch_bugreport_c): the runtime's own files as bugreport_set_runtime names them, under the\n"
                    "    // runtime's folder in the zip: its logs, the older ones while they fit, its files in the game's folder\n"
                    "    char rt_logs[700];\n"
                    "    if (!g_rt->log_dir || !*g_rt->log_dir) snprintf(rt_logs, sizeof rt_logs, \"%s\", game);\n"
                    "    else if (rt_absolute(g_rt->log_dir)) snprintf(rt_logs, sizeof rt_logs, \"%s\", g_rt->log_dir);\n"
                    "    else snprintf(rt_logs, sizeof rt_logs, \"%s/%s\", game, g_rt->log_dir);\n"
                    "    for (int pass = 0; pass < 2; pass++) {\n"
                    "        const char *const *names = pass ? g_rt->old_logs : g_rt->logs;\n"
                    "        for (int i = 0; names && names[i]; i++) {\n"
                    "            char to[160];\n"
                    "            snprintf(path, sizeof path, \"%s/%s\", rt_logs, names[i]);\n"
                    "            snprintf(to, sizeof to, \"mkw-recomp/%s\", names[i]);\n"
                    "            add_file(p, path, to, pass, 0);\n"
                    "        }\n"
                    "    }\n"
                    "    for (int i = 0; g_rt->game_files && g_rt->game_files[i]; i++) {\n"
                    "        char to[160];\n"
                    "        snprintf(path, sizeof path, \"%s/%s\", game, g_rt->game_files[i]);\n"
                    "        snprintf(to, sizeof to, \"mkw-recomp/%s\", g_rt->game_files[i]);\n"
                    "        add_file(p, path, to, 0, 0);\n"
                    "    }\n", name)
    # the performance log's settings file: the setting's, and none when the runtime reads no such lines
    t = anchor_replace(t, '    return game[0] && snprintf(out, cap, "%s/mkw.ini", game) < (int)cap;\n',
                       "    // StarFoxMP (patch_bugreport_c): the runtime's settings file, when it reads the performance log's lines\n"
                       "    if (!g_rt->perf_log || !g_rt->settings || !*g_rt->settings) return 0;\n"
                       '    return game[0] && snprintf(out, cap, "%s/%s", game, g_rt->settings) < (int)cap;\n', name)
    return t


def patch_test_bugreport_c(t):
    name = "tests/test_bugreport.c"
    # MKWMP's fake folder is mkw-recomp's: the runtime set to its names keeps every check MKWMP's own
    t = anchor_replace(t, "    plat_mkdirs(g_root);\n",
                       "    plat_mkdirs(g_root);\n"
                       "    // StarFoxMP (native/vendor_mkwmp.py, patch_test_bugreport_c): the folder below is mkw-recomp's, as\n"
                       "    // MKWMP's test writes it: the runtime's files named as mkw-recomp has them, so every check is MKWMP's\n"
                       "    static const char *const kMkwLogs[] = {\"mkw.log\", \"launcher.log\", \"setup.log\", \"warm.log\", NULL};\n"
                       "    static const char *const kMkwOld[] = {\"mkw.1.log\", \"mkw.2.log\", \"mkw.3.log\", \"mkw.4.log\", NULL};\n"
                       "    static const char *const kMkwGame[] = {\"mkw.ini\", \"setup-state.json\", NULL};\n"
                       "    bugreport_set_runtime(&(BugReportRuntime){.log_dir = \"logs\", .logs = kMkwLogs, .old_logs = kMkwOld,\n"
                       "                                              .game_files = kMkwGame, .settings = \"mkw.ini\", .perf_log = 1});\n",
                       name)
    # ... and then the default, SpaceAnimalsRecomp's files
    return anchor_replace(t, '    printf("test_bugreport: OK\\n");\n',
                          "    // StarFoxMP (patch_test_bugreport_c): by default SpaceAnimalsRecomp's files: its log, the run before,\n"
                          "    // recomp.ini; mkw-recomp's are not looked for, and there is no performance log to turn on\n"
                          "    bugreport_set_runtime(NULL);\n"
                          "    char noise_path[900];\n"
                          "    snprintf(noise_path, sizeof noise_path, \"%s/logs/perf/run.prof.f4939\", g_root);\n"
                          "    plat_remove(noise_path);\n"
                          "    put_text(\"recomp_run.log\", \"[host] seat pin=482913\\n\");\n"
                          "    put_text(\"recomp_run_precedent.log\", \"the run before\\n\");\n"
                          "    put_text(\"recomp.ini\", \"mods = x\\n\");\n"
                          "    assert(perflog_state(g_root) == -1 && !perflog_set(g_root, 1));\n"
                          "    bugreport_make(&in, g_root, &out);\n"
                          "    assert(out.ok && strstr(out.url, \"recomp_run.log\") == NULL);\n"
                          "    f = plat_fopen(out.zip, \"rb\");\n"
                          "    assert(f && upd_zip_open(&z, f, why, sizeof why));\n"
                          "    static const char *const kSar[] = {\"SpaceAnimalsRecomp/recomp_run.log\", \"SpaceAnimalsRecomp/recomp_run_precedent.log\",\n"
                          "                                       \"SpaceAnimalsRecomp/recomp.ini\"};\n"
                          "    for (size_t i = 0; i < sizeof kSar / sizeof kSar[0]; i++) {\n"
                          "        const UpdZipEntry *e = upd_zip_find(&z, kSar[i]);\n"
                          "        if (!e) fprintf(stderr, \"missing %s\\n\", kSar[i]);\n"
                          "        assert(e);\n"
                          "        uint8_t *data = upd_zip_read(&z, e, why, sizeof why);\n"
                          "        assert(data && !memmem(data, e->usize, \"482913\", 6));\n"
                          "        free(data);\n"
                          "    }\n"
                          "    assert(!upd_zip_find(&z, \"SpaceAnimalsRecomp/mkw.log\") && !upd_zip_find(&z, \"SpaceAnimalsRecomp/mkw.ini\"));\n"
                          "    upd_zip_close(&z);\n"
                          "    bugreport_url(&in, NULL, \"2026-12-02 17:00:00\", url, sizeof url);\n"
                          "    assert(strstr(url, \"recomp_run.log\"));\n"
                          "    printf(\"SpaceAnimalsRecomp: recomp_run.log, the run before and recomp.ini by default; no performance log\\n\");\n"
                          '    printf("test_bugreport: OK\\n");\n', name)


def patch_test_servers_c(t):
    name = "tests/test_servers.c"
    # the pages (ui/page_servers.c over tests/fake_ui.c) are UI: out, with what registers them
    t = anchor_replace(t, '#include "fake_ui.h"\n\n', "", name)
    t = anchor_replace(t, '#include "../src/ui/page_servers.h"\n#include "../src/ui/ui.h"\n', "", name)
    t = cut_between(t, "// the pages' registration without pages.c", "// ================================================================ the rules",
                    "", name)
    t = cut_between(t, "// ---- the pages\n", "int main(int argc, char **argv) {",
                    "// StarFoxMP (native/vendor_mkwmp.py, patch_test_servers_c): MKWMP's test_pages (Options > Servers over the\n"
                    "// fake \"ui\" extension) is not here: the UI is not vendored.\n\n", name)
    return anchor_replace(t, "    test_pages(&a);\n", "", name)


def patch_test_update_c(t):
    name = "tests/test_update.c"
    # only its first part, the version order (updater/upd_semver.c): the rest drives the About page over fake_ui
    start = "static void semver(void) {\n"
    end = "\nint main(int argc, char **argv) {"
    for a in (start, end):
        if t.count(a) != 1:
            sys.exit(f"vendor_mkwmp.py: {name}: anchor found {t.count(a)} times (want 1), MKWMP changed: {a!r}")
    body = t[t.index(start):t.index(end)]
    return ("// StarFoxMP (native/vendor_mkwmp.py, patch_test_update_c): MKWMP's test_update.c, its version-order part only\n"
            "// (semver(), updater/upd_semver.c). The rest drives ui/page_about.c over tests/fake_ui.c: the UI is not vendored.\n"
            "#undef NDEBUG\n"
            '#include "../src/updater/upd_semver.h"\n\n'
            "#include <assert.h>\n#include <stdio.h>\n#include <string.h>\n\n"
            + body +
            "\nint main(void) {\n"
            "    setvbuf(stdout, NULL, _IONBF, 0);\n"
            "    semver();\n"
            '    printf("test_update: OK (semver part)\\n");\n'
            "    return 0;\n"
            "}\n")


def patch_seatapi_h(t):
    # MKWMP's official server is no StarFoxMP server: with no seat server set, seatapi_base answers 0 (nothing is
    # asked of anyone). The retired name stays as MKWMP wrote it (a setting holding it is read as none).
    return anchor_replace(t, '#define SEATAPI_DEFAULT_SERVER "http://216.238.102.237:7000"\n',
                          "// StarFoxMP (native/vendor_mkwmp.py, patch_seatapi_h): no default server; MKWMP's official one is\n"
                          "// not StarFoxMP's. seatapi_base answers 0 without a server set.\n"
                          '#define SEATAPI_DEFAULT_SERVER ""\n', "seatapi.h")


def patch_servers_h(t):
    # MKWMP's directory lists MKWMP's servers: StarFoxMP has no default one.
    return anchor_replace(t, '#define SERVERS_DEFAULT_BEHOLDER "https://beholder.anarqz.dev"\n',
                          '#define SERVERS_DEFAULT_BEHOLDER ""   // none: StarFoxMP never defaults to MKWMP\'s services; '
                          'the player (or the release) sets `beholder`\n', "servers.h")


UPDATER_HEAD = r"""// StarFoxMP (native/vendor_mkwmp.py, patch_updater_c): MKWMP's updater program, built as starfoxmp-updater(.exe) for
// Windows AND Linux (MKWMP ships a shell script on Linux; here starfoxmp-updater.sh only starts the program). What
// MKWMP's text below says holds, except:
//   - the key: StarFoxMP's release key comes from the build (UPDATER_RELEASE_KEY, from tools/release/release-key.pub);
//     MKWMP's key signs nothing here, and a build without the file accepts no release;
//   - the game: SpaceAnimalsRecomp's folder is the one whose mods/ holds the mod; its runtime has no fixed name
//     (recomp/build/full/recomp_main*.exe), so "the game runs" is any program in a folder below the game's, mods/
//     apart, and --restart starts the program --wait-pid named again, with its command line;
//   - no step 3: no runtime.pin, the runtime is never replaced (--keep-runtime is taken and means nothing);
//   - the release host: with SFMP_UPDATE_API set (the variable online/update.c reads the list from) the files come
//     from <api>/repos/InfinityMP/starfoxmp/releases/download/<tag>/, over https, or over plain http when the host is
//     this PC (127.0.0.1, localhost: the tests, a trial). The signature is checked all the same;
//   - a test build (UPDATER_TEST_KEY) opens no window with SFMP_UPDATER_QUIET set.
"""

UPDATER_COMMON = r"""// ---- StarFoxMP (patch_updater_c): the release host
// url is plain http to this PC itself: the one place a release's files may come from without TLS.
static int sf_loopback_http(const char *url) {
    static const char *const hosts[] = {"http://127.0.0.1", "http://localhost", "http://[::1]"};
    if (strchr(url, '@')) return 0;
    for (size_t i = 0; i < sizeof hosts / sizeof hosts[0]; i++) {
        size_t n = strlen(hosts[i]);
        if (!strncmp(url, hosts[i], n) && (url[n] == ':' || url[n] == '/' || !url[n])) return 1;
    }
    return 0;
}

// SFMP_UPDATE_API into C.source (see the top). sf_api_refused when it names a host this program does not ask.
static int sf_api_refused;
static void sf_source_from_env(void) {
    const char *api = getenv("SFMP_UPDATE_API");
    if (!api || !api[0]) return;
    size_t n = strlen(api);
    while (n && api[n - 1] == '/') n--;
    if (n > 300 || (strncmp(api, "https://", 8) && !sf_loopback_http(api))) {
        sf_api_refused = 1;
        return;
    }
    snprintf(C.source, PATH_CAP, "%.*s/repos/InfinityMP/starfoxmp/releases/download/%s", (int)n, api, C.tag);
}

"""

UPDATER_GAME = r"""// ---- StarFoxMP (patch_updater_c): the game's processes
// A runtime is a program in a folder below the game's (recomp/build/full/recomp_main*): not the launcher, which is
// beside mods/, and nothing under mods/ (this program).
#ifdef _WIN32
#include <winternl.h>
static int sf_game_prefix(wchar_t *out) {   // the game's folder as the system spells it, a separator at its end
    wchar_t w[PATH_CAP], full[PATH_CAP];
    DWORD n = GetFullPathNameW(wide(C.game, w), PATH_CAP, full, NULL);
    if (!n || n >= PATH_CAP - 2) return 0;
    if (GetLongPathNameW(full, w, PATH_CAP) - 1 < PATH_CAP - 2) wcscpy(full, w);
    n = (DWORD)wcslen(full);
    if (full[n - 1] != L'\\') full[n++] = L'\\', full[n] = 0;
    wcscpy(out, full);
    return 1;
}
static int sf_is_runtime(const wchar_t *image, const wchar_t *prefix) {
    size_t n = wcslen(prefix);
    if (_wcsnicmp(image, prefix, n)) return 0;
    return wcschr(image + n, L'\\') && _wcsnicmp(image + n, L"mods\\", 5);
}
static int sf_game_running(void) {
    wchar_t prefix[PATH_CAP], image[PATH_CAP], w[PATH_CAP];
    if (!sf_game_prefix(prefix)) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = {.dwSize = sizeof pe};
    int running = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !running; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId()) continue;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pe.th32ProcessID);
        DWORD n = PATH_CAP;
        if (!h) continue;   // not this player's: no game of this folder
        if (QueryFullProcessImageNameW(h, 0, image, &n) && WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
            if (GetLongPathNameW(image, w, PATH_CAP) - 1 < PATH_CAP - 1) wcscpy(image, w);
            running = sf_is_runtime(image, prefix);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    return running;
}
// The game that started this program (--wait-pid), while it still runs: its program and its command line, for
// --restart. Only a runtime of this game's folder is ever started again.
static wchar_t sf_exe[PATH_CAP], *sf_cmd;
static void sf_remember_game(void) {
    wchar_t prefix[PATH_CAP], w[PATH_CAP];
    if (!C.restart || !C.wait_pid || !sf_game_prefix(prefix)) return;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)C.wait_pid);
    if (!h) return;
    DWORD n = PATH_CAP;
    if (QueryFullProcessImageNameW(h, 0, sf_exe, &n)) {
        if (GetLongPathNameW(sf_exe, w, PATH_CAP) - 1 < PATH_CAP - 1) wcscpy(sf_exe, w);
        if (!sf_is_runtime(sf_exe, prefix)) sf_exe[0] = 0;
    } else {
        sf_exe[0] = 0;
    }
    ULONG len = 0;
    NtQueryInformationProcess(h, (PROCESSINFOCLASS)60, NULL, 0, &len);   // ProcessCommandLineInformation
    UNICODE_STRING *u = sf_exe[0] && len ? malloc(len) : NULL;
    if (u && NtQueryInformationProcess(h, (PROCESSINFOCLASS)60, u, len, &len) >= 0 && u->Buffer && u->Length &&
        (sf_cmd = calloc(u->Length / sizeof(wchar_t) + 1, sizeof(wchar_t))))
        memcpy(sf_cmd, u->Buffer, u->Length);
    free(u);
    CloseHandle(h);
    if (sf_exe[0]) logf_("the game to start again: %ls", sf_cmd ? sf_cmd : sf_exe);
}
static void sf_restart(void) {
    wchar_t dir[PATH_CAP], plain[PATH_CAP + 4];
    if (!sf_exe[0]) {
        logf_("the game is not started again: --wait-pid named no running program of this game's folder");
        return;
    }
    wcscpy(dir, sf_exe);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    _snwprintf(plain, PATH_CAP + 4, L"\"%ls\"", sf_exe);
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(sf_exe, sf_cmd ? sf_cmd : plain, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, dir, &si, &pi)) {
        logf_("could not start %ls (error %lu)", sf_exe, GetLastError());
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    logf_("started %ls", sf_exe);
}
#else
static int sf_game_prefix(char *out) {
    Path real;
    if (!realpath(C.game, real)) return 0;
    return snprintf(out, PATH_CAP, "%s/", real) < PATH_CAP;
}
static int sf_is_runtime(const char *image, const char *prefix) {
    size_t n = strlen(prefix);
    if (strncmp(image, prefix, n)) return 0;
    return strchr(image + n, '/') && strncmp(image + n, "mods/", 5);
}
static int sf_game_running(void) {
    Path prefix, link, image;
    if (!sf_game_prefix(prefix)) return 0;
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int running = 0;
    for (struct dirent *e; !running && (e = readdir(d));) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9' || strtoul(e->d_name, NULL, 10) == x_pid()) continue;
        snprintf(link, PATH_CAP, "/proc/%.32s/exe", e->d_name);
        ssize_t n = readlink(link, image, PATH_CAP - 1);
        if (n <= 0) continue;
        image[n] = 0;
        running = sf_is_runtime(image, prefix);
    }
    closedir(d);
    return running;
}
static uint8_t *x_read(const char *path, size_t *n, size_t max);
static Path sf_exe, sf_cwd;
static char *sf_cmd;
static size_t sf_cmd_n;
static void sf_remember_game(void) {
    Path prefix, link;
    if (!C.restart || !C.wait_pid || !sf_game_prefix(prefix)) return;
    snprintf(link, PATH_CAP, "/proc/%lu/exe", C.wait_pid);
    ssize_t n = readlink(link, sf_exe, PATH_CAP - 1);
    sf_exe[n > 0 ? n : 0] = 0;
    if (!sf_is_runtime(sf_exe, prefix)) sf_exe[0] = 0;
    snprintf(link, PATH_CAP, "/proc/%lu/cwd", C.wait_pid);
    n = readlink(link, sf_cwd, PATH_CAP - 1);
    sf_cwd[n > 0 ? n : 0] = 0;
    snprintf(link, PATH_CAP, "/proc/%lu/cmdline", C.wait_pid);
    if (sf_exe[0]) sf_cmd = (char *)x_read(link, &sf_cmd_n, 1 << 20);
    if (sf_exe[0]) logf_("the game to start again: %s", sf_exe);
}
static void sf_restart(void) {
    if (!sf_exe[0]) {
        logf_("the game is not started again: --wait-pid named no running program of this game's folder");
        return;
    }
    size_t words = 0;
    for (size_t i = 0; i < sf_cmd_n; i++) words += !sf_cmd[i];
    char **argv = calloc(words + 2, sizeof *argv);
    if (!argv) return;
    size_t k = 0;
    for (size_t i = 0; sf_cmd && i < sf_cmd_n && k < words; i += strlen(sf_cmd + i) + 1) argv[k++] = sf_cmd + i;
    if (!k) argv[k++] = sf_exe;
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            if (!sf_cwd[0] || !chdir(sf_cwd)) execv(sf_exe, argv);
        }
        _exit(0);
    }
    logf_(pid > 0 ? "started %s" : "could not start %s", sf_exe);
    free(argv);
}
#endif

"""

UPDATER_CURL = r"""// StarFoxMP (patch_updater_c): Linux ships this program (MKWMP: a shell script), so it downloads: with curl, as that
// script does. https, or plain http to this PC (sf_loopback_http).
#include <sys/wait.h>
static int x_download(const char *url, const char *dest, uint64_t max, char *why, size_t cap) {
    Path part;
    char limit[32];
    const int plain = sf_loopback_http(url);
    if (strncmp(url, "https://", 8) && !plain) return snprintf(why, cap, "not an https address: %s", url), 0;
    if (snprintf(part, PATH_CAP, "%s.part", dest) >= PATH_CAP) return snprintf(why, cap, "path too long"), 0;
    snprintf(limit, sizeof limit, "%llu", (unsigned long long)max);
    pid_t pid = fork();
    if (pid < 0) return snprintf(why, cap, "curl could not be started"), 0;
    if (pid == 0) {
        execlp("curl", "curl", "-fsSL", "--proto", plain ? "=http" : "=https", "--proto-redir", plain ? "=http" : "=https",
               "--connect-timeout", "30", "--max-filesize", limit, "-A", "starfoxmp-updater", "-o", part, url, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) {
        x_remove(part);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 127) return snprintf(why, cap, "curl is not installed"), 0;
        return snprintf(why, cap, "curl failed (%d) for %s", WIFEXITED(status) ? WEXITSTATUS(status) : -1, url), 0;
    }
    struct stat st;
    if (stat(part, &st) || (uint64_t)st.st_size > max) {
        x_remove(part);
        return snprintf(why, cap, "the download is larger than it may be"), 0;
    }
    x_remove(dest);
    if (!x_rename(part, dest)) return snprintf(why, cap, "cannot write %s", dest), 0;
    return 1;
}
"""


def patch_updater_c(t):
    name = "updater.c"
    sf = "   // StarFoxMP"
    t = anchor_replace(t, "// mkwmp-updater: the MKWMP mod's own updater (docs/native-ui/PHASE3-MOD-ONLINE.md",
                       UPDATER_HEAD + "//\n// mkwmp-updater: the MKWMP mod's own updater (docs/native-ui/PHASE3-MOD-ONLINE.md", name)
    # the key: StarFoxMP's, from the build; never MKWMP's
    t = anchor_replace(t, '    "release1:Zuvb-AuF9DcXEzXRSu49EFrb2ilCQnJl1e4ApQJI9Dw",\n',
                       "    // StarFoxMP (patch_updater_c): not MKWMP's key. The build gives StarFoxMP's public key (native/\n"
                       "    // build_plugin.py, from tools/release/release-key.pub); without it this program accepts no release.\n"
                       "#ifdef UPDATER_RELEASE_KEY\n"
                       "    UPDATER_RELEASE_KEY,\n"
                       "#endif\n"
                       "    NULL,   // upd_sums_verify passes over it: the list is never empty\n", name)
    # the runtime has no fixed name: every use of RUNTIME_EXE goes (a use left over does not compile)
    t = anchor_replace(t, '#define RUNTIME_EXE "mkw.exe"\n', "", name)
    t = anchor_replace(t, '#define RUNTIME_EXE "mkw"\n', "", name)
    t = anchor_replace(t, "// ---- the system\n#ifdef _WIN32\n", UPDATER_COMMON + "// ---- the system\n#ifdef _WIN32\n", name)
    t = anchor_replace(t, "// The processor (and the system) run x86-64-v3 code:",
                       UPDATER_GAME + "// The processor (and the system) run x86-64-v3 code:", name)
    # the download: plain http to this PC, without a proxy
    t = anchor_replace(t, "    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 2048) || !WinHttpCrackUrl(wurl, 0, 0, &u) || "
                          "u.nScheme != INTERNET_SCHEME_HTTPS)\n",
                       "    const int plain = sf_loopback_http(url);" + sf + ": this PC's own release host, without TLS or a proxy\n"
                       "    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 2048) || !WinHttpCrackUrl(wurl, 0, 0, &u) ||\n"
                       "        (u.nScheme != INTERNET_SCHEME_HTTPS && !(plain && u.nScheme == INTERNET_SCHEME_HTTP)))\n", name)
    t = anchor_replace(t, 'WinHttpOpen(L"mkwmp-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,',
                       'WinHttpOpen(L"mkwmp-updater", plain ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,', name)
    t = anchor_replace(t, "WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)", "WINHTTP_DEFAULT_ACCEPT_TYPES, plain ? 0 : WINHTTP_FLAG_SECURE)",
                       name)
    t = anchor_replace(t, "static int x_download(const char *url, const char *dest, uint64_t max, char *why, size_t cap) {\n"
                          "    (void)dest, (void)max;\n"
                          '    return snprintf(why, cap, "this build installs from a folder only (--source), not from %s", url), 0;\n'
                          "}\n", UPDATER_CURL, name)
    t = anchor_replace(t, '    if (!strncmp(base, "https://", 8)) {\n',
                       '    if (!strncmp(base, "https://", 8) || sf_loopback_http(base)) {' + sf + ": or this PC's release host\n", name)
    # the game runs: any runtime of the game's folder
    t = anchor_replace(t, "    Path exe;\n    join(exe, C.game, RUNTIME_EXE);\n    time_t until = time(NULL) + C.wait_seconds;\n",
                       "    time_t until = time(NULL) + C.wait_seconds;\n", name)
    t = anchor_replace(t, "        if (!pid_alive && !x_game_running(exe)) {\n",
                       "        if (!pid_alive && !sf_game_running()) {" + sf + ": any runtime of the game's folder\n", name)
    # --restart: the program that was running, with its command line
    t = anchor_replace(t, "    if (C.restart && C.game[0]) {\n        Path exe;\n        join(exe, C.game, RUNTIME_EXE);\n"
                          '        if (x_kind(exe) == 1 && x_spawn(exe, C.game)) logf_("started %s", exe);\n'
                          '        else logf_("could not start %s", exe);\n    }\n',
                       "    if (C.restart && C.game[0]) sf_restart();" + sf + ": the game --wait-pid named\n", name)
    # the package's folder by its length (MKWMP: 6 letters)
    t = anchor_replace(t, 'if (strncmp(e->name, "mkwmp/", 6)) {', 'if (strncmp(e->name, "mkwmp/", sizeof "mkwmp/" - 1)) {', name)
    t = anchor_replace(t, "        if (len == 6 || e->name[len - 1] == '/') continue;",
                       "        if (len == sizeof \"mkwmp/\" - 1 || e->name[len - 1] == '/') continue;", name)
    t = anchor_replace(t, "plan_file('m', e->name + 6, data,", "plan_file('m', e->name + sizeof \"mkwmp/\" - 1, data,", name)
    # no runtime.pin
    t = cut_between(t, "    // ---- 3: the runtime this version needs\n", "    free(sums), free(sig);\n",
                    "    // StarFoxMP (patch_updater_c): MKWMP's step 3 is not here (runtime.pin: the mkw-recomp build a mod version\n"
                    "    // needs). SpaceAnimalsRecomp updates itself; this program replaces the mod's files and nothing else.\n"
                    "    free(pin);\n", name)
    # the arguments: a test build's quiet, the release host, the game's folder, the game to start again
    t = anchor_replace(t, "    C.wait_seconds = 900;\n",
                       "    C.wait_seconds = 900;\n"
                       "#ifdef UPDATER_TEST_KEY\n"
                       '    if (getenv("SFMP_UPDATER_QUIET")) C.quiet = 1;' + sf + ", tests: no window when online/update.c starts this\n"
                       "#endif\n", name)
    t = anchor_replace(t, '        if (C.source[0] && !strncmp(C.source, "http://", 7)) return usage();   // never a release over plain HTTP\n',
                       '        if (C.source[0] && !strncmp(C.source, "http://", 7)) return usage();   // never a release over plain HTTP\n'
                       "        if (!C.source[0]) sf_source_from_env();" + sf + ": SFMP_UPDATE_API's host (https, or this PC's)\n", name)
    t = anchor_replace(t, "    Path path;\n    join(path, C.game, RUNTIME_EXE);\n    if (x_kind(path) != 1) {\n"
                          '        fprintf(stderr, "mkwmp-updater: %s is not the game\'s folder (no " RUNTIME_EXE ")\\n", C.game);\n',
                       "    Path path;\n    join(path, C.game, \"mods\");" + sf + ": the folder whose mods/ holds the mod\n"
                       "    if (x_kind(path) != 2) {\n"
                       '        fprintf(stderr, "mkwmp-updater: %s is not the game\'s folder (no mods folder)\\n", C.game);\n', name)
    return anchor_replace(t, "    ui_open();\n    return run();\n",
                          "    sf_remember_game();" + sf + ": while it still runs\n"
                          "    ui_open();\n"
                          "    if (sf_api_refused) {\n"
                          '        logf_("SFMP_UPDATE_API names a release host that is neither https nor this PC");\n'
                          '        return finish(EXIT_OTHER, "The release host in SFMP_UPDATE_API is not an https address. Nothing was changed.");\n'
                          "    }\n"
                          "    return run();\n", name)


PATCHES = {
    "src/seatapi.h": patch_seatapi_h,
    "src/online/servers.h": patch_servers_h,
    "src/updater/updater.c": patch_updater_c,
    "src/online/update.c": patch_update_c,
    "src/plat_tls_win.c": patch_plat_tls_win_c,
    "src/online/bugreport.h": patch_bugreport_h,
    "src/online/bugreport.c": patch_bugreport_c,
    "tests/test_bugreport.c": patch_test_bugreport_c,
    "tests/test_servers.c": patch_test_servers_c,
    "tests/test_update.c": patch_test_update_c,
}

# ================================================================ the renaming
C_SKIP = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


def substitute(text, counts):
    for i, (pat, rep, is_re) in enumerate(SUBSTITUTIONS):
        if is_re:
            text, n = re.subn(pat, rep, text)
        else:
            n = text.count(pat)
            text = text.replace(pat, rep)
        counts[i] += n
    return text


def rename_c(text, counts):
    """The table on code and string literals; comments as they are."""
    out, at = [], 0
    for m in C_SKIP.finditer(text):
        out.append(substitute(text[at:m.start()], counts))
        tok = m.group(0)
        out.append(tok if tok.startswith(("//", "/*")) else substitute(tok, counts))
        at = m.end()
    out.append(substitute(text[at:], counts))
    return "".join(out)


INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)


def build(repo):
    """{output path: bytes} and the report lines."""
    commit = git(repo, "rev-parse", "--short", "HEAD").decode().strip()
    files, report = {}, []
    totals = [0] * len(SUBSTITUTIONS)
    plan = [("src/" + p, SRC_OUT / p) for p in SOURCES] + [("tests/" + p, TESTS_OUT / p) for p in TESTS]
    vendored = {"src/" + p for p in SOURCES}
    for rel, out in plan:
        text = git(repo, "show", f"HEAD:{PROBE}/{rel}").decode("utf-8").replace("\r\n", "\n")
        patch = PATCHES.get(rel)
        if patch:
            text = patch(text)
        counts = [0] * len(SUBSTITUTIONS)
        text = rename_c(text, counts) if rel.endswith((".c", ".h")) else substitute(text, counts)
        paths = 0
        if rel.startswith("tests/"):
            text, paths = re.subn(r'#include "\.\./src/', '#include "../../src/common/', text)
        if rel.endswith((".c", ".h")):   # every include must be vendored (or removed by a hook)
            here = pathlib.PurePosixPath(rel).parent
            for inc in INCLUDE.findall(text):
                target = (here / inc).as_posix()
                target = target.replace("tests/../../src/common/", "src/")
                parts = []
                for part in target.split("/"):
                    if part == "..":
                        parts.pop()
                    elif part != ".":
                        parts.append(part)
                target = "/".join(parts)
                if target not in vendored:
                    sys.exit(f"vendor_mkwmp.py: {rel} includes \"{inc}\" ({target}), which is not vendored: add it to "
                             f"SOURCES or remove it with a patch hook")
        mark = "#" if rel.endswith(".py") else "//"
        head = f"{mark} Vendored from MKWMP {commit} ({PROBE}/{rel}) by native/vendor_mkwmp.py; do not edit here.\n"
        files[out] = (head + text).encode("utf-8")
        for i, n in enumerate(counts):
            totals[i] += n
        done = ", ".join(f"{SUBSTITUTIONS[i][0]!s}={n}" for i, n in enumerate(counts) if n) or "no renaming"
        extra = (f"; patch {patch.__name__}" if patch else "") + (f"; {paths} include paths" if paths else "")
        report.append(f"  {out.relative_to(HERE).as_posix()}: {done}{extra}")
    report.append("  total: " + ", ".join(f"{SUBSTITUTIONS[i][0]}={n}" for i, n in enumerate(totals)))
    return commit, files, report


def existing():
    found = set()
    for root in (SRC_OUT, TESTS_OUT):
        if root.exists():
            found |= {p for p in root.rglob("*") if p.is_file() and "__pycache__" not in p.parts}
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--mkwmp", default=str(DEFAULT_MKWMP), help=f"MKWMP checkout (default {DEFAULT_MKWMP})")
    ap.add_argument("--check", action="store_true", help="write nothing; exit 1 when the vendored tree differs")
    args = ap.parse_args()
    commit, files, report = build(pathlib.Path(args.mkwmp))
    print(f"MKWMP {commit}: {len(files)} files")
    print("\n".join(report))
    extra = sorted(existing() - set(files))
    if args.check:
        bad = [p for p, data in files.items() if not p.exists() or p.read_bytes() != data]
        for p in bad:
            print("differs:", p.relative_to(HERE).as_posix())
        for p in extra:
            print("not vendored:", p.relative_to(HERE).as_posix())
        if bad or extra:
            sys.exit("vendor_mkwmp.py --check: the vendored tree is not what native/vendor_mkwmp.py writes; run it")
        print("vendor_mkwmp.py --check: up to date")
        return
    for p in extra:
        p.unlink()
        print("removed:", p.relative_to(HERE).as_posix())
    written = 0
    for p, data in files.items():
        if p.exists() and p.read_bytes() == data:
            continue
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        written += 1
    print(f"vendor_mkwmp.py: {written} written, {len(files) - written} unchanged")


if __name__ == "__main__":
    main()
