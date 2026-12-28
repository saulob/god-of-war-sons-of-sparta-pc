/* The smallest mod there is, used by mods_tests.cpp and as the example of docs/MODS.md. It changes nothing in the game: it says
 * hello in the log and on the screen. EXAMPLE_RESULT and EXAMPLE_NO_START make the broken ones of the test. */
#include <stdio.h>

#include "sos_mod_api.h"

#ifndef EXAMPLE_RESULT
#define EXAMPLE_RESULT 1
#endif

#ifndef EXAMPLE_NO_START
SOS_MOD_EXPORT int sos_mod_start(const SosModHost *host, char *message, size_t message_size) {
    if (host->api_version != SOS_MOD_API_VERSION) return 0;
    const char *greeting = host->option(host, "greeting");
    host->log(host, greeting ? greeting : "no greeting");
    host->notice(host, "The example mod is on");
    snprintf(message, message_size, "saying %s in %s", greeting ? greeting : "nothing", host->build_key);
    return EXAMPLE_RESULT;
}
#else
SOS_MOD_EXPORT int something_else(void) { return 0; }
#endif
