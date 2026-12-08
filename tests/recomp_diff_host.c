/* Host for the differential test (tests/recomp_diff.c): based at 0x10000 with a large .bss, so its
   own image reserves 0x10000-0x330000 before Windows places stacks and heaps there. */
#include <windows.h>
__declspec(dllimport) void diff_main(void);
char reserve[0x320000];
void start(void) { reserve[0] = 1; diff_main(); }
