/* Stubs: SMP bringup, GSI runtime and hakios private-base helpers are later milestones. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
void psci_system_reset(void) { for (;;) { } }
unsigned darwin_slow_cores(void) { return 0; }
int darwin_bind_slow_core(unsigned n) { (void)n; return 0; }
uint64_t psci_sleep_wake_at = 0;
void psci_smp_cpu_reached(uint32_t stage) { (void)stage; }
void hakios_apple_pmgr_dump_ans(void) { }
int hakios_apple_pmgr_enable_id(uint16_t id) { (void)id; return 0; }
const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out) {
	(void)dir; (void)name; if (size) *size = 0; if (disk_out) *disk_out = -1; return NULL;
}
/* Full PSCI SMP family — single-core bringup for now (SMP = later milestone). */
void psci_smp_init(void) { }
int psci_smp_start_cpu(int cpu) { (void)cpu; return 0; }
void psci_smp_cpu_running(void) { }
void psci_smp_cpu_off(void) { for (;;) { } }
void psci_smp_stop_others(void) { }
void psci_smp_stop_here(void) { for (;;) { } }
void psci_smp_cpu_sleep(void) { for (;;) { } }
void psci_smp_sleep_boot_cpu(void) { for (;;) { } }
int psci_smp_hvc = 0;
struct psci_smp_start_fault { uint64_t valid, mpidr, esr, elr, far, lr, sp; } psci_smp_start_fault;
