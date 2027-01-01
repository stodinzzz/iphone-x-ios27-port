/* Stubs: SMP bringup, GSI runtime and hakios private-base helpers are later milestones. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
void psci_system_reset(void) { for (;;) { } }
unsigned darwin_slow_cores(void) { return 0; }
int darwin_bind_slow_core(unsigned n) { (void)n; return 0; }
int psci_sleep_wake_at(uint64_t x) { (void)x; return 0; }
void psci_smp_cpu_reached(unsigned cpu) { (void)cpu; }
void hakios_apple_pmgr_dump_ans(void) { }
int hakios_apple_pmgr_enable_id(uint16_t id) { (void)id; return 0; }
const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out) {
	(void)dir; (void)name; if (size) *size = 0; if (disk_out) *disk_out = -1; return NULL;
}
