/* Forced into the test build: included after io.h, so the CRT keeps its own declaration of _commit. */
#include <io.h>
int savedata_test_flush(int fd);
#define _commit savedata_test_flush
