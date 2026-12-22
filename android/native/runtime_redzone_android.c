/* SPDX-License-Identifier: GPL-2.0-or-later
 * src/runtime_redzone.c rewrites guest leaf functions so a host signal frame pushed on the guest stack cannot clobber
 * their red zone. On ARM64 the guest runs under FEXCore, which delivers host signals on host stacks and keeps guest
 * code untouched, so nothing is rewritten and no address is a relocated stub. */
#include "runtime.h"

#include <stdio.h>

void runtime_redzone_set_cache(const char *directory) { (void)directory; }
void runtime_redzone_add_volatile(uint64_t offset, uint64_t length) { (void)offset; (void)length; }
void runtime_redzone_allow_branches(uint64_t begin, uint64_t end) { (void)begin; (void)end; }
uint64_t runtime_redzone_install(unsigned char *image, uint64_t size, const uint64_t *segments, uint64_t count) {
    (void)image; (void)size; (void)segments; (void)count;
    puts("Runtime: red-zone rewriting not needed (translated guest CPU)");
    return 0;
}
void runtime_redzone_after_fault(void *context) { (void)context; }
int runtime_redzone_site(uintptr_t rip, uint64_t *site) { (void)rip; (void)site; return 0; }
int runtime_redzone_function(uint64_t offset, uint64_t *begin) { (void)offset; (void)begin; return 0; }
int runtime_redzone_contains(uintptr_t address) { (void)address; return 0; }
