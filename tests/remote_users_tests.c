#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include "runtime.h"

int runtime_log_printf(const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int written = vfprintf(stdout, format, args);
    va_end(args);
    return written;
}

uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    (void)table;
    (void)count;
    (void)nid;
    return 0;
}

static int failures;

static void check(int condition, const char *what) {
    if (!condition) {
        ++failures;
        printf("FAIL: %s\n", what);
    }
}

int main(void) {
    check(runtime_user_player(2) == 0, "the remote user is absent before a connection");
    runtime_user_login(2);
    runtime_user_login(2);
    check(runtime_user_player(2) == 2, "the remote user maps to player 2 exactly once");
    check(runtime_user_player(3) == 0, "the remote registration does not create player 3");
    printf("remote users: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
