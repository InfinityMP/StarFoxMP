// nn::os::SwitchToFiber(nullptr): back to the thread's own context.
//
// GetCurrentFiber gives 0 when a thread runs on its own context; nn::async's FiberTaskCoordinatorBase::Await keeps
// that as the place to come back to and later calls SwitchToFiber(0). The runtime's fibers know no fiber 0 and stop
// the game there ("SwitchToFiber to an unknown fiber 0x0"); the NPLN client awaits this way on every call.
//
// The runtime's fiber_to_thread does exactly this. A runtime without it has no way to name a thread's own context;
// but it goes back to it by itself when a fiber's
// function returns 0 (the next fiber to run; 0: the thread's context). So for SwitchToFiber(0) the mod makes a helper
// fiber whose function is any function of the game that only returns 0, and switches to it: the runtime saves the
// calling fiber as for any switch, runs the helper, which ends at once, and lands on the thread's context. When the
// calling fiber is resumed, it comes back here and the helper is finalized.
#include "sfmp.h"

#include <stdlib.h>
#include <string.h>

#define SWITCH_SYM "_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE"
static uint64_t g_init_fn, g_final_fn, g_current_fn, g_zero_fn;

// a function of the sdk that is only "return 0": mov w0, wzr / mov x0, xzr / mov w0, #0 / mov x0, #0, then ret
static void find_zero(const char *module, uint64_t addr, int hooked, void *user) {
    (void)module; (void)hooked; (void)user;
    if (g_zero_fn) return;
    uint32_t w[2];
    memcpy(w, sar_guest_ptr(addr), sizeof w);
    if ((w[0] == 0x2a1f03e0 || w[0] == 0xaa1f03e0 || w[0] == 0x52800000 || w[0] == 0xd2800000) && w[1] == 0xd65f03c0)
        g_zero_fn = addr;
}

enum { HELPER_STACK = 0x4000 };
typedef struct { _Alignas(16) unsigned char fiber[0x200]; _Alignas(16) unsigned char stack[HELPER_STACK]; } Helper;

static void ov_switch_to_fiber(SarCpu *c) {
    if (arg_x(c, 0)) { ret_x(c, g_api->call_original(c)); return; }
    if (sfmp_api_has_guest()) { g_api->fiber_to_thread(c); return; }
    if (!g_init_fn || !g_zero_fn || !g_current_fn) {
        sfmp_log("fiber: SwitchToFiber(0) and no way back to the thread's context (the sdk's fiber functions were not found)");
        ret_x(c, g_api->call_original(c));
        return;
    }
    if (!g_api->call(c, g_current_fn, 0)) return;   // already on the thread's own context
    Helper *h = calloc(1, sizeof *h);
    if (!h) return;
    uint64_t fiber = (uint64_t)(uintptr_t)h->fiber;
    // InitializeFiber(fiber, function, argument, stack, stack size, flags)
    g_api->call(c, g_init_fn, 6, fiber, g_zero_fn, (uint64_t)0, (uint64_t)(uintptr_t)h->stack, (uint64_t)HELPER_STACK, (uint64_t)0);
    c->x[0] = fiber;
    g_api->call_original(c);   // comes back when another context switches to this fiber again (maybe on another thread)
    if (g_final_fn) g_api->call(c, g_final_fn, 1, fiber);
    free(h);
}

static void fiber_loaded(void *user) {
    (void)user;
    g_init_fn = sfmp_sym("_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi");
    g_final_fn = sfmp_sym("_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE");
    g_current_fn = sfmp_sym("_ZN2nn2os15GetCurrentFiberEv");
    g_zero_fn = 0;
    if (g_api->function_starts) g_api->function_starts("sdk", find_zero, NULL);
    sfmp_log("fiber: SwitchToFiber(0) goes back to the thread's context %s (return-0 function %#llx)",
             g_init_fn && g_current_fn && g_zero_fn ? "through a helper fiber" : "NOT: the sdk's fiber functions were not found",
             (unsigned long long)g_zero_fn);
}

int fiber_install(void) {
    // not timed (prof.c): a switch comes back when the fiber is resumed, which says nothing of the time spent here
    if (!g_api->override_symbol(SWITCH_SYM, ov_switch_to_fiber)) {
        sfmp_log("fiber: override of nn::os::SwitchToFiber refused");
        return 0;
    }
    if (!sfmp_api_has_guest()) g_api->on_game_loaded(fiber_loaded, NULL);   // the helper fiber's parts
    return 1;
}
