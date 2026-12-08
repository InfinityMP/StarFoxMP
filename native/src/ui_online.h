// The two entries of StarFoxMP's page that set online play up (ui_online.c), registered by ui.c.
#ifndef SFMP_UI_ONLINE_H
#define SFMP_UI_ONLINE_H

#include "sar_ui.h"

// Servers: the provider, the server in use, a typed address, the directory's list.
void ui_servers_build(const SarUiBuilder *b, void *user);
// Profile: the gamertag and its PIN on the server in use.
void ui_profile_build(const SarUiBuilder *b, void *user);
// The pages start over (ui_start: another run of the mod in the process, as the tests do).
void ui_online_reset(void);

#endif
