/*
 * Apple iPhone X (D221AP / T8015) ANS2 NVMe internal SSD driver.
 *
 * Strictly READ-ONLY bring-up! Write/Trim/Format NVMe opcodes are NEVER
 * implemented or issued. Block/char device nodes (/dev/anvme0, /dev/ranvme0)
 * enforce EROFS on write.
 *
 * Boot arguments:
 *   apple_nvme=0          disable the driver
 *   apple_nvme_steps=1    read-only DeviceTree + PMGR probe (default)
 *   apple_nvme_steps=2    + PMGR power-on, SART read-only dump, ASC/NVMe MMIO ID read
 *   apple_nvme_steps=3    + RTKit handshake, NVMe Identify, read-only GPT/APFS probe
 *   apple_nvme_steps=4    + register read-only /dev/anvme0 & /dev/ranvme0
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/arm/protos.h>
#include <pexpert/device_tree.h>
#include <pexpert/pexpert.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>
#include <vm/vm_map.h>
#include <vm/pmap.h>

#include "board.h"
#include "kernel.h"
#include "hakios_compat.h"
#include "log.h"

HAKIOS_DEFINE_SAY(true)

#define HAKIOS_MMIO_SYNC
#include "mmio.h"
#include "time.h"

extern void hakios_apple_pmgr_dump_ans(void);
extern int  hakios_apple_pmgr_enable_id(uint16_t id);

/* ASC / T8015 Mailbox & CPU control offsets */
#define ASC_CPU_CTRL            0x0044u
#define ASC_CPU_CTRL_RUN        (1u << 4)
#define MBOX_CTRL_FULL          (1u << 16)
#define MBOX_CTRL_EMPTY         (1u << 17)
#define MBOX_T8015_A2I_CTRL     0x0108u
#define MBOX_T8015_I2A_CTRL     0x010cu
#define MBOX_ASC_A2I_CTRL       0x0110u
#define MBOX_ASC_I2A_CTRL       0x0114u
#define MBOX_ASC_A2I_SEND0      0x0800u
#define MBOX_ASC_A2I_SEND1      0x0808u
#define MBOX_ASC_I2A_RECV0      0x0830u
#define MBOX_ASC_I2A_RECV1      0x0838u

/* RTKit protocol constants */
#define RTKIT_EP_MGMT                   0u
#define RTKIT_EP_CRASHLOG               1u
#define RTKIT_EP_SYSLOG                 2u
#define RTKIT_EP_DEBUG                  3u
#define RTKIT_EP_IOREPORT               4u
#define RTKIT_EP_OSLOG                  8u
#define RTKIT_MGMT_TYPE_SHIFT           52u
#define RTKIT_MGMT_TYPE_MASK            0xffULL
#define RTKIT_MGMT_HELLO                1ULL
#define RTKIT_MGMT_HELLO_REPLY          2ULL
#define RTKIT_MGMT_STARTEP              5ULL
#define RTKIT_MGMT_SET_IOP_PWR          6ULL
#define RTKIT_MGMT_SET_IOP_PWR_ACK      7ULL
#define RTKIT_MGMT_EPMAP                8ULL
#define RTKIT_MGMT_EPMAP_REPLY          8ULL
#define RTKIT_MGMT_SET_AP_PWR           11ULL
#define RTKIT_MGMT_SET_AP_PWR_ACK       11ULL
#define RTKIT_PWR_ON                    0x20ULL

/* SART constants (Apple T8015 SART v1: cfg at 0x000, paddr at 0x040) */
#define SART_MAX_ENTRIES        16u
#define SART_V1_PADDR_OFF       0x040u
#define SART_V1_FLAGS_ALLOW     0x0f000000u

/* NVMe standard + Apple ANS2 MMIO register offsets */
#define NVME_REG_CAP_LO         0x0000u
#define NVME_REG_CAP_HI         0x0004u
#define NVME_REG_VS             0x0008u
#define NVME_REG_INTMS          0x000cu
#define NVME_REG_INTMC          0x0010u
#define NVME_REG_CC             0x0014u
#define NVME_REG_CSTS           0x001cu
#define NVME_REG_AQA            0x0024u
#define NVME_REG_ASQ_LO         0x0028u
#define NVME_REG_ASQ_HI         0x002cu
#define NVME_REG_ACQ_LO         0x0030u
#define NVME_REG_ACQ_HI         0x0034u
#define NVME_REG_DBS            0x1000u

#define ANS_BOOT_STATUS         0x1300u
#define ANS_BOOT_STATUS_OK      0xde71ce55u
#define ANS_MAX_PEND_CMDS_CTRL  0x1210u
#define ANS_LINEAR_SQ_CTRL      0x24908u
#define ANS_LINEAR_SQ_EN        (1u << 0)
#define ANS_ASQ_DB              0x24910u
#define ANS_IOSQ_DB             0x24914u

/* NVMe opcodes (strictly READ-ONLY subset) */
#define NVME_ADMIN_CREATE_SQ    0x01u
#define NVME_ADMIN_CREATE_CQ    0x05u
#define NVME_ADMIN_IDENTIFY     0x06u
#define NVME_NVM_READ           0x02u

#define ANVME_Q_DEPTH           64u
#define ANVME_SECTOR_SIZE       4096u
#define ANVME_MAX_XFER          (64u * 1024u)

#define MAX_DT_REGS             12u
#define MAX_DT_GATES            8u

struct nvme_sqe {
	uint32_t cdw0;
	uint32_t nsid;
	uint64_t rsvd2;
	uint64_t mptr;
	uint64_t prp1;
	uint64_t prp2;
	uint32_t cdw10;
	uint32_t cdw11;
	uint32_t cdw12;
	uint32_t cdw13;
	uint32_t cdw14;
	uint32_t cdw15;
} __attribute__((packed));

struct nvme_cqe {
	uint32_t dw0;
	uint32_t dw1;
	uint16_t sq_head;
	uint16_t sq_id;
	uint16_t cid;
	uint16_t status;
} __attribute__((packed));

struct dt_reg_range {
	uint64_t pa;
	uint64_t sz;
};

struct apple_nvme_state {
	int      mode;
	int      steps;
	uint64_t soc_base;

	/* /arm-io/ans */
	DTEntry  ans_ent;
	struct dt_reg_range ans_regs[MAX_DT_REGS];
	unsigned int ans_nregs;
	uint32_t ans_pgates[MAX_DT_GATES];
	unsigned int ans_npgates;
	uint32_t ans_cgates[MAX_DT_GATES];
	unsigned int ans_ncgates;
	uint32_t iop_version;
	uint32_t nvme_queue_entries;

	/* /arm-io/sart-ans */
	DTEntry  sart_ent;
	struct dt_reg_range sart_regs[MAX_DT_REGS];
	unsigned int sart_nregs;
	uint32_t sart_version;

	/* Mapped MMIO */
	vm_offset_t sart_va;
	vm_offset_t cpu_ctrl_va;
	vm_offset_t mbox_va;
	vm_offset_t nvme_va;
	uint32_t    mbox_a2i_ctrl;
	uint32_t    mbox_i2a_ctrl;
	bool        rtkit_ready;

	/* DMA rings & bounce buffer */
	vm_offset_t asq_va;
	uint64_t    asq_pa;
	vm_offset_t acq_va;
	uint64_t    acq_pa;
	vm_offset_t iosq_va;
	uint64_t    iosq_pa;
	vm_offset_t iocq_va;
	uint64_t    iocq_pa;
	vm_offset_t bounce_va;
	uint64_t    bounce_pa;

	uint16_t    asq_tail;
	uint16_t    acq_head;
	uint8_t     acq_phase;
	uint16_t    iosq_tail;
	uint16_t    iocq_head;
	uint8_t     iocq_phase;
	uint16_t    next_cid;
	uint32_t    db_stride;
	bool        linear_sq;

	/* Namespace 1 geometry */
	bool        nvme_ready;
	uint64_t    ns_sectors;
	uint32_t    sector_size;

	/* Block device */
	lck_mtx_t   io_lock;
	int         bmajor;
	int         cmajor;
};

static struct apple_nvme_state g_nvme;

static inline uint64_t
rd64(vm_offset_t addr)
{
	uint64_t v = *(volatile uint64_t *)addr;
	__asm__ volatile("dsb sy" ::: "memory");
	return v;
}

static inline void
wr64(vm_offset_t addr, uint64_t val)
{
	__asm__ volatile("dsb sy" ::: "memory");
	*(volatile uint64_t *)addr = val;
	__asm__ volatile("dsb sy" ::: "memory");
}

static bool
nvme_str_contains_ci(const char *hay, const char *needle)
{
	if (hay == NULL || needle == NULL || needle[0] == '\0') {
		return false;
	}
	size_t nlen = strlen(needle);
	for (size_t i = 0; hay[i] != '\0'; i++) {
		size_t j = 0;
		while (j < nlen && hay[i + j] != '\0') {
			char a = hay[i + j];
			char b = needle[j];
			if (a >= 'A' && a <= 'Z') a += ('a' - 'A');
			if (b >= 'A' && b <= 'Z') b += ('a' - 'A');
			if (a != b) break;
			j++;
		}
		if (j == nlen) {
			return true;
		}
	}
	return false;
}

static bool
nvme_name_interesting(const char *s)
{
	return nvme_str_contains_ci(s, "ans") ||
	       nvme_str_contains_ci(s, "nvme") ||
	       nvme_str_contains_ci(s, "sart") ||
	       nvme_str_contains_ci(s, "nand") ||
	       nvme_str_contains_ci(s, "storage") ||
	       nvme_str_contains_ci(s, "dart");
}

static unsigned int
nvme_read_u32_prop(DTEntry node, const char *prop_name, uint32_t *out, unsigned int max_cnt)
{
	void const *prop = NULL;
	unsigned int psz = 0;
	if (SecureDTGetProperty(node, prop_name, &prop, &psz) != kSuccess || prop == NULL || psz < 4u) {
		return 0;
	}
	unsigned int n = psz / 4u;
	if (n > max_cnt) n = max_cnt;
	memcpy(out, prop, n * 4u);
	return n;
}

static unsigned int
nvme_read_reg_prop(DTEntry node, struct dt_reg_range *out, unsigned int max_cnt)
{
	void const *prop = NULL;
	unsigned int psz = 0;
	if (SecureDTGetProperty(node, "reg", &prop, &psz) != kSuccess || prop == NULL || psz < 16u) {
		return 0;
	}
	const uint64_t *r = (const uint64_t *)prop;
	unsigned int npairs = psz / 16u;
	if (npairs > max_cnt) npairs = max_cnt;
	for (unsigned int i = 0; i < npairs; i++) {
		out[i].pa = r[i * 2u];
		out[i].sz = r[i * 2u + 1u];
	}
	return npairs;
}

static void
nvme_dump_u32_prop(DTEntry node, const char *prop_name, const char *prefix)
{
	void const *prop = NULL;
	unsigned int psz = 0;
	if (SecureDTGetProperty(node, prop_name, &prop, &psz) != kSuccess || prop == NULL || psz < 4u) {
		return;
	}
	const uint32_t *v = (const uint32_t *)prop;
	unsigned int n = psz / 4u;
	if (n > 12u) n = 12u;
	char buf[160];
	size_t pos = 0;
	buf[0] = '\0';
	for (unsigned int i = 0; i < n; i++) {
		int w = snprintf(buf + pos, sizeof(buf) - pos, "%s0x%x", i ? "," : "", v[i]);
		if (w > 0 && pos + (size_t)w < sizeof(buf)) {
			pos += (size_t)w;
		}
	}
	say("%s  %s (%uB) = [%s]\n", prefix, prop_name, psz, buf);
}

static void
nvme_dump_node_props(DTEntry node, const char *path)
{
	void const *prop = NULL;
	unsigned int psz = 0;
	char compat[96] = { 0 };
	char dtype[48] = { 0 };
	char role[32] = { 0 };

	if (SecureDTGetProperty(node, "compatible", &prop, &psz) == kSuccess && prop && psz > 0) {
		size_t n = psz < sizeof(compat) - 1 ? psz : sizeof(compat) - 1;
		for (size_t i = 0; i < n; i++) {
			char c = ((const char *)prop)[i];
			compat[i] = (c == '\0' && i + 1 < n) ? ',' : c;
		}
		compat[n] = '\0';
	}
	if (SecureDTGetProperty(node, "device_type", &prop, &psz) == kSuccess && prop && psz > 0) {
		size_t n = psz < sizeof(dtype) - 1 ? psz : sizeof(dtype) - 1;
		memcpy(dtype, prop, n);
		dtype[n] = '\0';
	}
	if (SecureDTGetProperty(node, "role", &prop, &psz) == kSuccess && prop && psz > 0) {
		size_t n = psz < sizeof(role) - 1 ? psz : sizeof(role) - 1;
		memcpy(role, prop, n);
		role[n] = '\0';
	}

	say("apple_nvme: DT %s compat='%s' type='%s' role='%s'\n",
	    path, compat, dtype, role);

	nvme_dump_u32_prop(node, "AAPL,phandle", "apple_nvme:");
	nvme_dump_u32_prop(node, "clock-gates", "apple_nvme:");
	nvme_dump_u32_prop(node, "power-gates", "apple_nvme:");
	nvme_dump_u32_prop(node, "clock-ids", "apple_nvme:");
	nvme_dump_u32_prop(node, "interrupt-parent", "apple_nvme:");
	nvme_dump_u32_prop(node, "interrupts", "apple_nvme:");
	nvme_dump_u32_prop(node, "iommu-parent", "apple_nvme:");
	nvme_dump_u32_prop(node, "iop-version", "apple_nvme:");
	nvme_dump_u32_prop(node, "sart-version", "apple_nvme:");
	nvme_dump_u32_prop(node, "nvme-queue-entries", "apple_nvme:");
	nvme_dump_u32_prop(node, "nvme-interrupt-idx", "apple_nvme:");
	nvme_dump_u32_prop(node, "region-base", "apple_nvme:");
	nvme_dump_u32_prop(node, "region-size", "apple_nvme:");
	nvme_dump_u32_prop(node, "power-managed", "apple_nvme:");

	if (SecureDTGetProperty(node, "reg", &prop, &psz) == kSuccess && prop && psz >= 16u) {
		const uint64_t *r = (const uint64_t *)prop;
		unsigned int npairs = psz / 16u;
		if (npairs > MAX_DT_REGS) npairs = MAX_DT_REGS;
		for (unsigned int i = 0; i < npairs; i++) {
			say("apple_nvme:   reg[%u] = 0x%llx (size 0x%llx)\n",
			    i, (unsigned long long)r[i * 2u], (unsigned long long)r[i * 2u + 1u]);
		}
	}
	if (SecureDTGetProperty(node, "namespaces", &prop, &psz) == kSuccess && prop && psz >= 4u) {
		nvme_dump_u32_prop(node, "namespaces", "apple_nvme:");
	}
}

static void
nvme_walk_dt(DTEntry node, const char *prefix, int depth, bool force_dump)
{
	OpaqueDTEntryIterator iter;
	DTEntry child = NULL;

	if (depth > 4 || SecureDTInitEntryIterator(node, &iter) != kSuccess) {
		return;
	}
	while (SecureDTIterateEntries(&iter, &child) == kSuccess) {
		void const *prop = NULL;
		unsigned int psz = 0;
		char name[48] = { 0 };
		char compat[64] = { 0 };
		char role[32] = { 0 };
		char path[160];

		if (SecureDTGetProperty(child, "name", &prop, &psz) == kSuccess && prop && psz > 0) {
			size_t n = psz < sizeof(name) - 1 ? psz : sizeof(name) - 1;
			memcpy(name, prop, n);
			name[n] = '\0';
		}
		if (SecureDTGetProperty(child, "compatible", &prop, &psz) == kSuccess && prop && psz > 0) {
			size_t n = psz < sizeof(compat) - 1 ? psz : sizeof(compat) - 1;
			for (size_t i = 0; i < n; i++) {
				char c = ((const char *)prop)[i];
				compat[i] = (c == '\0' && i + 1 < n) ? ',' : c;
			}
			compat[n] = '\0';
		}
		if (SecureDTGetProperty(child, "role", &prop, &psz) == kSuccess && prop && psz > 0) {
			size_t n = psz < sizeof(role) - 1 ? psz : sizeof(role) - 1;
			memcpy(role, prop, n);
			role[n] = '\0';
		}

		snprintf(path, sizeof(path), "%s/%s", prefix, name);
		bool hit = force_dump ||
		           nvme_name_interesting(name) ||
		           nvme_name_interesting(compat) ||
		           nvme_name_interesting(role);
		if (hit) {
			nvme_dump_node_props(child, path);
		}
		if (strcmp(path, "/arm-io/ans") == 0) {
			g_nvme.ans_ent = child;
			g_nvme.ans_nregs = nvme_read_reg_prop(child, g_nvme.ans_regs, MAX_DT_REGS);
			g_nvme.ans_npgates = nvme_read_u32_prop(child, "power-gates", g_nvme.ans_pgates, MAX_DT_GATES);
			g_nvme.ans_ncgates = nvme_read_u32_prop(child, "clock-gates", g_nvme.ans_cgates, MAX_DT_GATES);
			(void)nvme_read_u32_prop(child, "iop-version", &g_nvme.iop_version, 1);
			(void)nvme_read_u32_prop(child, "nvme-queue-entries", &g_nvme.nvme_queue_entries, 1);
		} else if (strcmp(path, "/arm-io/sart-ans") == 0) {
			g_nvme.sart_ent = child;
			g_nvme.sart_nregs = nvme_read_reg_prop(child, g_nvme.sart_regs, MAX_DT_REGS);
			(void)nvme_read_u32_prop(child, "sart-version", &g_nvme.sart_version, 1);
		}
		nvme_walk_dt(child, path, depth + 1, hit);
	}
}

static uint64_t
nvme_phys_addr(uint64_t dt_addr)
{
	if (dt_addr < 0x100000000ULL) {
		return g_nvme.soc_base + dt_addr;
	}
	return dt_addr;
}

static int
sart_add_region(uint64_t pa, uint64_t size)
{
	if (g_nvme.sart_va == 0 || (pa & 0xfffULL) != 0 || size == 0) {
		return -1;
	}
	uint32_t pages = (uint32_t)((size + 0xfffULL) >> 12);
	uint32_t pfn = (uint32_t)(pa >> 12);
	for (unsigned int i = 0; i < SART_MAX_ENTRIES; i++) {
		uint32_t cur_cfg = rd(g_nvme.sart_va + i * 4u);
		if (cur_cfg == 0) {
			wr(g_nvme.sart_va + SART_V1_PADDR_OFF + i * 4u, pfn);
			wr(g_nvme.sart_va + i * 4u, SART_V1_FLAGS_ALLOW | (pages & 0x00ffffffu));
			say("apple_nvme: SART slot[%u] <- pa=0x%llx pfn=0x%x pages=%u\n",
			    i, (unsigned long long)pa, pfn, pages);
			return 0;
		}
	}
	say("apple_nvme: SART no free slots for pa=0x%llx\n", (unsigned long long)pa);
	return -1;
}

static int
ans_mbox_send(uint8_t ep, uint64_t msg0)
{
	for (int i = 0; i < 5000; i++) {
		if ((rd(g_nvme.mbox_va + g_nvme.mbox_a2i_ctrl) & MBOX_CTRL_FULL) == 0u) {
			wr64(g_nvme.mbox_va + MBOX_ASC_A2I_SEND0, msg0);
			wr64(g_nvme.mbox_va + MBOX_ASC_A2I_SEND1, (uint64_t)ep);
			return 0;
		}
		spin_us(20);
	}
	return -1;
}

static bool
ans_mbox_try_recv(uint8_t *ep_out, uint64_t *msg0_out)
{
	uint32_t ctrl = rd(g_nvme.mbox_va + g_nvme.mbox_i2a_ctrl);
	if (ctrl == 0 || (ctrl & MBOX_CTRL_EMPTY) != 0) {
		return false;
	}
	uint64_t m0 = rd64(g_nvme.mbox_va + MBOX_ASC_I2A_RECV0);
	uint64_t m1 = rd64(g_nvme.mbox_va + MBOX_ASC_I2A_RECV1);
	if (ep_out) *ep_out = (uint8_t)(m1 & 0xffu);
	if (msg0_out) *msg0_out = m0;
	return true;
}

static int
ans_rtkit_mgmt_send(uint64_t type, uint64_t payload)
{
	uint64_t msg = (payload & ~(RTKIT_MGMT_TYPE_MASK << RTKIT_MGMT_TYPE_SHIFT)) |
	               ((type & RTKIT_MGMT_TYPE_MASK) << RTKIT_MGMT_TYPE_SHIFT);
	return ans_mbox_send(RTKIT_EP_MGMT, msg);
}

static int
ans_rtkit_boot(void)
{
	if (g_nvme.mbox_va == 0) {
		return -1;
	}
	vm_offset_t cva = g_nvme.cpu_ctrl_va ? g_nvme.cpu_ctrl_va : g_nvme.mbox_va;
	uint32_t cpu_ctrl = rd(cva + ASC_CPU_CTRL);
	if ((cpu_ctrl & ASC_CPU_CTRL_RUN) == 0) {
		wr(cva + ASC_CPU_CTRL, cpu_ctrl | ASC_CPU_CTRL_RUN);
		say("apple_nvme: unhalted ANS2 IOP CPU (0x%x -> 0x%x)\n",
		    cpu_ctrl, rd(cva + ASC_CPU_CTRL));
	}

	/* Auto-detect T8015 (0x108/0x10c) vs ASC (0x110/0x114) once mailbox wakes */
	for (int w = 0; w < 500; w++) {
		uint32_t t_i2a = rd(g_nvme.mbox_va + MBOX_T8015_I2A_CTRL);
		uint32_t a_i2a = rd(g_nvme.mbox_va + MBOX_ASC_I2A_CTRL);
		if (t_i2a != 0) {
			g_nvme.mbox_a2i_ctrl = MBOX_T8015_A2I_CTRL;
			g_nvme.mbox_i2a_ctrl = MBOX_T8015_I2A_CTRL;
			break;
		}
		if (a_i2a != 0) {
			g_nvme.mbox_a2i_ctrl = MBOX_ASC_A2I_CTRL;
			g_nvme.mbox_i2a_ctrl = MBOX_ASC_I2A_CTRL;
			break;
		}
		spin_us(200);
	}
	say("apple_nvme: MBOX active ctrl=(a2i=0x%x i2a=0x%x) vals=(0x%x,0x%x)\n",
	    g_nvme.mbox_a2i_ctrl, g_nvme.mbox_i2a_ctrl,
	    rd(g_nvme.mbox_va + g_nvme.mbox_a2i_ctrl),
	    rd(g_nvme.mbox_va + g_nvme.mbox_i2a_ctrl));

	uint64_t ep_bmap = 0;
	bool epmap_done = false;
	bool iop_pwr_acked = false;
	bool ap_pwr_acked = false;
	g_nvme.rtkit_ready = false;

	for (int t = 0; t < 3000; t++) {
		uint8_t ep = 0;
		uint64_t m0 = 0;
		while (ans_mbox_try_recv(&ep, &m0)) {
			uint64_t type = (m0 >> RTKIT_MGMT_TYPE_SHIFT) & RTKIT_MGMT_TYPE_MASK;
			if (ep == RTKIT_EP_MGMT) {
				if (type == RTKIT_MGMT_HELLO) {
					uint32_t maxv = (uint32_t)((m0 >> 16) & 0xffffu);
					uint32_t want = maxv < 12u ? maxv : 12u;
					say("apple_nvme: RTKit HELLO max=%u -> reply v%u\n", maxv, want);
					(void)ans_rtkit_mgmt_send(RTKIT_MGMT_HELLO_REPLY,
					    (uint64_t)want | ((uint64_t)want << 16));
				} else if (type == RTKIT_MGMT_EPMAP) {
					uint64_t base = (m0 >> 32) & 0x7ULL;
					uint32_t bmap = (uint32_t)(m0 & 0xffffffffu);
					bool last = ((m0 >> 51) & 1ULL) != 0ULL;
					if (base < 2u) {
						ep_bmap |= ((uint64_t)bmap << (base * 32u));
					}
					say("apple_nvme: RTKit EPMAP base=%llu bmap=0x%08x last=%d\n",
					    (unsigned long long)base, bmap, last ? 1 : 0);
					(void)ans_rtkit_mgmt_send(RTKIT_MGMT_EPMAP_REPLY,
					    (base << 32) | (last ? (1ULL << 51) : 1ULL));
					if (last && !epmap_done) {
						epmap_done = true;
						for (uint32_t sep = 1; sep < 64u; sep++) {
							if (ep_bmap & (1ULL << sep)) {
								(void)ans_rtkit_mgmt_send(RTKIT_MGMT_STARTEP,
								    ((uint64_t)sep << 32) | (1ULL << 1));
							}
						}
						(void)ans_rtkit_mgmt_send(RTKIT_MGMT_SET_IOP_PWR, 0x220ULL);
					}
				} else if (type == RTKIT_MGMT_SET_IOP_PWR_ACK) {
					say("apple_nvme: RTKit IOP_PWR_ACK state=0x%llx\n",
					    (unsigned long long)(m0 & 0xffffULL));
					iop_pwr_acked = true;
					(void)ans_rtkit_mgmt_send(RTKIT_MGMT_SET_AP_PWR, 0x220ULL);
				} else if (type == RTKIT_MGMT_SET_AP_PWR_ACK) {
					say("apple_nvme: RTKit AP_PWR_ACK state=0x%llx\n",
					    (unsigned long long)(m0 & 0xffffULL));
					ap_pwr_acked = true;
					g_nvme.rtkit_ready = true;
				} else {
					say("apple_nvme: RTKit MGMT rx type=%llu m0=0x%016llx\n",
					    (unsigned long long)type, (unsigned long long)m0);
				}
			} else if (type == 1ULL && (ep == RTKIT_EP_CRASHLOG || ep == RTKIT_EP_SYSLOG ||
			    ep == RTKIT_EP_IOREPORT || ep == RTKIT_EP_OSLOG)) {
				uint32_t npages = (uint32_t)((m0 >> 44) & 0xffu);
				uint64_t req_iova = m0 & 0xfffffffffffULL;
				if (npages == 0) npages = 1;
				vm_size_t bytes = (vm_size_t)npages * PAGE_SIZE;
				uint64_t cpa = req_iova;
				vm_offset_t cva = 0;
				if (req_iova == 0 && bytes <= 1024u * 1024u &&
				    kmem_alloc_contig(kernel_map, &cva, bytes, PAGE_MASK, 0, 0,
				    KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_OSFMK) == KERN_SUCCESS) {
					memset((void *)cva, 0, bytes);
					FlushPoC_DcacheRegion(cva, (unsigned)bytes);
					cpa = (uint64_t)kvtophys(cva);
					(void)sart_add_region(cpa, bytes);
				}
				say("apple_nvme: RTKit ep=%u BUF_REQ npages=%u -> pa=0x%llx\n",
				    ep, npages, (unsigned long long)cpa);
				uint64_t breply = (1ULL << 52) | ((uint64_t)npages << 44) |
				    (cpa & 0xfffffffffffULL);
				(void)ans_mbox_send(ep, breply);
			} else {
				say("apple_nvme: RTKit rx ep=%u type=%llu m0=0x%016llx\n",
				    ep, (unsigned long long)type, (unsigned long long)m0);
			}
		}
		if (g_nvme.nvme_va != 0 && rd(g_nvme.nvme_va + ANS_BOOT_STATUS) == ANS_BOOT_STATUS_OK) {
			say("apple_nvme: ANS_BOOT_STATUS=0xde71ce55 ready at t=%d (iop_pwr=%d ap_pwr=%d)\n",
			    t, iop_pwr_acked ? 1 : 0, ap_pwr_acked ? 1 : 0);
			g_nvme.rtkit_ready = true;
			break;
		}
		if (epmap_done && !iop_pwr_acked && t == 300) {
			say("apple_nvme: trying RTKit SET_IOP_PWR(0x20) fallback\n");
			(void)ans_rtkit_mgmt_send(RTKIT_MGMT_SET_IOP_PWR, RTKIT_PWR_ON);
			(void)ans_rtkit_mgmt_send(RTKIT_MGMT_SET_AP_PWR, RTKIT_PWR_ON);
		}
		if (ap_pwr_acked || (iop_pwr_acked && t > 400)) {
			g_nvme.rtkit_ready = true;
			break;
		}
		spin_us(1000);
	}
	if (!g_nvme.rtkit_ready) {
		say("apple_nvme: RTKit handshake timeout (epmap=%d iop_pwr=%d ap_pwr=%d boot_st=0x%08x)\n",
		    epmap_done ? 1 : 0, iop_pwr_acked ? 1 : 0, ap_pwr_acked ? 1 : 0,
		    g_nvme.nvme_va ? rd(g_nvme.nvme_va + ANS_BOOT_STATUS) : 0u);
		return -1;
	}
	return 0;
}

static int
nvme_alloc_dma(vm_offset_t *va_out, uint64_t *pa_out, vm_size_t sz)
{
	vm_offset_t va = 0;
	if (kmem_alloc_contig(kernel_map, &va, sz, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_DATA, VM_KERN_MEMORY_OSFMK) != KERN_SUCCESS) {
		return -1;
	}
	memset((void *)va, 0, sz);
	FlushPoC_DcacheRegion(va, (unsigned)sz);
	uint64_t pa = (uint64_t)kvtophys(va);
	if (sart_add_region(pa, sz) != 0) {
		kmem_free(kernel_map, va, sz);
		return -1;
	}
	*va_out = va;
	*pa_out = pa;
	return 0;
}

static int
nvme_submit_sync(bool is_admin, struct nvme_sqe *cmd, uint32_t *dw0_out)
{
	volatile struct nvme_sqe *sq = (volatile struct nvme_sqe *)(is_admin ? g_nvme.asq_va : g_nvme.iosq_va);
	volatile struct nvme_cqe *cq = (volatile struct nvme_cqe *)(is_admin ? g_nvme.acq_va : g_nvme.iocq_va);
	uint16_t *tailp = is_admin ? &g_nvme.asq_tail : &g_nvme.iosq_tail;
	uint16_t *headp = is_admin ? &g_nvme.acq_head : &g_nvme.iocq_head;
	uint8_t *phasep = is_admin ? &g_nvme.acq_phase : &g_nvme.iocq_phase;

	uint16_t cid = ++g_nvme.next_cid;
	cmd->cdw0 = (cmd->cdw0 & 0x0000ffffu) | ((uint32_t)cid << 16);

	uint16_t tail = *tailp;
	memcpy((void *)&sq[tail], cmd, sizeof(*cmd));
	FlushPoC_DcacheRegion((vm_offset_t)&sq[tail], sizeof(*cmd));
	__asm__ volatile("dsb sy" ::: "memory");
	tail = (uint16_t)((tail + 1u) % ANVME_Q_DEPTH);
	*tailp = tail;

	if (g_nvme.linear_sq) {
		wr(g_nvme.nvme_va + (is_admin ? ANS_ASQ_DB : ANS_IOSQ_DB), tail);
	} else {
		uint32_t db_off = NVME_REG_DBS + (is_admin ? 0u : 2u) * (4u << g_nvme.db_stride);
		wr(g_nvme.nvme_va + db_off, tail);
	}

	uint16_t head = *headp;
	uint8_t phase = *phasep;
	for (int t = 0; t < 50000; t++) {
		FlushPoC_DcacheRegion((vm_offset_t)&cq[head], sizeof(struct nvme_cqe));
		uint16_t st = cq[head].status;
		if ((st & 1u) == phase) {
			uint16_t sc = (uint16_t)((st >> 1) & 0x7ffu);
			if (dw0_out) *dw0_out = cq[head].dw0;
			head = (uint16_t)((head + 1u) % ANVME_Q_DEPTH);
			if (head == 0) phase ^= 1u;
			*headp = head;
			*phasep = phase;
			uint32_t cq_db = NVME_REG_DBS + (is_admin ? 1u : 3u) * (4u << g_nvme.db_stride);
			wr(g_nvme.nvme_va + cq_db, head);
			return sc == 0 ? 0 : -(int)sc;
		}
		spin_us(10);
	}
	return -ETIMEDOUT;
}

static int
nvme_read_lba_ro(uint64_t lba, uint32_t nlbas, void *dst)
{
	if (nlbas == 0 || (uint64_t)nlbas * g_nvme.sector_size > ANVME_MAX_XFER) {
		return EINVAL;
	}
	struct nvme_sqe cmd;
	memset(&cmd, 0, sizeof(cmd));
	cmd.cdw0 = NVME_NVM_READ;
	cmd.nsid = 1;
	cmd.prp1 = g_nvme.bounce_pa;
	uint32_t bytes = nlbas * g_nvme.sector_size;
	if (bytes > 4096u) {
		cmd.prp2 = g_nvme.bounce_pa + 4096u;
	}
	cmd.cdw10 = (uint32_t)(lba & 0xffffffffULL);
	cmd.cdw11 = (uint32_t)(lba >> 32);
	cmd.cdw12 = nlbas - 1u;

	int rc = nvme_submit_sync(false, &cmd, NULL);
	if (rc == 0 && dst != NULL) {
		FlushPoC_DcacheRegion(g_nvme.bounce_va, bytes);
		memcpy(dst, (const void *)g_nvme.bounce_va, bytes);
	}
	return rc == 0 ? 0 : EIO;
}

static void
nvme_step2_readonly_mmio_probe(void)
{
	say("apple_nvme: Step 2 (READ-ONLY) — PMGR power-on + SART/ASC/NVMe MMIO probe\n");

	for (unsigned int i = 0; i < g_nvme.ans_npgates; i++) {
		int rc = hakios_apple_pmgr_enable_id((uint16_t)g_nvme.ans_pgates[i]);
		say("apple_nvme: pmgr power-gate[0x%x] rc=%d\n", g_nvme.ans_pgates[i], rc);
	}
	for (unsigned int i = 0; i < g_nvme.ans_ncgates; i++) {
		int rc = hakios_apple_pmgr_enable_id((uint16_t)g_nvme.ans_cgates[i]);
		say("apple_nvme: pmgr clock-gate[0x%x] rc=%d\n", g_nvme.ans_cgates[i], rc);
	}
	sleep_ms(10);

	if (g_nvme.sart_nregs > 0 && g_nvme.sart_regs[0].sz >= 0x1000u) {
		uint64_t spa = nvme_phys_addr(g_nvme.sart_regs[0].pa);
		g_nvme.sart_va = ml_io_map((vm_offset_t)spa, (vm_size_t)g_nvme.sart_regs[0].sz);
		if (g_nvme.sart_va != 0) {
			say("apple_nvme: SART pa=0x%llx va=%#lx ver=%u (non-zero regs in 0x000..0x800):\n",
			    (unsigned long long)spa, (unsigned long)g_nvme.sart_va, g_nvme.sart_version);
			for (unsigned int off = 0; off < 0x800u; off += 4u) {
				uint32_t v = rd(g_nvme.sart_va + off);
				if (v != 0) {
					say("apple_nvme:   SART+0x%03x = 0x%08x\n", off, v);
				}
			}
		}
	}

	for (unsigned int i = 0; i < g_nvme.ans_nregs && i < 6u; i++) {
		uint64_t pa = nvme_phys_addr(g_nvme.ans_regs[i].pa);
		uint64_t sz = g_nvme.ans_regs[i].sz;
		if (sz < 0x1000u) {
			continue;
		}
		vm_offset_t va = ml_io_map((vm_offset_t)pa, (vm_size_t)sz);
		if (va == 0) {
			continue;
		}
		uint32_t r0 = rd(va + 0x00u);
		uint32_t r4 = rd(va + 0x04u);
		uint32_t r8 = rd(va + 0x08u);
		uint32_t r14 = rd(va + NVME_REG_CC);
		uint32_t r1c = rd(va + NVME_REG_CSTS);
		say("apple_nvme: ans reg[%u] pa=0x%llx sz=0x%llx: +0x00=0x%08x +0x04=0x%08x +0x08=0x%08x CC=0x%08x CSTS=0x%08x\n",
		    i, (unsigned long long)pa, (unsigned long long)sz, r0, r4, r8, r14, r1c);
		if (g_nvme.nvme_va == 0 && (r8 & 0xffff0000u) == 0x00010000u && sz >= 0x4000u) {
			g_nvme.nvme_va = va;
			say("apple_nvme:   -> identified NVMe controller MMIO at reg[%u] BOOT_STATUS=0x%08x\n",
			    i, rd(va + ANS_BOOT_STATUS));
			if (sz >= 0x25000u) {
				uint32_t lsq = rd(va + ANS_LINEAR_SQ_CTRL);
				say("apple_nvme:   ANS_LINEAR_SQ_CTRL(+0x24908)=0x%08x\n", lsq);
			}
		}
		if (i == 0u && sz >= 0xc000u) {
			uint32_t akf_a2i = rd(va + 0x8000u + MBOX_T8015_A2I_CTRL);
			uint32_t akf_i2a = rd(va + 0x8000u + MBOX_T8015_I2A_CTRL);
			uint32_t asc_a2i = rd(va + 0x8000u + MBOX_ASC_A2I_CTRL);
			uint32_t asc_i2a = rd(va + 0x8000u + MBOX_ASC_I2A_CTRL);
			say("apple_nvme:   reg[0]+0x8000 AKF_T8015=(0x%x,0x%x) AKF_ASC=(0x%x,0x%x)\n",
			    akf_a2i, akf_i2a, asc_a2i, asc_i2a);
			if ((akf_a2i | akf_i2a | asc_a2i | asc_i2a) != 0) {
				g_nvme.mbox_va = va + 0x8000u;
				g_nvme.mbox_a2i_ctrl = (akf_i2a != 0) ? MBOX_T8015_A2I_CTRL : MBOX_ASC_A2I_CTRL;
				g_nvme.mbox_i2a_ctrl = (akf_i2a != 0) ? MBOX_T8015_I2A_CTRL : MBOX_ASC_I2A_CTRL;
				say("apple_nvme:   -> bound AKF mailbox at reg[0]+0x8000\n");
			}
		}
		if (i == 1u && sz == 0x2000u) {
			g_nvme.cpu_ctrl_va = va;
			say("apple_nvme:   -> CPU_CTRL at reg[1] (+0x44=0x%08x)\n",
			    rd(va + ASC_CPU_CTRL));
			if (g_nvme.mbox_va == 0) {
				g_nvme.mbox_va = va;
				g_nvme.mbox_a2i_ctrl = MBOX_T8015_A2I_CTRL;
				g_nvme.mbox_i2a_ctrl = MBOX_T8015_I2A_CTRL;
			}
		}
	}
}

static void
nvme_step3_init_and_probe_gpt(void)
{
	if (g_nvme.nvme_va == 0 || g_nvme.sart_va == 0) {
		say("apple_nvme: Step 3 aborted (nvme_va=%#lx sart_va=%#lx)\n",
		    (unsigned long)g_nvme.nvme_va, (unsigned long)g_nvme.sart_va);
		return;
	}
	if (g_nvme.mbox_va != 0) {
		if (ans_rtkit_boot() != 0) {
			return;
		}
		uint32_t bst = 0;
		for (int t = 0; t < 2000; t++) {
			bst = rd(g_nvme.nvme_va + ANS_BOOT_STATUS);
			if (bst == ANS_BOOT_STATUS_OK) {
				break;
			}
			spin_us(500);
		}
		say("apple_nvme: ANS_BOOT_STATUS=0x%08x (%s)\n",
		    bst, bst == ANS_BOOT_STATUS_OK ? "OK" : "NOT_READY");
		if (bst != ANS_BOOT_STATUS_OK) {
			return;
		}
	}

	if (nvme_alloc_dma(&g_nvme.asq_va, &g_nvme.asq_pa, PAGE_SIZE) != 0 ||
	    nvme_alloc_dma(&g_nvme.acq_va, &g_nvme.acq_pa, PAGE_SIZE) != 0 ||
	    nvme_alloc_dma(&g_nvme.iosq_va, &g_nvme.iosq_pa, PAGE_SIZE) != 0 ||
	    nvme_alloc_dma(&g_nvme.iocq_va, &g_nvme.iocq_pa, PAGE_SIZE) != 0 ||
	    nvme_alloc_dma(&g_nvme.bounce_va, &g_nvme.bounce_pa, ANVME_MAX_XFER) != 0) {
		say("apple_nvme: DMA allocation failed\n");
		return;
	}

	uint32_t cap_lo = rd(g_nvme.nvme_va + NVME_REG_CAP_LO);
	uint32_t cap_hi = rd(g_nvme.nvme_va + NVME_REG_CAP_HI);
	g_nvme.db_stride = (cap_hi >> 0) & 0xfu;
	say("apple_nvme: NVMe CAP=0x%08x%08x db_stride=%u\n", cap_hi, cap_lo, g_nvme.db_stride);

	/* Reset controller */
	wr(g_nvme.nvme_va + NVME_REG_CC, 0);
	for (int t = 0; t < 5000 && (rd(g_nvme.nvme_va + NVME_REG_CSTS) & 1u); t++) {
		spin_us(100);
	}

	g_nvme.asq_tail = 0;
	g_nvme.acq_head = 0;
	g_nvme.acq_phase = 1;
	g_nvme.iosq_tail = 0;
	g_nvme.iocq_head = 0;
	g_nvme.iocq_phase = 1;

	wr(g_nvme.nvme_va + NVME_REG_AQA, ((ANVME_Q_DEPTH - 1u) << 16) | (ANVME_Q_DEPTH - 1u));
	wr(g_nvme.nvme_va + NVME_REG_ASQ_LO, (uint32_t)g_nvme.asq_pa);
	wr(g_nvme.nvme_va + NVME_REG_ASQ_HI, (uint32_t)(g_nvme.asq_pa >> 32));
	wr(g_nvme.nvme_va + NVME_REG_ACQ_LO, (uint32_t)g_nvme.acq_pa);
	wr(g_nvme.nvme_va + NVME_REG_ACQ_HI, (uint32_t)(g_nvme.acq_pa >> 32));

	wr(g_nvme.nvme_va + NVME_REG_CC, (4u << 20) | (6u << 16) | 1u);
	for (int t = 0; t < 10000 && !(rd(g_nvme.nvme_va + NVME_REG_CSTS) & 1u); t++) {
		spin_us(100);
	}
	if (!(rd(g_nvme.nvme_va + NVME_REG_CSTS) & 1u)) {
		say("apple_nvme: NVMe CSTS.RDY timeout (CSTS=0x%08x)\n",
		    rd(g_nvme.nvme_va + NVME_REG_CSTS));
		return;
	}

	/* Identify Controller (CNS=1) */
	struct nvme_sqe cmd;
	memset(&cmd, 0, sizeof(cmd));
	cmd.cdw0 = NVME_ADMIN_IDENTIFY;
	cmd.prp1 = g_nvme.bounce_pa;
	cmd.cdw10 = 1;
	if (nvme_submit_sync(true, &cmd, NULL) != 0) {
		say("apple_nvme: Identify Controller failed\n");
		return;
	}
	const char *id = (const char *)g_nvme.bounce_va;
	say("apple_nvme: Controller Model='%.40s' FW='%.8s'\n", id + 24, id + 64);

	/* Identify Namespace 1 (CNS=0) */
	memset(&cmd, 0, sizeof(cmd));
	cmd.cdw0 = NVME_ADMIN_IDENTIFY;
	cmd.nsid = 1;
	cmd.prp1 = g_nvme.bounce_pa;
	cmd.cdw10 = 0;
	if (nvme_submit_sync(true, &cmd, NULL) != 0) {
		say("apple_nvme: Identify NS1 failed\n");
		return;
	}
	uint64_t nsze = *(const uint64_t *)(g_nvme.bounce_va + 0);
	uint8_t flbas = *(const uint8_t *)(g_nvme.bounce_va + 26) & 0xfu;
	uint8_t lbads = *(const uint8_t *)(g_nvme.bounce_va + 128 + flbas * 4u + 2u);
	g_nvme.sector_size = (lbads >= 9u && lbads <= 16u) ? (1u << lbads) : ANVME_SECTOR_SIZE;
	g_nvme.ns_sectors = nsze;
	say("apple_nvme: NS1 sectors=%llu sector_size=%u (%llu MB)\n",
	    (unsigned long long)nsze, g_nvme.sector_size,
	    (unsigned long long)((nsze * g_nvme.sector_size) / (1024ULL * 1024ULL)));

	/* Create IO CQ (qid=1) & IO SQ (qid=1) */
	memset(&cmd, 0, sizeof(cmd));
	cmd.cdw0 = NVME_ADMIN_CREATE_CQ;
	cmd.prp1 = g_nvme.iocq_pa;
	cmd.cdw10 = ((ANVME_Q_DEPTH - 1u) << 16) | 1u;
	cmd.cdw11 = 1u;
	if (nvme_submit_sync(true, &cmd, NULL) != 0) {
		say("apple_nvme: Create IO CQ failed\n");
		return;
	}
	memset(&cmd, 0, sizeof(cmd));
	cmd.cdw0 = NVME_ADMIN_CREATE_SQ;
	cmd.prp1 = g_nvme.iosq_pa;
	cmd.cdw10 = ((ANVME_Q_DEPTH - 1u) << 16) | 1u;
	cmd.cdw11 = (1u << 16) | 1u;
	if (nvme_submit_sync(true, &cmd, NULL) != 0) {
		say("apple_nvme: Create IO SQ failed\n");
		return;
	}
	g_nvme.nvme_ready = true;

	/* Read-only GPT header + partition table check (LBA 1..5) */
	uint8_t sec[4096];
	if (nvme_read_lba_ro(1, 1, sec) == 0) {
		uint64_t sig = *(const uint64_t *)sec;
		say("apple_nvme: LBA 1 signature=0x%016llx (%s)\n",
		    (unsigned long long)sig,
		    sig == 0x5452415020494645ULL ? "EFI PART GPT" : "non-GPT");
		if (sig == 0x5452415020494645ULL) {
			uint64_t part_lba = *(const uint64_t *)(sec + 72);
			uint32_t num_parts = *(const uint32_t *)(sec + 80);
			uint32_t part_sz = *(const uint32_t *)(sec + 84);
			say("apple_nvme: GPT part_lba=%llu num_parts=%u part_sz=%u\n",
			    (unsigned long long)part_lba, num_parts, part_sz);
			if (part_sz == 128u && num_parts > 0 && part_lba >= 2) {
				uint32_t per_lba = g_nvme.sector_size / 128u;
				uint32_t max_p = num_parts > 32u ? 32u : num_parts;
				for (uint32_t p = 0; p < max_p; p++) {
					if ((p % per_lba) == 0) {
						if (nvme_read_lba_ro(part_lba + (p / per_lba), 1, sec) != 0) {
							break;
						}
					}
					const uint8_t *e = sec + (p % per_lba) * 128u;
					uint64_t first_lba = *(const uint64_t *)(e + 32);
					uint64_t last_lba = *(const uint64_t *)(e + 40);
					if (first_lba == 0 && last_lba == 0) {
						continue;
					}
					char pname[37];
					for (int k = 0; k < 36; k++) {
						uint16_t ch = *(const uint16_t *)(e + 56 + k * 2);
						pname[k] = (ch >= 32 && ch < 127) ? (char)ch : (ch == 0 ? '\0' : '?');
						if (ch == 0) break;
					}
					pname[36] = '\0';
					uint64_t mb = ((last_lba - first_lba + 1ULL) * g_nvme.sector_size) / (1024ULL * 1024ULL);
					say("apple_nvme:   GPT[%u] '%s' lba=%llu..%llu (%llu MB)\n",
					    p, pname, (unsigned long long)first_lba, (unsigned long long)last_lba, (unsigned long long)mb);
				}
			}
		}
	}
}

/* Strictly READ-ONLY block/char device interface (/dev/anvme0) */
static int
anvme_dev_open(__unused dev_t dev, int flags, __unused int devtype, __unused proc_t p)
{
	if (!g_nvme.nvme_ready) return ENXIO;
	if (flags & FWRITE) return EROFS;
	return 0;
}

static int
anvme_dev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	return 0;
}

static void
anvme_dev_strategy(buf_t bp)
{
	if (!g_nvme.nvme_ready) {
		buf_seterror(bp, ENXIO);
		buf_biodone(bp);
		return;
	}
	if ((buf_flags(bp) & B_READ) == 0) {
		buf_seterror(bp, EROFS);
		buf_biodone(bp);
		return;
	}
	uint64_t off = (uint64_t)buf_blkno(bp) * 512ULL;
	uint32_t cnt = buf_count(bp);
	if ((off % g_nvme.sector_size) != 0 || (cnt % g_nvme.sector_size) != 0) {
		buf_seterror(bp, EINVAL);
		buf_biodone(bp);
		return;
	}
	uint64_t lba = off / g_nvme.sector_size;
	uint32_t nlbas = cnt / g_nvme.sector_size;
	lck_mtx_lock(&g_nvme.io_lock);
	int err = nvme_read_lba_ro(lba, nlbas, (void *)buf_dataptr(bp));
	lck_mtx_unlock(&g_nvme.io_lock);
	if (err) buf_seterror(bp, err);
	buf_biodone(bp);
}

static int
anvme_dev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused proc_t p)
{
	if (!g_nvme.nvme_ready) return ENXIO;
	switch (cmd) {
	case DKIOCGETBLOCKSIZE:
		*(uint32_t *)data = g_nvme.sector_size;
		return 0;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = g_nvme.ns_sectors;
		return 0;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = 0;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*(uint64_t *)data = ANVME_MAX_XFER / g_nvme.sector_size;
		return 0;
	default:
		return ENOTTY;
	}
}

static int
anvme_dev_size(__unused dev_t dev)
{
	return g_nvme.nvme_ready ? (int)g_nvme.sector_size : -1;
}

static const struct bdevsw anvme_bdevsw = {
	.d_open     = anvme_dev_open,
	.d_close    = anvme_dev_close,
	.d_strategy = anvme_dev_strategy,
	.d_ioctl    = anvme_dev_ioctl,
	.d_dump     = eno_dump,
	.d_psize    = anvme_dev_size,
	.d_type     = D_DISK,
};

static const struct cdevsw anvme_cdevsw = {
	.d_open       = anvme_dev_open,
	.d_close      = anvme_dev_close,
	.d_read       = eno_rdwrt,
	.d_write      = eno_rdwrt,
	.d_ioctl      = anvme_dev_ioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

static void
nvme_register_devfs_ro(void)
{
	if (!g_nvme.nvme_ready) return;
	g_nvme.bmajor = bdevsw_add(-1, &anvme_bdevsw);
	g_nvme.cmajor = cdevsw_add_with_bdev(-1, &anvme_cdevsw, g_nvme.bmajor);
	if (g_nvme.bmajor >= 0 && g_nvme.cmajor >= 0) {
		(void)devfs_make_node(makedev(g_nvme.bmajor, 0), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0400, "anvme0");
		(void)devfs_make_node(makedev(g_nvme.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0400, "ranvme0");
		say("apple_nvme: /dev/anvme0 registered (READ-ONLY, 0400)\n");
	}
}

static void
apple_nvme_thread(void *arg, wait_result_t wr_res)
{
#pragma unused(arg, wr_res)
	DTEntry arm_io = NULL;
	void const *prop = NULL;
	unsigned int psz = 0;

	thread_set_thread_name(current_thread(), "hakios_apple_nvme");
	sleep_ms(2000);

	g_nvme.soc_base = (uint64_t)pe_arm_get_soc_base_phys();
	say("apple_nvme: Step 1 (READ-ONLY) — T8015 ANS2/NVMe/SART DT + PMGR probe (soc_base=0x%llx, steps=%d)\n",
	    (unsigned long long)g_nvme.soc_base, g_nvme.steps);

	hakios_apple_pmgr_dump_ans();

	if (SecureDTLookupEntry(NULL, "/arm-io", &arm_io) == kSuccess && arm_io != NULL) {
		if (SecureDTGetProperty(arm_io, "ranges", &prop, &psz) == kSuccess && prop && psz >= 24u) {
			const uint64_t *r = (const uint64_t *)prop;
			unsigned int n = psz / 24u;
			if (n > 4u) n = 4u;
			for (unsigned int i = 0; i < n; i++) {
				say("apple_nvme: /arm-io ranges[%u]: child=0x%llx parent=0x%llx size=0x%llx\n",
				    i,
				    (unsigned long long)r[i * 3u],
				    (unsigned long long)r[i * 3u + 1u],
				    (unsigned long long)r[i * 3u + 2u]);
			}
		}
		nvme_walk_dt(arm_io, "/arm-io", 0, false);
	} else {
		say("apple_nvme: /arm-io not found in SecureDT\n");
	}

	if (g_nvme.steps >= 2) {
		nvme_step2_readonly_mmio_probe();
	}
	if (g_nvme.steps >= 3) {
		nvme_step3_init_and_probe_gpt();
	}
	if (g_nvme.steps >= 4) {
		nvme_register_devfs_ro();
	}

	say("apple_nvme: probe complete (strictly read-only, no NAND writes)\n");
	thread_terminate(current_thread());
}

void
hakios_apple_nvme_init(void)
{
	const struct hakios_board *board = hakios_board();
	thread_t th = THREAD_NULL;

	if (board == NULL || strcmp(board->name, "apple-d221") != 0) {
		return;
	}
	lck_grp_attr_t *gattr = lck_grp_attr_alloc_init();
	lck_grp_t *grp = lck_grp_alloc_init("apple_nvme", gattr);
	lck_mtx_init(&g_nvme.io_lock, grp, LCK_ATTR_NULL);
	lck_grp_attr_free(gattr);

	g_nvme.mode = 1;
	g_nvme.steps = 1;
	PE_parse_boot_argn("apple_nvme", &g_nvme.mode, sizeof(g_nvme.mode));
	PE_parse_boot_argn("apple_nvme_steps", &g_nvme.steps, sizeof(g_nvme.steps));
	if (g_nvme.mode == 0 || g_nvme.steps == 0) {
		return;
	}
	if (kernel_thread_start(apple_nvme_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}
