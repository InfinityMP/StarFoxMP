// StarFoxMP's side of the code vendored from MKWMP (native/src/common/, written by native/vendor_mkwmp.py): the few
// symbols MKWMP's own plugin provides around those modules, which StarFoxMP has no copy of.
//   - TR(key, English): MKWMP looks the key up in the mod's catalogs through mkw-recomp's "ui" extension
//     (ui/strings.c). StarFoxMP has no catalogs yet: the English text. (online/update.c, patch_update_c)
//   - ghost_name_match: MKWMP's ghost.c (game code) holds the certificate name match its Schannel client uses; the same
//     rules here. (plat_tls_win.c, patch_plat_tls_win_c)
//   - sfmp_common_log: an OnlineHost.log (online/core.h) for the online core's lines: into starfoxmp.log.
#include "sfmp.h"

#include <ctype.h>
#include <string.h>

const char *sfmp_common_tr(const char *key, const char *en) __attribute__((format_arg(2)));
int ghost_name_match(const char *pattern, const char *host);
void sfmp_common_log(void *ctx, const char *line);

const char *sfmp_common_tr(const char *key, const char *en) {
    (void)key;
    return en;
}

static int same_text(const char *a, size_t an, const char *b, size_t bn) {
    if (an != bn) return 0;
    for (size_t i = 0; i < an; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return 1;
}

// 1 when a certificate's DNS name covers host. Case does not matter, nor a trailing dot. "*" only as the whole
// left-most label, for exactly one label, and only in a pattern of three labels or more.
int ghost_name_match(const char *pattern, const char *host) {
    if (!pattern || !host || !*pattern || !*host) return 0;
    size_t pn = strlen(pattern), hn = strlen(host);
    if (host[hn - 1] == '.') hn--;
    if (pattern[pn - 1] == '.') pn--;
    if (!pn || !hn) return 0;
    if (!memchr(pattern, '*', pn)) return same_text(pattern, pn, host, hn);
    if (pn < 3 || pattern[0] != '*' || pattern[1] != '.' || memchr(pattern + 1, '*', pn - 1)) return 0;
    const char *rest = pattern + 2;
    size_t rn = pn - 2;
    if (!memchr(rest, '.', rn)) return 0;
    const char *dot = memchr(host, '.', hn);
    if (!dot || dot == host) return 0;
    return same_text(rest, rn, dot + 1, hn - (size_t)(dot + 1 - host));
}

void sfmp_common_log(void *ctx, const char *line) {
    (void)ctx;
    sfmp_trace("%s", line);
}
