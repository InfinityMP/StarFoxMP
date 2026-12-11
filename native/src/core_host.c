// SpaceAnimalsMP's side of the mod core (npln/mod-core): the symbols it leaves to the mod.
//   - npln_tr(key, English): the text of a key in the mod's catalogs (i18n.c), under "npln." + key. The mod core fills
//     these texts with printf, so a catalog's text is used only when its conversions (%s, %d...) are the English
//     text's, in the same order; any other gives the English text.
//   - sfmp_common_log: an OnlineHost.log (online/core.h) for the online core's lines: into starfoxmp.log.
#include "sfmp.h"

#include <stdio.h>
#include <string.h>

const char *npln_tr(const char *key, const char *en) __attribute__((format_arg(2)));
void sfmp_common_log(void *ctx, const char *line);

// The next printf conversion of a text, from its % to its letter ("%%" is none); NULL at the end.
static const char *conversion(const char *s, size_t *len) {
    while ((s = strchr(s, '%')) != NULL) {
        if (s[1] == '%') {
            s += 2;
            continue;
        }
        size_t n = 1 + strspn(s + 1, "-+ #0123456789.hlzjt");
        *len = s[n] ? n + 1 : n;
        return s;
    }
    return NULL;
}

// 1 when text asks printf for what en asks: the same conversions, in the same order.
int sfmp_same_conversions(const char *text, const char *en) {
    for (;;) {
        size_t a = 0, b = 0;
        text = conversion(text, &a), en = conversion(en, &b);
        if (!text || !en) return !text && !en;
        if (a != b || strncmp(text, en, a)) return 0;
        text += a, en += b;
    }
}

const char *npln_tr(const char *key, const char *en) {
    char full[64];
    if (!key || (size_t)snprintf(full, sizeof full, "npln.%s", key) >= sizeof full) return en;
    const char *text = sfmp_tr(NULL, full, en);
    return text && (text == en || sfmp_same_conversions(text, en)) ? text : en;
}

void sfmp_common_log(void *ctx, const char *line) {
    (void)ctx;
    sfmp_trace("%s", line);
}
