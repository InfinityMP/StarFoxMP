// StarFoxMP's side of the mod core (npln/mod-core): the symbols it leaves to the mod.
//   - npln_tr(key, English): the text of a key in the mod's catalogs. StarFoxMP has no catalogs yet: the English text.
//   - sfmp_common_log: an OnlineHost.log (online/core.h) for the online core's lines: into starfoxmp.log.
#include "sfmp.h"

const char *npln_tr(const char *key, const char *en) __attribute__((format_arg(2)));
void sfmp_common_log(void *ctx, const char *line);

const char *npln_tr(const char *key, const char *en) {
    (void)key;
    return en;
}

void sfmp_common_log(void *ctx, const char *line) {
    (void)ctx;
    sfmp_trace("%s", line);
}
