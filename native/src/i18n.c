// SpaceAnimalsMP's texts in the player's language. The runtime's "ui" extension reads the mod's catalogs
// (mods/starfoxmp/i18n/<lang>.json, sar_ui.h "Languages": the menu language, its base, then en.json) and gives the
// text of a key; the English wording stays in the code, next to its key, as the fallback: K("sfmp.x", "English").
// A runtime without the extension, or one from before the catalogs, shows that English text.
//
//   sfmp_tr(b, K(...))                        the text; b is the build's builder, or NULL anywhere else (any thread)
//   sfmp_trf(b, out, cap, K(...), "name", value, ..., NULL)   the text with each {name} replaced by its value
//
// A text asked for with b NULL is the runtime's until the mod's UI closes: copy it, or ask again when it is shown
// again (the language may have changed). native/build_plugin.py checks every K() of the sources against the catalogs.
#include "sfmp.h"

#include "sar_ui.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { NAMES_MAX = 8 };

static _Atomic(const SarUiApi *) g_ui;

void i18n_start(void) {
    const SarUiApi *ui = g_api ? sar_ui_get(g_api) : NULL;
    if (ui && !(ui->version >= SAR_UI_VERSION && SAR_UI_HAS(ui, SarUiApi, format) && ui->text && ui->format)) ui = NULL;
    atomic_store(&g_ui, ui);
}

void i18n_closed(void) { atomic_store(&g_ui, NULL); }

const char *sfmp_tr(const SarUiBuilder *b, const char *key, const char *en) {
    if (b && SAR_UI_HAS(b, SarUiBuilder, tr) && b->tr) return b->tr(b, key, en);
    const SarUiApi *ui = atomic_load(&g_ui);
    return ui ? ui->text(ui->ctx, key, en) : en;
}

// The runtime's format, for the English text on a runtime without it: each {name} of the list replaced by its value.
static size_t fill(char *out, size_t cap, const char *text, const char *const *names, const char *const *values, int n) {
    size_t k = 0;
    while (*text && k + 1 < cap) {
        const char *with = NULL;
        if (*text == '{')
            for (int i = 0; i < n && !with; i++) {
                size_t len = strlen(names[i]);
                if (!strncmp(text + 1, names[i], len) && text[1 + len] == '}') with = values[i] ? values[i] : "", text += len + 2;
            }
        if (!with) {
            out[k++] = *text++;
            continue;
        }
        while (*with && k + 1 < cap) out[k++] = *with++;
    }
    out[k] = 0;
    return k;
}

size_t sfmp_trfv(const SarUiBuilder *b, char *out, size_t cap, const char *key, const char *en, va_list ap) {
    const char *names[NAMES_MAX], *values[NAMES_MAX];
    int n = 0;
    for (const char *name; (name = va_arg(ap, const char *)) != NULL;) {
        const char *value = va_arg(ap, const char *);
        if (n < NAMES_MAX) names[n] = name, values[n++] = value;
    }
    if (!cap) return 0;
    out[0] = 0;
    if (!key) return fill(out, cap, en ? en : "", names, values, n);   // the English text, for the log
    if (b && SAR_UI_HAS(b, SarUiBuilder, trf) && b->trf) {
        const char *text = b->trf(b, key, en, names, values, n);
        size_t len = text ? strlen(text) : 0;
        if (len >= cap) len = cap - 1;
        if (len) memcpy(out, text, len);
        out[len] = 0;
        return len;
    }
    const SarUiApi *ui = atomic_load(&g_ui);
    if (ui) return ui->format(ui->ctx, key, en, names, values, n, out, cap);
    return fill(out, cap, en ? en : "", names, values, n);
}

size_t sfmp_trf(const SarUiBuilder *b, char *out, size_t cap, const char *key, const char *en, ...) {
    va_list ap;
    va_start(ap, en);
    size_t len = sfmp_trfv(b, out, cap, key, en, ap);
    va_end(ap);
    return len;
}

// A line for the player (the runtime's notice, some seconds) in their language, and its English text in the log.
void sfmp_notice(int seconds, const char *key, const char *en, ...) {
    char line[512];
    va_list ap;
    va_start(ap, en);
    sfmp_trfv(NULL, line, sizeof line, NULL, en, ap);
    va_end(ap);
    sfmp_log("notice: %s", line);
    if (!g_api || !g_api->notice) return;
    va_start(ap, en);
    sfmp_trfv(NULL, line, sizeof line, key, en, ap);
    va_end(ap);
    g_api->notice(line, seconds);
}
const char *sfmp_num(char *buf, size_t cap, long long value) {
    snprintf(buf, cap, "%lld", value);
    return buf;
}
