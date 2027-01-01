/* Stub: SMP secondary-core bringup for A11 + GSI runtime symbols are later milestones. */
#include <stdint.h>
#include <stdbool.h>
void psci_system_reset(void) { for (;;) { } }
unsigned darwin_slow_cores(void) { return 0; }
int darwin_bind_slow_core(unsigned n) { (void)n; return 0; }
