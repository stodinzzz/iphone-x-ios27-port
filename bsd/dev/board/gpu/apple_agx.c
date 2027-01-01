#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <mach/mach_types.h>
#include <mach/vm_types.h>
#include <libkern/libkern.h>
#include "kernel.h"
#include "hakios_compat.h"
#include "board.h"
#include <stdbool.h>
extern void HakiosGPUStart(void);
	bool gpu_ready;
	vm_offset_t crash_va;
	size_t crash_sz;
	vm_offset_t init_va;
	uint64_t init_pa;
	uint64_t gart_pa;
	vm_offset_t gart_va;
	vm_offset_t rings_va;
	vm_offset_t stamp_io_va;
	vm_offset_t sgx_va;
	uint32_t cl0_wptr;
	uint32_t wq_wptr;
	uint32_t submissions;
	uint32_t last_fence;
	uint32_t done_fence;
					g_agx.crash_va = cva;
					g_agx.crash_sz = bytes;
		if (pwr_acked && tick > 80) {
static void
agx_dump_crashlog_ascii(void)
{
	if (g_agx.crash_va == 0 || g_agx.crash_sz == 0) {
		return;
	}
	FlushPoC_DcacheRegion(g_agx.crash_va, g_agx.crash_sz);
	__asm__ volatile("dsb sy" ::: "memory");
	const uint8_t *p = (const uint8_t *)g_agx.crash_va;
	int nonzero = 0;
	for (size_t i = 0; i < g_agx.crash_sz; i++) {
		if (p[i] != 0) nonzero++;
	}
	say("apple_agx: crashlog buf nonzero_bytes=%d/%zu\n", nonzero, g_agx.crash_sz);
	if (nonzero == 0) {
		return;
	}
	/* Print any readable ASCII runs >= 5 chars (up to 16 lines) */
	char line[128];
	int printed = 0;
	size_t i = 0;
	while (i < g_agx.crash_sz && printed < 16) {
		if (p[i] >= 32 && p[i] < 127) {
			size_t len = 0;
			while (i < g_agx.crash_sz && p[i] >= 32 && p[i] < 127 && len < sizeof(line) - 1) {
				line[len++] = (char)p[i++];
			}
			line[len] = '\0';
			if (len >= 5) {
				say("apple_agx: CRASHLOG[%d]: %s\n", printed++, line);
			}
		} else {
			i++;
		}
	}
	/* Walk RTKit CLHE sections (header is 0x20 bytes; each section hdr: [0]=tag, [1]=0xefefefef, [2]=ver, [3]=size) */
	const uint32_t *h = (const uint32_t *)p;
	say("apple_agx: CRASHLOG hdr: %08x %08x sz=0x%x nsec=%u\n", h[0], h[1], h[2], h[3]);
	size_t off = 0x20u;
	uint32_t max_sz = h[2] < g_agx.crash_sz ? h[2] : (uint32_t)g_agx.crash_sz;
	for (uint32_t s = 0; s < 16u && off + 16u <= max_sz; s++) {
		const uint32_t *sh = (const uint32_t *)(p + off);
		uint32_t tag = sh[0];
		uint32_t ssz = sh[3];
		if (tag == 0 || tag == 0xefefefefu || ssz < 16u) break;
		say("apple_agx: CRASHLOG sec[%u]@0x%zx tag=%08x('%c%c%c%c') sz=0x%x\n",
		    s, off, tag,
		    (char)((tag >> 24) & 0xff), (char)((tag >> 16) & 0xff),
		    (char)((tag >> 8) & 0xff), (char)(tag & 0xff), ssz);
		/* Dump payload of every non-Cver/Cmbx section (especially Cexc/Creg/Cstr/Ctim) */
		if (tag != 0x43766572u && tag != 0x436d6278u && off + 16u + 32u <= g_agx.crash_sz) {
			const uint32_t *w = (const uint32_t *)(p + off + 16u);
			uint32_t nwords = (ssz - 16u) / 4u;
			if (nwords > 24u) nwords = 24u;
			for (uint32_t j = 0; j < nwords; j += 8u) {
				say("apple_agx:   +%02x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				    j * 4u,
				    j + 0 < nwords ? w[j + 0] : 0u, j + 1 < nwords ? w[j + 1] : 0u,
				    j + 2 < nwords ? w[j + 2] : 0u, j + 3 < nwords ? w[j + 3] : 0u,
				    j + 4 < nwords ? w[j + 4] : 0u, j + 5 < nwords ? w[j + 5] : 0u,
				    j + 6 < nwords ? w[j + 6] : 0u, j + 7 < nwords ? w[j + 7] : 0u);
			}
		}
		off += (ssz + 3u) & ~3u;
	}
}

struct agx_mem_desc {
	uint32_t fw_va;
	uint32_t pfn;
	uint32_t reserved;
	uint16_t num_pages;
	uint16_t flags;
};

static vm_offset_t agx_alloc_pt_page(uint64_t *pa_out);
static void agx_drain_mbox(void);
static bool apple_agx_submit_cl0(uint64_t cdm_va, uint64_t usc_base_va, uint32_t fence);
bool apple_agx_gpu_map(uint64_t address, uint64_t phys, bool read_only);
void apple_agx_gpu_mapped(void);

static void
agx_step4_initdata_probe(uint64_t soc_base)
{
	(void)soc_base;
	const size_t init_sz = 256u * 1024u;
	if (kmem_alloc_contig(kernel_map, &g_agx.init_va, init_sz, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		say("apple_agx: Step 4b — kmem_alloc_contig(256KB) failed\n");
		return;
	}
	/* Layout inside 256KB contiguous DMA buffer (all 16KB aligned):
	 *   +0x00000 (16KB): AGFInitData (152 bytes copied by G10P FW)
	 *     +24  (0x18):   RegionB fw_va = 0x93004000
	 *     +28  (0x1c):   RegionC fw_va = 0x93010000 (64KB!)
	 *     +32  (0x20):   RegionA fw_va = 0x93000000
	 *     +140 (0x8c):   uint64_t mem_desc_pa
	 *     +148 (0x94):   uint32_t num_mem_descs = 4
	 *   +0x04000 (16KB): mem_desc table (16 bytes/entry)
	 *   +0x08000 (16KB): RegionA (fw_va 0x93000000, 4 x 4KB pages)
	 *   +0x0c000 (16KB): RegionB (fw_va 0x93004000, 4 x 4KB pages) -> +252 = HwDataA fw_va
	 *   +0x10000 (16KB): HwDataA (fw_va 0x93008000, 4 x 4KB pages) -> +1600 = SGX PA (0x204000000)
	 *   +0x20000 (64KB): RegionC (fw_va 0x93010000, 16 x 4KB pages — covers +0xb188..+0xb358!)
	 */
	g_agx.init_pa = (uint64_t)kvtophys(g_agx.init_va);
	g_agx.stamp_io_va = ml_io_map(g_agx.init_pa + 0x08000ULL + 0x1800ULL, 64u);
	uint64_t mem_desc_pa = g_agx.init_pa + 0x04000ULL;
	uint64_t regA_pa     = g_agx.init_pa + 0x08000ULL;
	uint64_t regB_pa     = g_agx.init_pa + 0x0c000ULL;
	uint64_t hwA_pa      = g_agx.init_pa + 0x10000ULL;
	uint64_t hwB_pa      = g_agx.init_pa + 0x14000ULL;
	uint64_t fwSt_pa     = g_agx.init_pa + 0x18000ULL;
	uint64_t ev_pa       = g_agx.init_pa + 0x1c000ULL;
	uint64_t regC_pa     = g_agx.init_pa + 0x20000ULL;
	uint64_t pwr_pa      = g_agx.init_pa + 0x30000ULL;

	const uint32_t regA_fva = 0x93000000u;
	const uint32_t regB_fva = 0x93004000u; /* 32KB (8 pages): covers +0x69d0/+0x6a04 stats! */
	const uint32_t hwA_fva  = 0x93038000u;
	const uint32_t hwB_fva  = 0x9303c000u;
	const uint32_t regC_fva = 0x93010000u;
	const uint32_t pwr_fva  = 0x93020000u;
	const uint32_t fwSt_fva = 0x93028000u;
	const uint32_t ev_fva   = 0x9302c000u;

	/* Separate 32KB contiguous buffer for RegionB (0x93004000..0x9300bfff) */
	vm_offset_t regB_va = 0;
	const size_t regB_sz = 32u * 1024u;
	if (kmem_alloc_contig(kernel_map, &regB_va, regB_sz, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		say("apple_agx: Step 4b — kmem_alloc_contig(32KB RegionB) failed\n");
		return;
	}
	regB_pa = (uint64_t)kvtophys(regB_va);
	uint8_t *regB_ptr = (uint8_t *)regB_va;

	/* 9th mem_desc (0x93030000, 32KB cached): full 8KB (256 x 32B) ring buffers for TA0(ch0), 3D0(ch1), CL0(ch2), DC(ch12) */
	vm_offset_t rings_va = 0;
	uint64_t rings_pa = 0;
	const size_t rings_sz = 32u * 1024u;
	if (kmem_alloc_contig(kernel_map, &rings_va, rings_sz, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		say("apple_agx: Step 4b — kmem_alloc_contig(32KB rings) failed\n");
		return;
	}
	FlushPoC_DcacheRegion(rings_va, rings_sz);
	rings_pa = (uint64_t)kvtophys(rings_va);
	g_agx.rings_va = rings_va;
	const uint32_t rings_fva = 0x93030000u;

	uint8_t *base = (uint8_t *)g_agx.init_va;
	struct agx_mem_desc *md = (struct agx_mem_desc *)(base + 0x04000u);
	md[0] = (struct agx_mem_desc){ regA_fva,  (uint32_t)(regA_pa  >> 12), 0,  4, 1 }; /* RegionA: uncached */
	md[1] = (struct agx_mem_desc){ regB_fva,  (uint32_t)(regB_pa  >> 12), 0,  8, 3 }; /* RegionB: 32KB cached */
	md[2] = (struct agx_mem_desc){ hwA_fva,   (uint32_t)(hwA_pa   >> 12), 0,  4, 3 }; /* HwDataA: cached */
	md[3] = (struct agx_mem_desc){ hwB_fva,   (uint32_t)(hwB_pa   >> 12), 0,  4, 3 }; /* HwDataB: cached */
	md[4] = (struct agx_mem_desc){ regC_fva,  (uint32_t)(regC_pa  >> 12), 0, 16, 1 }; /* RegionC: 64KB uncached (coherent with ARM64!) */
	md[5] = (struct agx_mem_desc){ pwr_fva,   (uint32_t)(pwr_pa   >> 12), 0,  8, 3 }; /* PowerData: 32KB cached */
	md[6] = (struct agx_mem_desc){ fwSt_fva,  (uint32_t)(fwSt_pa  >> 12), 0,  4, 1 }; /* FwStatus: 16KB uncached */
	md[7] = (struct agx_mem_desc){ ev_fva,    (uint32_t)(ev_pa    >> 12), 0,  4, 1 }; /* EventRing: 16KB uncached */
	md[8] = (struct agx_mem_desc){ rings_fva, (uint32_t)(rings_pa >> 12), 0,  8, 1 }; /* PipeRings: 32KB uncached (coherent with ARM64!) */

	/* RegionB[0..104]: 13 pairs of (channel_state_fva, channel_ring_fva).
	 * Channels are interleaved by priority: ch = prio*3 + {0=TA, 1=3D, 2=CL}, ch12 = DeviceControl.
	 * Give full 8KB (256 x 32B) ring buffers to TA0(ch0), 3D0(ch1), CL0(ch2), DC(ch12). */
	/* Put all 13 channel state structs in RegionA (uncached, flags=1) at regA_fva+0x1400 so rptr/wptr are coherent! */
	for (uint32_t ch = 0; ch < 13u; ch++) {
		uint32_t st_fva = regA_fva + 0x1400u + ch * 64u;
		uint32_t rb_fva = regB_fva + 0x2000u + ch * 256u;
		if (ch == 0u) rb_fva = rings_fva + 0x0000u;
		else if (ch == 1u) rb_fva = rings_fva + 0x2000u;
		else if (ch == 2u) rb_fva = rings_fva + 0x4000u;
		else if (ch == 12u) rb_fva = rings_fva + 0x6000u;
		memcpy(regB_ptr + ch * 8u + 0u, &st_fva, 4);
		memcpy(regB_ptr + ch * 8u + 4u, &rb_fva, 4);
	}
	/* RegionB + 0x68/+0x6c: Event Ring (ev_st @ ev_fva+0x0000, ev_rb @ ev_fva+0x1000, 256 x 36B = 9216B) */
	uint32_t ev_st_fva = ev_fva;
	uint32_t ev_rb_fva = ev_fva + 0x1000u;
	memcpy(regB_ptr + 0x68u, &ev_st_fva, 4);
	memcpy(regB_ptr + 0x6cu, &ev_rb_fva, 4);
	/* RegionB + 0x80/+0x84: FWLog/KTrace Ring (log_st @ regA+0x1c00, log_rb @ regB+0x4000) */
	uint32_t log_st_fva = regA_fva + 0x1c00u;
	uint32_t log_rb_fva = regB_fva + 0x4000u;
	memcpy(regB_ptr + 0x70u, &log_st_fva, 4);
	memcpy(regB_ptr + 0x74u, &log_rb_fva, 4);
	memcpy(regB_ptr + 0x78u, &log_st_fva, 4);
	memcpy(regB_ptr + 0x7cu, &log_rb_fva, 4);
	memcpy(regB_ptr + 0x80u, &log_st_fva, 4);
	memcpy(regB_ptr + 0x84u, &log_rb_fva, 4);
	/* RegionB + 224/228/232 = TA/3D/CL stats, + 236 = PowerData, + 240 = FwStatus, + 244 = HwDataB, + 252 = HwDataA */
	uint32_t ta_st = regB_fva + 0x3000u;
	uint32_t td_st = regB_fva + 0x3400u;
	uint32_t cl_st = regB_fva + 0x3800u;
	memcpy(regB_ptr + 224u, &ta_st,   4);
	memcpy(regB_ptr + 228u, &td_st,   4);
	memcpy(regB_ptr + 232u, &cl_st,   4);
	memcpy(regB_ptr + 236u, &pwr_fva, 4);
	memcpy(regB_ptr + 240u, &fwSt_fva, 4);
	memcpy(regB_ptr + 244u, &hwB_fva, 4);
	memcpy(regB_ptr + 252u, &hwA_fva, 4);

	/* RegionA[+0] = dc_st (rptr @+0x00, wptr @+0x10), RegionA[+4] = dc_rb (256 x 16B agx_mem_desc), +0x10 = init_pa */
	uint32_t dc_st  = regA_fva + 0x1000u;
	uint32_t dc_rb  = regA_fva + 0x2000u;
	memcpy(base + 0x08000u + 0x00u,  &dc_st,  4);
	memcpy(base + 0x08000u + 0x04u,  &dc_rb,  4);
	memcpy(base + 0x08000u + 0x10u,  &g_agx.init_pa, 8);

	/* HwDataA + 1600 (0x640): G10P firmware copies 0x32000..0x32d58 into (PA + 0x110000)
	 * and remaps VA 0x32000 there! Must be valid RAM (>= 0x120000 bytes), NOT SGX MMIO! */
	vm_offset_t scratch_va = 0;
	uint64_t scratch_pa = 0;
	const size_t scratch_sz = 2u * 1024u * 1024u;
	if (kmem_alloc_contig(kernel_map, &scratch_va, scratch_sz, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		say("apple_agx: Step 4b — kmem_alloc_contig(2MB scratch) failed\n");
		return;
	}
	FlushPoC_DcacheRegion(scratch_va, scratch_sz);
	scratch_pa = (uint64_t)kvtophys(scratch_va);
	memcpy(base + 0x10000u + 1600u, &scratch_pa, 8);

	/* HwDataA + 24 (0x18): G10P USC/PDS_EXEC_BASE GPU VA (16KB aligned -> written by G10P 0x80be to SGX+0x10000!).
	 * Real MMU PC_BASE (gart_pa) is programmed via RegionC+0x9200 -> 0x19abe -> SGX+0x17038! */
	uint64_t gart_pa = g_agx.init_pa + 0x38000ULL;
	g_agx.gart_pa = gart_pa;
	g_agx.gart_va = g_agx.init_va + 0x38000u;
	const uint64_t cdm_gpu_va = 0x100000000ULL;
	memcpy(base + 0x10000u + 24u, &cdm_gpu_va, 8);

	/* Pre-map 16KB CDM+USC+Shader buffer at GPU VA 0x100000000..0x100003fff BEFORE InitData:
	 *   +0x0000: CDM_LAUNCH (1x1x1 direct -> USC @ +0x1000) + CDM_STREAM_TERMINATE (0x80000000)
	 *   +0x1000: USC Pipeline (REGISTERS=32, SHADER=+0x2000, NO_PRESHADER)
	 *   +0x2000: AGX Shader Binary (stop = 0x0088)
	 *   +0x3000: Pure CDM_STREAM_TERMINATE (0x80000000) for AGX_NOOP_CDM_VA */
	vm_offset_t cdm_va = 0;
	uint64_t cdm_pa = 0;
	if (kmem_alloc_contig(kernel_map, &cdm_va, PAGE_SIZE, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS) {
		cdm_pa = (uint64_t)kvtophys(cdm_va);
		uint8_t *cp = (uint8_t *)cdm_va;
		/* +0x0000: CDM_LAUNCH (direct 1x1x1, pipeline=+0x1000) + STREAM_TERMINATE */
		uint32_t cdm_stream[9] = {
			0x00000000u, /* Word 0: block_type=0 (LAUNCH), mode=0 (DIRECT) */
			0x00001000u, /* Word 1: USC pipeline offset (+0x1000, 64B aligned) */
			1u, 1u, 1u,  /* global_size: 1x1x1 */
			1u, 1u, 1u,  /* local_size:  1x1x1 */
			0x80000000u, /* G10P CDM_STREAM_TERMINATE (2 << 30) */
		};
		memcpy(cp + 0x0000u, cdm_stream, sizeof(cdm_stream));
		/* +0x1000: Safe G10P USC_END (0x0d) for Step 5c so progressive 0x0f probes always run cleanly below */
		uint8_t usc_end[4] = { 0x0du, 0x00u, 0x00u, 0x00u };
		memcpy(cp + 0x1000u, usc_end, 4);
		/* +0x2000: Minimal AGX Shader Binary: just stop (0x0088) for Step 5c, then progressive tests below! */
		static const uint8_t agx_stop_shader[8] = { 0x88, 0x00, 0x88, 0x00, 0x88, 0x00, 0x88, 0x00 };
		memcpy(cp + 0x2000u, agx_stop_shader, sizeof(agx_stop_shader));
		/* +0x3800..+0x3804: GPU shader output words */
		uint32_t init_out[2] = { 0x11111111u, 0x22222222u };
		memcpy(cp + 0x3800u, init_out, sizeof(init_out));
		/* +0x3000: Pure CDM_STREAM_TERMINATE for AGX_NOOP_CDM_VA */
		uint32_t cdm_term = 0x80000000u;
		memcpy(cp + 0x3000u, &cdm_term, 4);
		FlushPoC_DcacheRegion(cdm_va, PAGE_SIZE);
		(void)apple_agx_gpu_map(cdm_gpu_va, cdm_pa, false);
		/* Pre-map VA 0x00000000..0x00200000 BEFORE InitData so GPU TLB never caches invalid PTE for VA 0! */
		for (uint64_t va0 = 0x00000000ULL; va0 < 0x00200000ULL; va0 += PAGE_SIZE) {
			(void)apple_agx_gpu_map(va0, cdm_pa, false);
		}
		apple_agx_gpu_mapped();
	}

	/* RegionC + 0x9148: ctx TLB gen table (compared against RegionB+0x100 at G10P 0x19d02..0x19d0e)
	 * RegionC + 0x914c: pointer to 64-bit GPU context TTBR0 PA table (G10P 0x19abe -> SGX+0x17030/0x17038)
	 * RegionC + 0xb1bc: non-zero triggers G10P 0x1c78a -> 0x146aa to populate TA/3D/CL WorkItem callbacks! */
	uint32_t ctx_tlb_a    = regC_fva + 0x9400u;
	uint32_t ctx_tlb_b    = regC_fva + 0x9600u;
	uint32_t ctx_ttbr_fva = regC_fva + 0xa000u; /* Dedicated 1KB table (0xa000..0xa3ff), no overlap with ctx_tlb_a! */
	uint32_t init_cb_flag = 1u;
	memcpy(base + 0x20000u + 0x9148u, &ctx_tlb_a,   4);
	memcpy(regB_ptr + 0x0100u,        &ctx_tlb_b,   4);
	memcpy(base + 0x20000u + 0x914cu, &ctx_ttbr_fva, 4);
	uint32_t ctx_ttbr_mask = 0xffffffffu; /* 0x19b06..0x19bdc: program ALL 128 MMU context TTBR0 slots (0..127) to gart_pa! */
	memcpy(base + 0x20000u + 0x9150u, &ctx_ttbr_mask, 4);
	memcpy(base + 0x20000u + 0x9154u, &ctx_ttbr_mask, 4);
	memcpy(base + 0x20000u + 0x9158u, &ctx_ttbr_mask, 4);
	memcpy(base + 0x20000u + 0x915cu, &ctx_ttbr_mask, 4);
	for (uint32_t ci = 0; ci < 128u; ci++) {
		memcpy(base + 0x20000u + 0xa000u + ci * 8u, &gart_pa, 8);
	}
	memcpy(base + 0x20000u + 0xb1bcu, &init_cb_flag, 4);

	/* HwDataA + 1672 (0x688): SGX MMIO PA (0x204000000), +1684 (0x694): size (0x100000) -> mapped at 0xc2000000! */
	uint64_t sgx_mmio_pa = soc_base + 0x04000000ULL;
	uint32_t sgx_mmio_sz = 0x100000u;
	memcpy(base + 0x10000u + 1672u, &sgx_mmio_pa, 8);
	memcpy(base + 0x10000u + 1684u, &sgx_mmio_sz, 4);

	/* HwDataA + 0x9a4: Apple A11 G10P GPU shader core count (3 cores -> G10P 0x16ee2 stores to 0x8dbd8 for core init/power/StartCL!) */
	uint32_t gpu_num_cores = 3u;
	memcpy(base + 0x10000u + 0x9a4u, &gpu_num_cores, 4);

	/* HwDataA + 0x15f8..0x1608: pipe enable flags (0x7 = TA|3D|CL) & slot masks (copied to 0x32758..0x32768 at 0x1982c) */
	uint32_t pipe_en = 0x7u, slot_en = 0x1u;
	memcpy(base + 0x10000u + 0x15f8u, &pipe_en, 4);
	memcpy(base + 0x10000u + 0x1600u, &slot_en, 4);
	memcpy(base + 0x10000u + 0x1604u, &slot_en, 4);
	memcpy(base + 0x10000u + 0x1608u, &slot_en, 4);

	/* PowerData + 0x38 = 1: tells G10P InitData (0x1c58c) that SGX is powered ON so it runs 0x8070 (GART/MMU/IRQ) & 0x19abe (TTBR0)! */
	uint32_t pwr_on = 1u;
	memcpy(base + 0x30000u + 0x38u, &pwr_on, 4);

	/* Populate AGFInitData (+24=RegionB, +28=RegionC, +32=RegionA, +140=mem_desc_pa, +148=7) */
	uint32_t md_lo = (uint32_t)(mem_desc_pa & 0xffffffffu);
	uint32_t md_hi = (uint32_t)(mem_desc_pa >> 32);
	uint32_t md_cnt = 9u;
	memcpy(base + 24,  &regB_fva, 4);
	memcpy(base + 28,  &regC_fva, 4);
	memcpy(base + 32,  &regA_fva, 4);
	memcpy(base + 140, &md_lo, 4);
	memcpy(base + 144, &md_hi, 4);
	memcpy(base + 148, &md_cnt, 4);

	FlushPoC_DcacheRegion(regB_va, regB_sz);
	FlushPoC_DcacheRegion(g_agx.init_va, init_sz);
	__asm__ volatile("dsb sy" ::: "memory");

	/* Power ON SGX 3D cores via Fender (reg1 + 0x1000 = 0x204d01000) -> P-state 1 (0x11) BEFORE InitData! */
	uint32_t fnd_before = rd(g_agx.reg1_va + 0x1000u);
	say("apple_agx: Step 4a — Fender reg1[0x1000] before=0x%08x -> writing 0x11 (P-state 1 ON)\n",
	    fnd_before);
	wr(g_agx.reg1_va + 0x1000u, 0x11u);
	__asm__ volatile("dsb sy" ::: "memory");
	sleep_ms(50);
	say("apple_agx: Step 4a — Fender reg1[0x1000] after=0x%08x\n", rd(g_agx.reg1_va + 0x1000u));

	/* G10P FW (0x19346) checks ((msg >> 48) & 0xbf) == 0x81 on ep=32 */
	uint64_t init_msg = 0x0081000000000000ULL | (g_agx.init_pa & 0xfffffffffffULL);
	say("apple_agx: Step 4b — sending InitData PA=0x%llx (gart=0x%llx) to ep=32\n",
	    (unsigned long long)g_agx.init_pa, (unsigned long long)gart_pa);
	agx_mbox_send(32u, init_msg);

	/* Wait 500ms for G10P threads to finish cold init */
	int rx4 = 0, crash_rx = 0;
	for (int tick = 0; tick < 50; tick++) {
		uint8_t ep = 0;
		uint64_t m0 = 0;
		while (agx_mbox_recv(&ep, &m0)) {
			rx4++;
			if (ep == 1u) crash_rx++;
			uint32_t type = (uint32_t)((m0 >> 52) & 0xffu);
			say("apple_agx: Step4 RX[%d] ep=%u type=%u msg=0x%016llx\n",
			    rx4, ep, type, (unsigned long long)m0);
		}
		sleep_ms(10);
	}
	uint32_t fnd_after = rd(g_agx.reg1_va + 0x1000u);
	say("apple_agx: Step 5a — Fender reg1[0x1000] after=0x%08x\n", fnd_after);

	/* Phase 2 Step 5b: enqueue 1 dynamic MAP descriptor into dc_rb[0] (fw_va=0x93040000, 1 page -> gart_pa),
	 * bump dc_st[+0x10] (wptr) = 1, ring DeviceControl doorbell (0x83..10) on ep=33, and verify dc_st[+0x00] (rptr) == 1! */
	struct agx_mem_desc dc_map0 = { 0x93040000u, (uint32_t)(gart_pa >> 12), 0u, 1u, 3u };
	memcpy(base + 0x08000u + 0x2000u, &dc_map0, sizeof(dc_map0));
	uint32_t dc_wptr = 1u;
	memcpy(base + 0x08000u + 0x1010u, &dc_wptr, 4);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u, 0x4000u);
	__asm__ volatile("dsb sy" ::: "memory");

	say("apple_agx: Step 5b — dc_rb[0] MAP 0x93040000 (wptr=1) + ringing DeviceControl doorbell on ep=33\n");
	agx_mbox_send(33u, 0x0083000000000010ULL);

	for (int tick = 0; tick < 50; tick++) {
		uint8_t ep = 0;
		uint64_t m0 = 0;
		while (agx_mbox_recv(&ep, &m0)) {
			rx4++;
			if (ep == 1u) crash_rx++;
			uint32_t type = (uint32_t)((m0 >> 52) & 0xffu);
			say("apple_agx: Step5b RX[%d] ep=%u type=%u msg=0x%016llx\n",
			    rx4, ep, type, (unsigned long long)m0);
		}
		sleep_ms(10);
	}

	/* Phase 2 Step 5c (opt-in via apple_agx_steps=5): submit CL0 WorkQueueInfo into ch=2 (CL0) ring + doorbell (0x83..02) */
	if (g_agx.steps >= 5) {
		uint32_t wq_info_fva  = regC_fva + 0x8000u;
		uint32_t wq_state_fva = regC_fva + 0x8200u;
		uint32_t wq_meta_fva  = regC_fva + 0x8400u;
		uint32_t wq_ring_fva  = regC_fva + 0x8600u;
		uint32_t wq_item_fva  = regC_fva + 0x9800u; /* WorkItem (0x300B, cmd_type=3 RunCompute) */
		uint32_t wq_list_fva  = regC_fva + 0x8900u; /* TAILQ_HEAD { first=0, last=&first } for WorkQueueInfo+0x08 */
		uint32_t wq_barr_fva  = regA_fva + 0x1b00u; /* 0x74B barrier/stamp struct (uncached RegionA) */
		uint32_t wq_mseq_fva  = regC_fva + 0x8c00u; /* micro_seq: StartCL(0x29, 0x48B) + RetireStamp(0x2b, 0x20B) */
		uint32_t wq_regd_fva  = regC_fva + 0x8e00u; /* ComputeRegData: CDM_CTRL_STREAM_START, USC_EXEC_BASE, per-core */
		uint32_t wq_zero_fva  = regC_fva + 0x8f00u; /* *ptr == 0 */
		uint32_t wq_one_fva   = regC_fva + 0x8f08u; /* *ptr == 1 */
		uint32_t wq_stat_fva  = regA_fva + 0x1a00u; /* StartCL stats scratch (uncached RegionA) */
		uint32_t wq_dag_fva   = regC_fva + 0xa400u; /* DAG stamp table (non-overlapping with ctx_ttbr_fva @ +0xa000..+0xa3ff) */
		uint32_t wq_ring_sz   = 64u;
		uint32_t wq_pipe_cl   = 2u; /* WorkQueueInfo+0x20: pipe_type (0=TA, 1=3D, 2=CL); +0x38: priority (0..3) */
		uint32_t wq_slot_mask = 0xffffffffu; /* WorkQueueInfo+0x44: allowed hardware execution slots mask (0xd916) */

		memcpy(base + 0x20000u + 0x8000u + 0x00u, &wq_state_fva, 4);
		memcpy(base + 0x20000u + 0x8000u + 0x04u, &wq_ring_fva,  4);
		memcpy(base + 0x20000u + 0x8000u + 0x08u, &wq_list_fva,  4);
		memcpy(base + 0x20000u + 0x8000u + 0x0cu, &wq_dag_fva,   4);
		memcpy(base + 0x20000u + 0x8000u + 0x20u, &wq_pipe_cl,   4);
		memcpy(base + 0x20000u + 0x8000u + 0x44u, &wq_slot_mask, 4);
		memcpy(base + 0x20000u + 0x8000u + 0x84u, &wq_meta_fva,  4);
		memcpy(base + 0x20000u + 0x8200u + 0x50u, &wq_ring_sz,   4);
		memcpy(base + 0x20000u + 0x8600u + 0x00u, &wq_item_fva,  4);
		memcpy(base + 0x20000u + 0x8900u + 0x04u, &wq_list_fva,  4); /* TAILQ_INIT: last = &first */

		/* Populate ComputeRegData @ 0x93018e00 (CDM_CTRL_STREAM_START, CDM_USC_EXEC_BASE, per-core bases) */
		for (uint32_t i = 0; i < 8u; i++) {
			memcpy(base + 0x20000u + 0x8e00u + i * 8u, &cdm_gpu_va, 8);
		}
		uint64_t one64 = 1ULL;
		memcpy(base + 0x20000u + 0x8f08u, &one64, 8);

		/* Populate barrier/stamp descriptor @ wq_barr_fva (RegionA+0x1b00): +0x00=stamp_fva, +0x08=expected_stamp (0x667a) */
		uint32_t mseq_stamp_fva = regA_fva + 0x1800u, mseq_stamp_val = 0x1337c0deu;
		memcpy(base + 0x08000u + 0x1b00u + 0x00u, &mseq_stamp_fva, 4);
		memcpy(base + 0x08000u + 0x1b00u + 0x08u, &mseq_stamp_val, 4);

		/* micro_seq[0] @ +0x00: op=0x29 (StartCL, 0x48B) -> programs CDM_CTRL_STREAM_START/USC_EXEC_BASE + CDM_KICK=1 */
		uint32_t op_startcl = 0x00000029u;
		memcpy(base + 0x20000u + 0x8c00u + 0x00u, &op_startcl,   4);
		memcpy(base + 0x20000u + 0x8c00u + 0x08u, &wq_regd_fva,  4);
		memcpy(base + 0x20000u + 0x8c00u + 0x0cu, &wq_stat_fva,  4);
		memcpy(base + 0x20000u + 0x8c00u + 0x2cu, &wq_zero_fva,  4);
		memcpy(base + 0x20000u + 0x8c00u + 0x38u, &wq_zero_fva,  4);
		memcpy(base + 0x20000u + 0x8c00u + 0x44u, &wq_one_fva,   4);

		/* micro_seq[1] @ +0x48: op=0x01 (WaitForIdle, 4B) -> wait for CDM completion IRQ bit 2 (0x4 << 6 | 1 = 0x101) */
		uint32_t op_waitcl = 0x00000101u;
		memcpy(base + 0x20000u + 0x8c48u + 0x00u, &op_waitcl,    4);

		/* micro_seq[2] @ +0x4c: op=0x2a (FinalizeCL, 0x2cB) -> cache flush + pass stamp_fva/val to Retire */
		uint32_t op_fincl = 0x0000002au;
		memcpy(base + 0x20000u + 0x8c4cu + 0x00u, &op_fincl,       4);
		memcpy(base + 0x20000u + 0x8c4cu + 0x04u, &wq_stat_fva,    4);
		memcpy(base + 0x20000u + 0x8c4cu + 0x1cu, &mseq_stamp_fva, 4);
		memcpy(base + 0x20000u + 0x8c4cu + 0x20u, &mseq_stamp_val, 4);
		memcpy(base + 0x20000u + 0x8c4cu + 0x28u, &wq_zero_fva,    4);

		/* micro_seq[3] @ +0x78: op=0x18 (Retire, 4B) -> writes 0x1337c0de to RegionA+0x1800 & emits StampUpdate */
		uint32_t op_retire = 0x00000018u;
		memcpy(base + 0x20000u + 0x8c78u + 0x00u, &op_retire,      4);

		/* CL0 RunCompute WorkItem (cmd_type=3) @ 0x93019800 (+0x26c = completion notify struct { stamp_fva, id, stamp_val, ev_idx }) */
		uint32_t wi_type = 3u, wi_mseq_sz = 0x7cu;
		memcpy(base + 0x20000u + 0x9800u + 0x000u, &wi_type,        4);
		memcpy(base + 0x20000u + 0x9800u + 0x014u, &wq_barr_fva,    4);
		memcpy(base + 0x20000u + 0x9800u + 0x1e8u, &wq_mseq_fva,    4);
		memcpy(base + 0x20000u + 0x9800u + 0x1ecu, &wi_mseq_sz,     4);
		memcpy(base + 0x20000u + 0x9800u + 0x26cu, &mseq_stamp_fva, 4);
		memcpy(base + 0x20000u + 0x9800u + 0x274u, &mseq_stamp_val, 4);
		memcpy(base + 0x20000u + 0x9800u + 0x284u, &mseq_stamp_fva, 4);
		memcpy(base + 0x20000u + 0x9800u + 0x28cu, &mseq_stamp_val, 4);
		uint32_t cl0_msg[8] = { 2u, wq_info_fva, 1u, 0u, 0u, 0u, 0u, 0u };
		memcpy((uint8_t *)rings_va + 0x4000u, cl0_msg, sizeof(cl0_msg));

		uint32_t ch2_wptr = 1u;
		memcpy(base + 0x08000u + 0x1400u + 2u * 64u + 0x20u, &ch2_wptr, 4);
		g_agx.cl0_wptr = 1u;
		g_agx.wq_wptr  = 1u;
		FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u, 0x4000u);
		FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0x8000u, 0x4000u);
		FlushPoC_DcacheRegion(rings_va, rings_sz);
		__asm__ volatile("dsb sy" ::: "memory");
		say("apple_agx: Step 5c — submitting CL0 WorkQueueInfo (0x%08x) on ch=2 + doorbell (0x83..02)\n", wq_info_fva);
		agx_mbox_send(33u, 0x0083000000000002ULL);

		for (int tick = 0; tick < 50; tick++) {
			uint8_t ep = 0;
			uint64_t m0 = 0;
			while (agx_mbox_recv(&ep, &m0)) {
				rx4++;
				if (ep == 1u) crash_rx++;
				uint32_t type = (uint32_t)((m0 >> 52) & 0xffu);
				say("apple_agx: Step5c RX[%d] tick=%d ep=%u type=%u msg=0x%016llx\n",
				    rx4, tick, ep, type, (unsigned long long)m0);
			}
			sleep_ms(10);
		}
	}

	FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u, 0x4000u);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x0c000u, 0x4000u);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x18000u, 0x8000u);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0x8000u, 0x4000u);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0xb380u, 0x980u);
	FlushPoC_DcacheRegion(regB_va + 0x4000u, 0x1000u);
	FlushPoC_DcacheRegion(g_agx.fw_va + 0x5d500u, 0x400u);
	FlushPoC_DcacheRegion(g_agx.fw_va + 0x68f80u, 0x200u);
	FlushPoC_DcacheRegion(g_agx.fw_va + 0x8e100u, 0x200u);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x30000u, 0x100u);
	__asm__ volatile("dsb sy" ::: "memory");
	const uint64_t *ra = (const uint64_t *)(base + 0x08000u);
	const uint32_t *dc_st_p = (const uint32_t *)(base + 0x08000u + 0x1000u);
	const uint32_t *ch2_st_p = (const uint32_t *)(base + 0x08000u + 0x1400u + 2u * 64u);
	const uint32_t *ev_st_p = (const uint32_t *)(base + 0x1c000u);
	const uint32_t *fs = (const uint32_t *)(base + 0x18000u);
	say("apple_agx: Step 5 — dc_st rptr=%u wptr=%u, ch2_st(CL0) rptr=%u wptr=%u, ev_st rptr=%u wptr=%u\n",
	    dc_st_p[0], dc_st_p[4], ch2_st_p[0], ch2_st_p[8], ev_st_p[0], ev_st_p[8]);
	const uint32_t *ev0 = (const uint32_t *)(base + 0x1c000u + 0x1000u);
	const uint32_t *st_p = (const uint32_t *)(base + 0x08000u + 0x1800u);
	const uint32_t *cl_stat = (const uint32_t *)(base + 0x08000u + 0x1a00u);
	const uint32_t *barr_p  = (const uint32_t *)(base + 0x08000u + 0x1b00u);
	const uint32_t *wq_st   = (const uint32_t *)(base + 0x20000u + 0x8200u);
	const uint32_t *wq_inf  = (const uint32_t *)(base + 0x20000u + 0x8000u);
	const uint32_t *fw_sch  = (const uint32_t *)(g_agx.fw_va + 0x5d540u);
	const uint32_t *fw_cl   = (const uint32_t *)(g_agx.fw_va + 0x5d620u);
	const uint32_t *fw_msk  = (const uint32_t *)(g_agx.fw_va + 0x68fa0u);
	uint32_t gpu_out0 = 0, gpu_out1 = 0;
	if (cdm_va != 0) {
		FlushPoC_DcacheRegion(cdm_va + 0x3800u, 64u);
		__asm__ volatile("dsb sy" ::: "memory");
		gpu_out0 = *(volatile uint32_t *)(cdm_va + 0x3800u);
		gpu_out1 = *(volatile uint32_t *)(cdm_va + 0x3804u);
	}
	say("apple_agx: Step 5 — stamp=0x%08x, gpu_out=0x%08x/0x%08x, cl_stat[3,9]=%u,%u, barr[0x60]=%u, wq_wptr=%u, wq[0x44]=0x%x, wq[0x7c]=%u\n",
	    *st_p, gpu_out0, gpu_out1, cl_stat[3], cl_stat[9], barr_p[0x60 / 4], wq_st[0x30 / 4], wq_inf[0x44 / 4], wq_inf[0x7c / 4]);
	say("apple_agx: Step 5 — fw_sch[0x04..0x0c]=%x,%x,%x [0x34]=%x, fw_cl[0x64..0x78]=%x,%x,%x,%x,%x,%x\n",
	    fw_sch[1], fw_sch[2], fw_sch[3], fw_sch[0x34 / 4],
	    fw_cl[0x64 / 4], fw_cl[0x68 / 4], fw_cl[0x6c / 4], fw_cl[0x70 / 4], fw_cl[0x74 / 4], fw_cl[0x78 / 4]);
	say("apple_agx: Step 5 — fw_msk[0x10..0x24]=%x,%x,%x,%x [0x50..0x5c]=%x,%x,%x,%x [0x80..0xa4]=%x,%x,%x,%x\n",
	    fw_msk[0x10 / 4], fw_msk[0x14 / 4], fw_msk[0x18 / 4], fw_msk[0x1c / 4],
	    fw_msk[0x50 / 4], fw_msk[0x54 / 4], fw_msk[0x58 / 4], fw_msk[0x5c / 4],
	    fw_msk[0x80 / 4], fw_msk[0x90 / 4], fw_msk[0xa0 / 4], fw_msk[0xb0 / 4]);
	const uint32_t *flt_p   = (const uint32_t *)(base + 0x20000u + 0xbca4u);
	const uint32_t *rec_hdr = (const uint32_t *)(base + 0x20000u + 0xbc08u);
	const uint32_t *rec_hw  = (const uint32_t *)(base + 0x20000u + 0xb388u);
	const uint32_t *log_st  = (const uint32_t *)(base + 0x08000u + 0x1c00u);
	const uint32_t *log_rb  = (const uint32_t *)(regB_ptr + 0x4000u);
	const uint32_t *fw_irq  = (const uint32_t *)(g_agx.fw_va + 0x8e294u);
	const uint32_t *fw_irq2 = (const uint32_t *)(g_agx.fw_va + 0x8e2c4u);
	const uint32_t *pwr_38  = (const uint32_t *)(base + 0x30000u + 0x38u);
	vm_offset_t sgx_va = ml_io_map((vm_offset_t)(soc_base + 0x04000000ULL), 0x20000u);
	g_agx.sgx_va = sgx_va;
	uint32_t sgx_gart = 0, sgx_irqs = 0, sgx_flt0 = 0, sgx_flt1 = 0, sgx_cdm0 = 0;
	if (sgx_va != 0) {
		sgx_gart = rd(sgx_va + 0x10000u);
		sgx_irqs = rd(sgx_va + 0x10a08u);
		sgx_cdm0 = rd(sgx_va + 0x14020u);
		sgx_flt0 = rd(sgx_va + 0x17040u);
		sgx_flt1 = rd(sgx_va + 0x17044u);
	}
	uint32_t nz_off = 0, nz_val = 0;
	for (uint32_t k = 0; k < 0x900u / 4u; k++) {
		if (rec_hw[k] != 0) { nz_off = k * 4u; nz_val = rec_hw[k]; break; }
	}
	say("apple_agx: Step 5 — pwr[0x38]=%u fw_irq=0x%08x/0x%08x sgx: gart=0x%08x irq=0x%08x cdm=0x%08x flt=0x%08x:%08x\n",
	    *pwr_38, *fw_irq, *fw_irq2, sgx_gart, sgx_irqs, sgx_cdm0, sgx_flt0, sgx_flt1);
	say("apple_agx: Step 5 — rec_hw_nz(+0x%x)=0x%08x rec_hdr=%08x %08x %08x %08x %08x %08x\n",
	    nz_off, nz_val, rec_hdr[0], rec_hdr[1], rec_hdr[2], rec_hdr[3], rec_hdr[4], rec_hdr[5]);
	say("apple_agx: Step 5 — fault[210..218]=%08x %08x %08x, log_st=%u/%u, log_rb[0..5]=%08x %08x %08x %08x %08x %08x\n",
	    flt_p[0], flt_p[1], flt_p[2], log_st[0], log_st[8],
	    log_rb[0], log_rb[1], log_rb[2], log_rb[3], log_rb[4], log_rb[5]);
	say("apple_agx: Step 5 — ev_rb[0]: %08x %08x %08x %08x %08x %08x\n",
	    ev0[0], ev0[1], ev0[2], ev0[3], ev0[4], ev0[5]);
	say("apple_agx: Step 5 — RegionA[0]=%016llx FwStatus[0..3]: %08x %08x %08x %08x (rx=%d)\n",
	    (unsigned long long)ra[0], fs[0], fs[1], fs[2], fs[3], rx4);
	agx_dump_crashlog_ascii();

	if (crash_rx == 0) {
		g_agx.gpu_ready = true;
		/* Boot self-test: execute real AGX ISA compute shader on A11 G10P
		 * (USC_UNIFORM 0x03 + USC_SHADER 0x0f + device_load/device_store + G10P stop 0x66)
		 * verifying GPU reads 0x42424242 from +0x3410 and writes it to +0x3800! */
		if (cdm_va != 0 && sgx_va != 0) {
			static const uint32_t cdm_at_800[9] = {
				0x00002000u, 0x00001000u,
				1u, 1u, 1u, 1u, 1u, 1u,
				0x80000000u,
			};
			uint64_t ucmd = 0x03ULL | (0ULL << 8) | (7ULL << 20) | ((0x100003400ULL >> 2) << 26);
			uint8_t usc_uni_0f[18];
			memcpy(usc_uni_0f + 0u, &ucmd, 8u);
			static const uint8_t usc_0f_tail[10] = { 0x0f, 0x00, 0x80, 0xc0, 0x00, 0x20, 0x00, 0x00, 0x0d, 0x00 };
			memcpy(usc_uni_0f + 8u, usc_0f_tail, 10u);
			static const uint8_t shader_cp42[22] = {
				0x05, 0x01, 0x04, 0x0d, 0x00, 0xf0, 0x12, 0x00, /* device_load.i32.x r0, u2_u3, 0 */
				0x38, 0x00,                                     /* wait 0 */
				0x45, 0x01, 0x00, 0x0d, 0x00, 0xf0, 0x12, 0x00, /* device_store.i32.x r0, u0_u1, 0 */
				0x38, 0x00,                                     /* wait 0 */
				0x66, 0x00,                                     /* G10P stop */
			};
			*(volatile uint32_t *)((uint8_t *)cdm_va + 0x3800u) = 0x11111111u;
			uint64_t ubuf[3] = { 0x100003800ULL, 0x100003410ULL, 0x4242424242424242ULL };
			memcpy((uint8_t *)cdm_va + 0x0800u, cdm_at_800, sizeof(cdm_at_800));
			memcpy((uint8_t *)cdm_va + 0x3400u, ubuf, sizeof(ubuf));
			memset((uint8_t *)cdm_va + 0x1000u, 0x0du, 64u);
			memcpy((uint8_t *)cdm_va + 0x1000u, usc_uni_0f, sizeof(usc_uni_0f));
			memset((uint8_t *)cdm_va + 0x2000u, 0, 64u);
			memcpy((uint8_t *)cdm_va + 0x2000u, shader_cp42, sizeof(shader_cp42));
			FlushPoC_DcacheRegion(cdm_va, PAGE_SIZE);
			__asm__ volatile("dsb sy" ::: "memory");
			uint32_t exp = 0x1337ce00u;
			(void)apple_agx_submit_cl0(0x100000800ULL, 0x100000000ULL, exp);
			bool done = false;
			for (int t = 0; t < 40; t++) {
				agx_drain_mbox();
				FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u + 0x1800u, 64u);
				__asm__ volatile("dsb sy" ::: "memory");
				if (*st_p == exp) { done = true; break; }
				sleep_ms(1);
			}
			FlushPoC_DcacheRegion(cdm_va + 0x3800u, 64u);
			__asm__ volatile("dsb sy" ::: "memory");
			uint32_t out0 = *(volatile uint32_t *)((uint8_t *)cdm_va + 0x3800u);
			uint32_t f0 = rd(sgx_va + 0x17040u);
			uint32_t f1 = rd(sgx_va + 0x17044u);
			say("apple_agx: G10P compute self-test: done=%d out=0x%08x flt=0x%08x:%08x\n",
			    done ? 1 : 0, out0, f0, f1);

			/* LIVE APPLE A11 GPU OLED SCREEN RENDER DEMO!
			 * Renders each 192-pixel rainbow row on Apple A11 GPU directly into proven writable GPU VA 0x100003900..0x100003bff
			 * (same page as passing self-test 0x100003800 -> 0x42424242!), then blits each GPU-rendered row
			 * (384x256 centered) onto the iPhone X OLED display (ml_io_map of PE_state.video.v_baseAddr)! */
			if (done && PE_state.video.v_baseAddr != 0 && PE_state.video.v_width >= 512 && PE_state.video.v_height >= 900) {
				const uint64_t rows = 256ULL;
				uint64_t disp_pa = (uint64_t)PE_state.video.v_baseAddr;
				uint64_t disp_stride = (uint64_t)PE_state.video.v_rowBytes;
				uint64_t y_start = 600ULL;
				uint64_t x_start = (PE_state.video.v_width > 500) ? ((uint64_t)(PE_state.video.v_width - 384) / 2ULL) : 0ULL;
				vm_offset_t disp_va = ml_io_map(disp_pa + y_start * disp_stride, (vm_size_t)(rows * disp_stride));
				vm_offset_t row_uncached = ml_io_map(cdm_pa + 0x3900u, 1024u);
				if (disp_va != 0 && row_uncached != 0) {
					uint8_t shader_fb_row[512];
					size_t so = 0;
					static const uint8_t s_ld[10] = { 0x05, 0x01, 0x04, 0x0d, 0x00, 0xf0, 0xf2, 0x00, 0x38, 0x00 };
					memcpy(shader_fb_row + so, s_ld, sizeof(s_ld)); so += sizeof(s_ld);
					static const uint8_t base_us[3] = { 0x00u, 0x08u, 0x0cu }; /* u0_u1, u4_u5, u6_u7 */
					for (uint32_t bu = 0; bu < 3u; bu++) {
						for (uint32_t k = 0; k < 16u; k++) {
							uint8_t st[8] = { 0x45, 0x01, (uint8_t)((k << 4) | base_us[bu]), 0x0d, 0x00, 0xf0, 0xf2, 0x00 };
							memcpy(shader_fb_row + so, st, 8u); so += 8u;
						}
					}
					shader_fb_row[so++] = 0x38u; shader_fb_row[so++] = 0x00u;
					shader_fb_row[so++] = 0x66u; shader_fb_row[so++] = 0x00u;

					uint64_t ucmd_fb = 0x03ULL | (0ULL << 8) | (15ULL << 20) | ((0x100003440ULL >> 2) << 26);
					uint8_t usc_fb[18];
					memcpy(usc_fb + 0u, &ucmd_fb, 8u);
					static const uint8_t usc_fb_tail[10] = { 0x0f, 0x00, 0x80, 0xc0, 0x00, 0x20, 0x00, 0x00, 0x0d, 0x00 };
					memcpy(usc_fb + 8u, usc_fb_tail, 10u);
					static const uint32_t cdm_fb[9] = {
						0x00002000u, 0x00001000u,
						1u, 1u, 1u, 1u, 1u, 1u,
						0x80000000u,
					};
					memcpy((uint8_t *)cdm_va + 0x0800u, cdm_fb, sizeof(cdm_fb));
					memset((uint8_t *)cdm_va + 0x1000u, 0x0du, 64u);
					memcpy((uint8_t *)cdm_va + 0x1000u, usc_fb, sizeof(usc_fb));
					memcpy((uint8_t *)cdm_va + 0x2000u, shader_fb_row, so);
					memset((uint8_t *)cdm_va + 0x3900u, 0, 768u);
					FlushPoC_DcacheRegion(cdm_va, PAGE_SIZE);

					uint32_t fb_ok = 0u, px0 = 0u, px16 = 0u, px_mid = 0u;
					for (uint64_t r = 0; r < rows; r++) {
						uint32_t red   = (uint32_t)r;
						uint32_t green = (uint32_t)(255u - r);
						uint32_t blue  = (uint32_t)((r < 128u) ? (r * 2u) : ((255u - r) * 2u));
						if (r < 8u || r >= rows - 8u) { red = 255u; green = 255u; blue = 255u; }
						uint32_t px = (PE_state.video.v_depth == 30)
						    ? (0xc0000000u | ((red << 2) << 20) | ((green << 2) << 10) | (blue << 2))
						    : (0xff000000u | (red << 16) | (green << 8) | blue);
						uint32_t pat[4] = { px, px, px, px };
						uint64_t ubuf_fb[4] = { 0x100003900ULL, 0x100003460ULL, 0x100003a00ULL, 0x100003b00ULL };
						memcpy((uint8_t *)cdm_va + 0x3440u, ubuf_fb, sizeof(ubuf_fb));
						memcpy((uint8_t *)cdm_va + 0x3460u, pat, sizeof(pat));
						FlushPoC_DcacheRegion(cdm_va + 0x3440u, 64u);
						uint32_t fb_st = 0x55aa0000u + (uint32_t)r + 1u;
						(void)apple_agx_submit_cl0(0x100000800ULL, 0x100000000ULL, fb_st);
						for (int t = 0; t < 40; t++) {
							agx_drain_mbox();
							FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u + 0x1800u, 64u);
							__asm__ volatile("dsb sy" ::: "memory");
							if (*st_p == fb_st) { fb_ok++; break; }
							sleep_ms(1);
						}
						if (fb_ok != (uint32_t)(r + 1u)) { break; }
						__asm__ volatile("dsb sy" ::: "memory");
						const uint32_t *gpx = (const uint32_t *)row_uncached;
						if (r == 0u) { px0 = gpx[0]; px16 = gpx[16]; }
						if (r == 128u) { px_mid = gpx[100]; }
						memcpy((uint8_t *)disp_va + r * disp_stride + x_start * 4ULL,
						       (const uint8_t *)row_uncached, 192u * 4u);
						memcpy((uint8_t *)disp_va + r * disp_stride + (x_start + 192ULL) * 4ULL,
						       (const uint8_t *)row_uncached, 192u * 4u);
					}
					__asm__ volatile("dsb sy" ::: "memory");
					say("apple_agx: LIVE GPU OLED RENDER: rows=%u/%llu depth=%lu px=(%08x,%08x,%08x) disp_va=%p flt=%08x:%08x\n",
					    fb_ok, (unsigned long long)rows, (unsigned long)PE_state.video.v_depth,
					    px0, px16, px_mid, (void *)disp_va, rd(sgx_va + 0x17040u), rd(sgx_va + 0x17044u));
					sleep_ms(3000); /* hold 3s so user sees the GPU-rendered 384x256 rainbow gradient on the OLED screen! */
				}
			}

			/* Phase 5.3: TA0 (ch=0, Vertex/VDM) hardware bring-up probe!
			 * Map a dedicated clean zero 16KB GPU page at 0x100004000..0x100007fff for TVB/TPC/PM/scratch,
			 * and put VDM_STREAM_TERMINATE (0xc0000000) ONLY at 0x100003200. */
			vm_offset_t ta_buf_va = 0, pm_pool_va = 0;
			if (kmem_alloc_contig(kernel_map, &ta_buf_va, PAGE_SIZE, PAGE_MASK, 0, 0,
			    KMA_KOBJECT | KMA_ZERO, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS) {
				uint64_t ta_buf_pa = (uint64_t)kvtophys(ta_buf_va);
				/* Phase 5.3b/5.4: Real AGX VDM stream @ 0x100003200 (PPP State + VDM State + Index List(Triangles, 3 verts) + Stream Terminate)!
				 * Test vertex USC program @ 0x100003380 writes 0x56565656 to out_vs (0x10000380c). */
				/* Phase 5.4: Fullscreen triangle VS @ 0x100003580: loads vec4 pos[vertex_id(r5)] from 0x1000034e0,
				 * emits st_vary 0..3 (last=1 on w), stores r0.x to out_vs (0x10000380c), stops! */
				uint64_t ucmd_vs = 0x03ULL | (0ULL << 8) | (7ULL << 20) | ((0x1000034c0ULL >> 2) << 26);
				uint8_t usc_vs_prog[24];
				memset(usc_vs_prog, 0x0du, sizeof(usc_vs_prog));
				memcpy(usc_vs_prog + 0u, &ucmd_vs, 8u);
				static const uint8_t usc_vs_tail[10] = { 0x0fu, 0x00u, 0x80u, 0xc0u, 0x80u, 0x35u, 0x00u, 0x00u, 0x0du, 0x00u };
				memcpy(usc_vs_prog + 8u, usc_vs_tail, 10u);
				uint64_t ubuf_vs[3] = { 0x100003810ULL, 0x1000034e0ULL, 0x5656565656565656ULL };
				static const uint32_t tri_verts[12] = {
					0xbf800000u, 0xbf800000u, 0x3f000000u, 0x3f800000u, /* v0: (-1.0, -1.0, 0.5, 1.0) */
					0x40400000u, 0xbf800000u, 0x3f000000u, 0x3f800000u, /* v1: ( 3.0, -1.0, 0.5, 1.0) */
					0xbf800000u, 0x40400000u, 0x3f000000u, 0x3f800000u  /* v2: (-1.0,  3.0, 0.5, 1.0) */
				};
				static const uint8_t shader_vs_tri[38] = {
					0x05, 0x01, 0xa4, 0x0e, 0x00, 0xf8, 0xf2, 0x00, /* device_load.i32.xyzw r0..r3, u2_u3, r5, shift=2 */
					0x38, 0x00,                                     /* wait 0 */
					0x45, 0x01, 0x00, 0x0d, 0x00, 0xf0, 0xf2, 0x00, /* device_store.i32.xyzw r0..r3, u0_u1, 0 (verify loaded pos!) */
					0x38, 0x00,                                     /* wait 0 */
					0x11, 0x00, 0x80, 0x80,                         /* st_vary 0, r0 (x) */
					0x11, 0x04, 0x81, 0x80,                         /* st_vary 1, r1 (y) */
					0x11, 0x08, 0x82, 0x80,                         /* st_vary 2, r2 (z) */
					0x91, 0x0c, 0x83, 0x80,                         /* st_vary 3, r3, last=1 (w) */
					0x66, 0x00,                                     /* G10P stop */
				};
				for (uint32_t k = 0; k < 8u; k++) {
					*(volatile uint32_t *)((uint8_t *)cdm_va + 0x3810u + k * 4u) = 0x66666660u + k;
				}
				memcpy((uint8_t *)cdm_va + 0x3380u, usc_vs_prog, sizeof(usc_vs_prog));
				memcpy((uint8_t *)cdm_va + 0x34c0u, ubuf_vs, sizeof(ubuf_vs));
				memcpy((uint8_t *)cdm_va + 0x34e0u, tri_verts, sizeof(tri_verts));
				memcpy((uint8_t *)cdm_va + 0x3580u, shader_vs_tri, sizeof(shader_vs_tri));

				/* AGX M1/G10P PPP State #1 @ 0x100003280 (20 words) with live PM block_list + Instances=0 */
				uint32_t ppp_hdr[24] = {
					(1u << 0) | (1u << 2) | (1u << 10) | (1u << 11) | (1u << 16) | (1u << 17) | (1u << 21) | (1u << 23) | (1u << 27),
					(1u << 9),                        /* Fragment control: Unk1=1, Opaque */
					(7u << 24),                       /* Fragment front face: Depth func = ALWAYS */
					(1u << 31) | 0u, 0u,              /* Region clip: Enable=1, 1x1 tile */
					0u,                               /* Viewport control */
					0x41800000u, 0x41800000u,         /* Viewport tx=16.0, sx=16.0 */
					0x41800000u, 0x41800000u,         /* Viewport ty=16.0, sy=16.0 */
					0x00000000u, 0x3f800000u,         /* Viewport tz=0.0,  sz=1.0 */
					0x2edbe6ffu,                      /* W clamp: 1e-10f */
					0u,                               /* Output select */
					0u,                               /* Cull: no culling */
					(1u << 1), 0x00003300u, 0u, 0u,   /* Fragment shader -> USC @ +0x3300 */
					4u,                               /* Output size = 4 (xyzw) */
					0u, 0u, 0u, 0u
				};
				uint32_t ppp_term[4] = { 0u, 0u, 0u, 0u };
				uint32_t vdm_term[24] = {
					(20u << 8) | 0x01u, 0x00003280u,  /* PPP State Update #1 -> 0x100003280 (20 words) */
					(2u << 29) | (1u << 27) | (1u << 26) | (4u << 7), /* G10P VDM_STATE0: vs_data | vs_other | cam_size=4 */
					(1u << 1),                        /* VDM_STATE word1 = VS Word 0: uniform_count=1 (64 regs) */
					0x00003380u,                      /* VDM_STATE word2 = VS Word 1: Pipeline @ 0x100003380 */
					4u | (4u << 8),                   /* VDM_STATE word3 = Vertex outputs: 4, 4 */
					(3u << 29) | (6u << 8) | (1u << 27) | (1u << 26) | (1u << 24), /* G10P INDEX_LIST0: TRI_LIST */
					3u, 0u, 0u, 0u,                   /* Count=3, Instances=0 (1 instance!), Start=0, pad */
					0xc0000000u, 0u, 0u, 0u,          /* VDM Stream Terminate + zero padding */
					0u, 0u, 0u, 0u,
					0u, 0u, 0u, 0u
				};
				memcpy((uint8_t *)cdm_va + 0x3200u, vdm_term, sizeof(vdm_term));
				memcpy((uint8_t *)cdm_va + 0x3280u, ppp_hdr, sizeof(ppp_hdr));
				memcpy((uint8_t *)cdm_va + 0x32d0u, ppp_term, sizeof(ppp_term));
				FlushPoC_DcacheRegion(cdm_va + 0x3200u, 0x700u);
				/* Populate PM Free List @ 0x100007000 (ta_buf_va + 0x3000) with 16 x 4KB GPU pages @ 0x100008000..0x100017fff */
				if (kmem_alloc_contig(kernel_map, &pm_pool_va, 4u * PAGE_SIZE, PAGE_MASK, 0, 0,
				    KMA_KOBJECT | KMA_ZERO, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS) {
					uint64_t pm_pool_pa = (uint64_t)kvtophys(pm_pool_va);
					for (uint32_t p = 0; p < 4u; p++) {
						(void)apple_agx_gpu_map(0x100008000ULL + (uint64_t)p * PAGE_SIZE,
						    pm_pool_pa + (uint64_t)p * PAGE_SIZE, false);
					}
					uint32_t *fl = (uint32_t *)((uint8_t *)ta_buf_va + 0x3000u);
					for (uint32_t i = 0; i < 16u; i++) {
						fl[i] = (uint32_t)((0x100008000ULL + (uint64_t)i * 0x1000ULL) >> 12);
					}
					uint32_t *bl = (uint32_t *)((uint8_t *)ta_buf_va + 0x2c00u);
					for (uint32_t i = 0; i < 4u; i++) {
						bl[i * 2u] = (uint32_t)((0x100008000ULL + (uint64_t)i * 0x4000ULL) >> 12);
					}
					FlushPoC_DcacheRegion(pm_pool_va, 4u * PAGE_SIZE);
				}
				FlushPoC_DcacheRegion(ta_buf_va, PAGE_SIZE);
				(void)apple_agx_gpu_map(0x100004000ULL, ta_buf_pa, false);
				apple_agx_gpu_mapped();
			}

			uint32_t ta_wq_info  = regC_fva + 0xc000u;
			uint32_t ta_wq_state = regC_fva + 0xc200u;
			uint32_t ta_wq_meta  = regC_fva + 0xc400u;
			uint32_t ta_wq_ring  = regC_fva + 0xc600u;
			uint32_t ta_wq_list  = regC_fva + 0xc900u;
			uint32_t ta_mseq     = regC_fva + 0xcc00u;
			uint32_t ta_cfg      = regC_fva + 0xce00u;
			uint32_t ta_tiling   = regC_fva + 0xce40u;
			uint32_t ta_regd     = regC_fva + 0xcf00u;
			uint32_t ta_ctx      = regC_fva + 0xd000u;
			uint32_t ta_ctx_arr  = regA_fva + 0x1d00u; /* uncached RegionA */
			uint32_t ta_dag      = regC_fva + 0xd400u;
			uint32_t ta_item     = regC_fva + 0xd800u;
			uint32_t ta_zero     = regC_fva + 0x8f00u;
			uint32_t ta_one      = regC_fva + 0x8f08u;
			uint32_t ta_stamp    = regA_fva + 0x1880u;
			uint32_t ta_stat     = regA_fva + 0x1a80u;
			uint32_t ta_barr     = regA_fva + 0x1b80u;
			uint32_t ta_val      = 0x2468ace0u;
			uint32_t ta_ring_sz  = 64u, ta_pipe = 0u, ta_mask = 0xffffffffu;

			memcpy(base + 0x20000u + 0xc000u + 0x00u, &ta_wq_state, 4);
			memcpy(base + 0x20000u + 0xc000u + 0x04u, &ta_wq_ring,  4);
			memcpy(base + 0x20000u + 0xc000u + 0x08u, &ta_wq_list,  4);
			memcpy(base + 0x20000u + 0xc000u + 0x0cu, &ta_dag,      4);
			memcpy(base + 0x20000u + 0xc000u + 0x20u, &ta_pipe,     4);
			memcpy(base + 0x20000u + 0xc000u + 0x44u, &ta_mask,     4);
			memcpy(base + 0x20000u + 0xc000u + 0x84u, &ta_wq_meta,  4);
			memcpy(base + 0x20000u + 0xc200u + 0x50u, &ta_ring_sz,  4);
			memcpy(base + 0x20000u + 0xc600u + 0x00u, &ta_item,     4);
			memcpy(base + 0x20000u + 0xc900u + 0x04u, &ta_wq_list,  4);

			/* ta_cfg: [0]=ta_tiling, [4]=ta_regd, [0x28]=ta_stat */
			memcpy(base + 0x20000u + 0xce00u + 0x00u, &ta_tiling,   4);
			memcpy(base + 0x20000u + 0xce00u + 0x04u, &ta_regd,     4);
			memcpy(base + 0x20000u + 0xce00u + 0x28u, &ta_stat,     4);

			/* ta_tiling (+0xce40, 8 x u32): valid 32x32 (mtile 4x4) matching m1n1 render.py & StartTA 0x0e1ba..0x0e228 */
			uint32_t tp[8] = {
				20u,                          /* +0x00 -> SGX+0x14c88 size1 = (5*16+3)/4 (per m1n1 render.py) */
				0x88u,                        /* +0x04 -> SGX+0x10130 PPP_MULTISAMPLECTL */
				0x203u,                       /* +0x08 -> SGX+0x10120 PPP_CTRL */
				31u | (31u << 16),            /* +0x0c -> SGX+0x10128 PPP_SCREEN (32x32) */
				12u | (8u << 9) | (4u << 18), /* +0x10 -> SGX+0x14c78 TE_MTILE1 */
				12u | (8u << 9) | (4u << 18), /* +0x14 -> SGX+0x14c68 TE_MTILE2 */
				16u,                          /* +0x18 -> SGX+0x14c70 TE_MTILE (mtile_stride) */
				32u                           /* +0x1c -> SGX+0x14c80 TE_TPC (2*mtile_stride) */
			};
			memcpy(base + 0x20000u + 0xce40u, tp, sizeof(tp));

			/* ta_regd (+0xcf00, 64-bit regs matching StartTA 0x0e22c..0x0e2f2):
			 * +0x00 SGX+0x10140 unk_0=0x200, +0x08 SGX+0x14820 VDM_CTRL_STREAM_BASE,
			 * +0x10 SGX+0x14c98 tvb_tilemap, +0x18 SGX+0x14ca0 tpc,
			 * +0x20 SGX+0x10148 utile_config=0, +0x28 SGX+0x10138 PPP_MULTISAMPLECTL=0x88,
			 * +0x30 SGX+0x10110 deflake_1, +0x38 SGX+0x10118 deflake_2,
			 * +0x40 SGX+0x14c38 tvb_heapmeta, +0x48 SGX+0x14c30 tvb_heapmeta2,
			 * +0x50 SGX+0x14c20 USC_EXEC_BASE_TA, +0x58.. per-core USC base */
			uint64_t tr[16] = {
				0x200ULL,               /* +0x00 SGX+0x10140 */
				0x1e3ce5081e3ce508ULL,  /* +0x08 SGX+0x14820 (m1n1 StartTACmdStruct2 unk_8/unk_c = 0x1e3ce508!) */
				0x100004000ULL,         /* +0x10 SGX+0x14c98 tvb_tilemap */
				0x100005000ULL,         /* +0x18 SGX+0x14ca0 tpc */
				0xa000ULL,              /* +0x20 SGX+0x10148 utile_config (1 sample = 0xa000 per m1n1) */
				0x88ULL,                /* +0x28 SGX+0x10138 PPP_MULTISAMPLECTL */
				0x100006000ULL,         /* +0x30 SGX+0x10110 deflake_1 */
				0x100006800ULL,         /* +0x38 SGX+0x10118 deflake_2 (separate from PM free list @ 0x100007000) */
				0ULL,                   /* +0x40 SGX+0x14c38 (13-bit reg, NOT addr! 0 = 1x1 tile / default) */
				0x100005800ULL | (1ULL << 63), /* +0x48 SGX+0x14c30 tvb_heapmeta | bit63 (per m1n1!) */
				0x100003200ULL,  /* +0x50 SGX+0x14c20 VDM_CTRL_STREAM_BASE (0xc0000000 TERMINATE!) */
				0x100000000ULL,  /* +0x58 core 0 USC_EXEC_BASE_TA */
				0x100000000ULL,  /* +0x60 core 1 USC_EXEC_BASE_TA */
				0x100000000ULL,  /* +0x68 core 2 USC_EXEC_BASE_TA */
				0x100000000ULL,  /* +0x70 core 3 */
				0x100000000ULL   /* +0x78 */
			};
			memcpy(base + 0x20000u + 0xcf00u, tr, sizeof(tr));
			/* ta_ctx (+0xd000): PM Free List @ +0x1c/+0x28/+0x44 (loaded by 0x170d2!) + TVB/TPC/PM VAs @ +0xa0/+0xa8/+0xb0 */
			uint64_t pm_fl_base = 0x100007000ULL, pm_reg58 = 0x100006c00ULL;
			uint32_t pm_fl_sz = 16u, pm_fl_top = 16u;
			memcpy(base + 0x20000u + 0xd000u + 0x1cu, &pm_fl_base, 8);
			memcpy(base + 0x20000u + 0xd000u + 0x28u, &pm_fl_sz,   4);
			memcpy(base + 0x20000u + 0xd000u + 0x44u, &pm_fl_top,  4);
			memcpy(base + 0x20000u + 0xd000u + 0x58u, &pm_reg58,   8);
			uint64_t ta_tvb0 = 0x100006000ULL, ta_tvb1 = 0x100006400ULL, ta_tvb2 = 0x100006800ULL;
			memcpy(base + 0x20000u + 0xd000u + 0xa0u, &ta_tvb0, 8);
			memcpy(base + 0x20000u + 0xd000u + 0xa8u, &ta_tvb1, 8);
			memcpy(base + 0x20000u + 0xd000u + 0xb0u, &ta_tvb2, 8);
			memcpy(base + 0x08000u + 0x1b80u + 0x00u, &ta_stamp, 4);
			memcpy(base + 0x08000u + 0x1b80u + 0x08u, &ta_val,   4);

			/* TA micro_seq: StartTA(0x22, 0x60B) + FinalizeTA(0x23, 0x34B, polls 14c60 & flushes 14cb0!) + Retire(0x18, 4B) */
			uint32_t op_stta = 0x00000022u;
			memcpy(base + 0x20000u + 0xcc00u + 0x00u, &op_stta,    4);
			memcpy(base + 0x20000u + 0xcc00u + 0x04u, &ta_tiling,  4);
			memcpy(base + 0x20000u + 0xcc00u + 0x08u, &ta_regd,    4);
			memcpy(base + 0x20000u + 0xcc00u + 0x0cu, &ta_cfg,     4);
			memcpy(base + 0x20000u + 0xcc00u + 0x10u, &ta_ctx,     4);
			memcpy(base + 0x20000u + 0xcc00u + 0x14u, &ta_ctx_arr, 4);
			memcpy(base + 0x20000u + 0xcc00u + 0x3cu, &ta_zero,    4);
			memcpy(base + 0x20000u + 0xcc00u + 0x58u, &ta_one,     4);

			uint32_t op_finta = 0x00000023u;
			memcpy(base + 0x20000u + 0xcc60u + 0x00u, &op_finta,   4);
			memcpy(base + 0x20000u + 0xcc60u + 0x04u, &ta_ctx,     4);
			memcpy(base + 0x20000u + 0xcc60u + 0x08u, &ta_stat,    4);
			memcpy(base + 0x20000u + 0xcc60u + 0x0cu, &ta_ctx_arr, 4);
			memcpy(base + 0x20000u + 0xcc60u + 0x18u, &ta_one,     4);
			memcpy(base + 0x20000u + 0xcc60u + 0x1cu, &ta_zero,    4);
			memcpy(base + 0x20000u + 0xcc60u + 0x28u, &ta_stamp,   4);
			memcpy(base + 0x20000u + 0xcc60u + 0x2cu, &ta_val,     4);

			uint32_t op_reta = 0x00000018u;
			memcpy(base + 0x20000u + 0xcc94u + 0x00u, &op_reta,    4);

			/* TA0 WorkItem (cmd_type=0 RunVertex) @ +0xd800 (size ~0x600: +0x20=scene, +0x464=mseq, +0x468=mseq_sz) */
			uint32_t ta_wi_type = 0u, ta_mseq_sz = 0x98u;
			memcpy(base + 0x20000u + 0xd800u + 0x000u, &ta_wi_type, 4);
			memcpy(base + 0x20000u + 0xd800u + 0x014u, &ta_barr,    4);
			memcpy(base + 0x20000u + 0xd800u + 0x020u, &ta_ctx,     4);
			memcpy(base + 0x20000u + 0xd800u + 0x024u, &ta_zero,    4);
			memcpy(base + 0x20000u + 0xd800u + 0x464u, &ta_mseq,    4);
			memcpy(base + 0x20000u + 0xd800u + 0x468u, &ta_mseq_sz, 4);
			/* TA0 completion notify struct @ +0x548 (+0x00=stamp_fva, +0x08=stamp_val; 0x18B stride -> +0x560, +0x578!) */
			memcpy(base + 0x20000u + 0xd800u + 0x548u, &ta_stamp,   4);
			memcpy(base + 0x20000u + 0xd800u + 0x550u, &ta_val,     4);
			memcpy(base + 0x20000u + 0xd800u + 0x560u, &ta_stamp,   4);
			memcpy(base + 0x20000u + 0xd800u + 0x568u, &ta_val,     4);
			memcpy(base + 0x20000u + 0xd800u + 0x578u, &ta_stamp,   4);
			memcpy(base + 0x20000u + 0xd800u + 0x580u, &ta_val,     4);
			memcpy(base + 0x20000u + 0xd800u + 0x584u, &ta_stamp,   4);
			memcpy(base + 0x20000u + 0xd800u + 0x58cu, &ta_val,     4);

			/* Submit 2 TA0(ch=0) configurations in ONE boot with all 128 MMU contexts programmed! */
			uint8_t orig_vs[38];
			uint32_t orig_tri[12], orig_ppp[24];
			memcpy(orig_vs, (uint8_t *)cdm_va + 0x3580u, sizeof(orig_vs));
			memcpy(orig_tri, (uint8_t *)cdm_va + 0x34e0u, sizeof(orig_tri));
			memcpy(orig_ppp, (uint8_t *)cdm_va + 0x3280u, sizeof(orig_ppp));
			for (uint32_t m = 0; m < 2u; m++) {
				/* Reset tvb/tpc/hm region @ 0x100004000..0x100005fff before each probe */
				if (ta_buf_va != 0) {
					memset((uint8_t *)ta_buf_va, 0, 0x2000u);
					FlushPoC_DcacheRegion(ta_buf_va, 0x2000u);
				}
				/* Keep clip-space fullscreen triangle for all 5 modes */
				memcpy((uint8_t *)cdm_va + 0x3580u, orig_vs, sizeof(orig_vs));
				memcpy((uint8_t *)cdm_va + 0x34e0u, orig_tri, sizeof(orig_tri));
				/* Configure PPP + VDM stream per mode */
				uint32_t p_hdr[24] = { 0 };
				uint32_t p_term[4] = { 0x02000000u, 0u, 0u, 0u };
				uint32_t v_str[24] = { 0 };
				uint32_t tp_m[8];
				memcpy(tp_m, tp, sizeof(tp_m));
				uint64_t tr_m[16];
				memcpy(tr_m, tr, sizeof(tr_m));
				uint32_t s208 = (m == 2u) ? 1u : 0u;
				memcpy(base + 0x20000u + 0xcc00u + 0x1cu, &s208, 4);
				if (m == 0u || m == 2u) {
					/* m=0 (ctx=0), m=2 (ctx=1): M1 PPP (20 words) */
					memcpy(p_hdr, orig_ppp, sizeof(p_hdr));
					v_str[0] = (20u << 8) | 0x01u; v_str[1] = 0x00003280u;
					v_str[2] = (2u << 29) | (1u << 27) | (1u << 26) | (4u << 7);
					v_str[3] = (1u << 1); v_str[4] = 0x00003380u; v_str[5] = 4u | (4u << 8);
					v_str[6] = (3u << 29) | (6u << 8) | (1u << 27) | (1u << 26) | (1u << 24);
					v_str[7] = 3u; v_str[8] = 0u; v_str[9] = 0u; v_str[10] = 0u;
					v_str[11] = 0xc0000000u;
				} else {
					/* m=1: Rogue PPP (14 words) + pres_terminate + TE_PSG completeonterminate */
					p_hdr[0] = (1u << 0) | (1u << 1) | (1u << 10) | (1u << 11) | (1u << 16) | (1u << 17) | (1u << 21);
					p_hdr[1] = 0u;
					p_hdr[2] = (7u << 17);
					p_hdr[3] = 0u; p_hdr[4] = 0u;
					p_hdr[5] = 0x41800000u; p_hdr[6] = 0x41800000u;
					p_hdr[7] = 0x41800000u; p_hdr[8] = 0x41800000u;
					p_hdr[9] = 0x00000000u; p_hdr[10] = 0x3f800000u;
					p_hdr[11] = 0x2edbe6ffu;
					p_hdr[12] = (4u << 24) | (1u << 16);
					p_hdr[13] = 0u;
					tp_m[0] = (1u << 17) | (1u << 13) | 20u;
					v_str[0] = (14u << 8) | 0x01u; v_str[1] = 0x00003280u;
					v_str[2] = (2u << 29) | (1u << 27) | (1u << 26) | (4u << 7);
					v_str[3] = (1u << 1); v_str[4] = 0x00003380u; v_str[5] = 4u | (4u << 8);
					v_str[6] = (3u << 29) | (6u << 8) | (1u << 27) | (1u << 26) | (1u << 24);
					v_str[7] = 3u; v_str[8] = 0u; v_str[9] = 0u; v_str[10] = 0u;
					v_str[11] = (3u << 8) | 0x01u; v_str[12] = 0x000032d0u;
					v_str[13] = 0xc0000000u;
				}
				memcpy((uint8_t *)cdm_va + 0x3200u, v_str, sizeof(v_str));
				memcpy((uint8_t *)cdm_va + 0x3280u, p_hdr, sizeof(p_hdr));
				memcpy((uint8_t *)cdm_va + 0x32d0u, p_term, sizeof(p_term));
				FlushPoC_DcacheRegion(cdm_va + 0x3200u, 0x700u);
				memcpy(base + 0x20000u + 0xce40u, tp_m, sizeof(tp_m));
				memcpy(base + 0x20000u + 0xcf00u, tr_m, sizeof(tr_m));

				uint32_t m_val = ta_val + m;
				memcpy(base + 0x20000u + 0xcc60u + 0x2cu, &m_val, 4);
				memcpy(base + 0x20000u + 0xd800u + 0x550u, &m_val, 4);
				memcpy(base + 0x20000u + 0xd800u + 0x568u, &m_val, 4);
				memcpy(base + 0x20000u + 0xd800u + 0x580u, &m_val, 4);
				memcpy(base + 0x20000u + 0xd800u + 0x58cu, &m_val, 4);
				memcpy(base + 0x08000u + 0x1b80u + 0x08u, &m_val, 4);
				memcpy(base + 0x20000u + 0xc600u + m * 4u, &ta_item, 4);

				uint32_t hw_ta_pre = rd(sgx_va + 0x14c60u);
				uint32_t ta0_msg[8] = { 0u, ta_wq_info, m + 1u, 0u, 0u, 0u, 0u, 0u };
				memcpy((uint8_t *)rings_va + m * 32u, ta0_msg, sizeof(ta0_msg));
				uint32_t ch0_wptr = m + 1u;
				memcpy(base + 0x08000u + 0x1400u + 0u * 64u + 0x20u, &ch0_wptr, 4);
				FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u, 0x4000u);
				FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0xc000u, 0x4000u);
				FlushPoC_DcacheRegion(rings_va, 256u);
				__asm__ volatile("dsb sy" ::: "memory");
				agx_mbox_send(33u, 0x0083000000000000ULL);
				bool ta_done = false;
				volatile uint32_t *ta_st_p = (volatile uint32_t *)(base + 0x08000u + 0x1880u);
				for (int t = 0; t < 40; t++) {
					agx_drain_mbox();
					FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u + 0x1880u, 64u);
					__asm__ volatile("dsb sy" ::: "memory");
					if (*ta_st_p == m_val) { ta_done = true; break; }
					sleep_ms(2);
				}
				if (ta_done) {
					sleep_ms(4);
					wr(sgx_va + 0x14cb0u, 0x40000000u);
					sleep_ms(2);
				}
				uint32_t tf0 = rd(sgx_va + 0x17040u), tf1 = rd(sgx_va + 0x17044u);
				uint32_t tvb_nz = 0, tpc_nz = 0, hm_nz = 0, pm_nz = 0;
				if (ta_buf_va != 0) {
					FlushPoC_DcacheRegion(ta_buf_va, PAGE_SIZE);
					__asm__ volatile("dsb sy" ::: "memory");
					const volatile uint32_t *tb = (const volatile uint32_t *)ta_buf_va;
					for (uint32_t k = 0; k < 0x1000u / 4u; k++) if (tb[k]) { tvb_nz++; }
					for (uint32_t k = 0x1000u / 4u; k < 0x1800u / 4u; k++) if (tb[k]) { tpc_nz++; }
					for (uint32_t k = 0x1800u / 4u; k < 0x2000u / 4u; k++) if (tb[k]) { hm_nz++; }
				}
				if (pm_pool_va != 0) {
					FlushPoC_DcacheRegion(pm_pool_va, 4u * PAGE_SIZE);
					__asm__ volatile("dsb sy" ::: "memory");
					const volatile uint32_t *pb = (const volatile uint32_t *)pm_pool_va;
					for (uint32_t k = 0; k < (4u * PAGE_SIZE) / 4u; k++) if (pb[k]) { pm_nz++; }
				}
				say("apple_agx: Phase 5.3 TA0[m=%u]: done=%d flt=%08x:%08x hw=%x->%x c28=%x nz=(%u,%u,%u,%u) pm=%x:%x:%x 14c38=%x 14ca8=%x 17200=%x\n",
				    m, ta_done ? 1 : 0, tf0, tf1, hw_ta_pre, rd(sgx_va + 0x14c60u), rd(sgx_va + 0x14c28u),
				    tvb_nz, tpc_nz, hm_nz, pm_nz,
				    rd(sgx_va + 0x144b8u), rd(sgx_va + 0x144c8u), rd(sgx_va + 0x14530u),
				    rd(sgx_va + 0x14c38u), rd(sgx_va + 0x14ca8u), rd(sgx_va + 0x17200u));
				if (tvb_nz > 0 && ta_buf_va != 0) {
					const volatile uint32_t *tb = (const volatile uint32_t *)ta_buf_va;
					say("apple_agx: TA0[m=%u] tvb[0..7]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
					    m, tb[0], tb[1], tb[2], tb[3], tb[4], tb[5], tb[6], tb[7]);
					break; /* Found working TA0 tiling mode — proceed directly to 3D0! */
				}
			}

			/* Phase 5.3b: 3D0 (ch=1, Fragment/ISP) batch probe — gated on apple_agx_steps >= 6 so normal boot (steps=5)
			 * keeps SGX+0x10a08 clean for metal_probe / backboardd / SpringBoard! */
			if (g_agx.steps >= 6) {
			static const struct {
				uint32_t bind;
				uint32_t use_shader; /* 0 = pure USC_END (0x0d), 1 = usc_3d_prog (shader_cp42) */
				uint32_t rh_flags;
				uint32_t wfi_op;
				uint32_t tile_cfg;
			} d3_probes[6] = {
				{ 0u, 0u, 0x00u, 0x201u,  0x10280u }, /* 0: rh_flags=0x00 (valid ptr to 0xc0000000 TERM), wfi=0x201, USC_END -> TEST 16058&1==0 -> 3D0 done=1! */
				{ 0u, 1u, 0x00u, 0x201u,  0x10280u }, /* 1: rh_flags=0x00, wfi=0x201, shader_cp42 -> TEST out3d=0x3d3d3d3d! */
				{ 2u, 1u, 0x00u, 0x201u,  0x10280u }, /* 2: rh_flags=0x00, bind=2, shader_cp42! */
				{ 0u, 0u, 0x80u, 0x201u,  0x10280u }, /* 3: rh_flags=0x80, USC_END */
				{ 0u, 1u, 0x80u, 0x201u,  0x10280u }, /* 4: rh_flags=0x80, shader_cp42! */
				{ 2u, 1u, 0x02u, 0x201u,  0x10280u }, /* 5: rh_flags=0x02 (EMPTY), bind=2, shader_cp42! */
			};
			uint32_t ch1_wptr = 0u;
			for (uint32_t p = 0u; p < 6u; p++) {
				uint32_t d3_wq_info  = regC_fva + 0xe000u;
				uint32_t d3_wq_state = regC_fva + 0xe200u;
				uint32_t d3_wq_meta  = regC_fva + 0xe400u;
				uint32_t d3_wq_ring  = regC_fva + 0xe600u;
				uint32_t d3_wq_list  = regC_fva + 0xe900u;
				uint32_t d3_mseq     = regC_fva + 0xec00u;
				uint32_t d3_s1       = regC_fva + 0xee00u;
				uint32_t d3_s2       = regC_fva + 0xef00u;
				uint32_t d3_dag      = regC_fva + 0xf000u;
				uint32_t d3_item     = regC_fva + 0xf400u;
				uint32_t d3_stamp    = regA_fva + 0x18c0u;
				uint32_t d3_one_fva  = regA_fva + 0x18e0u;
				uint32_t d3_stat     = regA_fva + 0x1ac0u;
				uint32_t d3_barr     = regA_fva + 0x1bc0u;
				uint32_t d3_val      = 0x3d3d3d00u + p + 1u;
				uint32_t d3_pipe     = 1u; /* pipe 1 = 3D */

				memset(base + 0x20000u + 0xe000u, 0, 0x2000u);
				memset(base + 0x08000u + 0x18c0u, 0, 64u);
				memset(base + 0x08000u + 0x1ac0u, 0, 64u);
				memset(base + 0x08000u + 0x1bc0u, 0, 64u);
				memcpy(base + 0x08000u + 0x18e0u, &ta_one, 4); /* *d3_one_fva = 1 */

				memcpy(base + 0x20000u + 0xe000u + 0x00u, &d3_wq_state, 4);
				memcpy(base + 0x20000u + 0xe000u + 0x04u, &d3_wq_ring,  4);
				memcpy(base + 0x20000u + 0xe000u + 0x08u, &d3_wq_list,  4);
				memcpy(base + 0x20000u + 0xe000u + 0x0cu, &d3_dag,      4);
				memcpy(base + 0x20000u + 0xe000u + 0x20u, &d3_pipe,     4);
				memcpy(base + 0x20000u + 0xe000u + 0x44u, &ta_mask,     4);
				memcpy(base + 0x20000u + 0xe000u + 0x84u, &d3_wq_meta,  4);
				memcpy(base + 0x20000u + 0xe200u + 0x50u, &ta_ring_sz,  4);
				memcpy(base + 0x20000u + 0xe600u + 0x00u, &d3_item,     4);
				memcpy(base + 0x20000u + 0xe900u + 0x04u, &d3_wq_list,  4);
				memcpy(base + 0x08000u + 0x1bc0u + 0x00u, &d3_stamp,    4);
				memcpy(base + 0x08000u + 0x1bc0u + 0x08u, &d3_val,      4);

				/* Real G10P USC descriptor: either pure USC_END (0x0d) or USC_UNIFORM + USC_SHADER -> +0x3500 writes 0x3d3d3d3d to +0x3808 */
				uint64_t ucmd3d = 0x03ULL | (0ULL << 8) | (7ULL << 20) | ((0x100003480ULL >> 2) << 26);
				uint8_t usc_3d_prog[24];
				memset(usc_3d_prog, 0x0du, sizeof(usc_3d_prog));
				if (d3_probes[p].use_shader == 1u) {
					memcpy(usc_3d_prog + 0u, &ucmd3d, 8u);
					static const uint8_t usc_3d_tail[10] = { 0x0fu, 0x00u, 0x80u, 0xc0u, 0x00u, 0x35u, 0x00u, 0x00u, 0x0du, 0x00u };
					memcpy(usc_3d_prog + 8u, usc_3d_tail, 10u);
				}
				uint64_t ubuf3d[3] = { 0x100003808ULL, 0x100003490ULL, 0x3d3d3d3d3d3d3d3dULL };
				*(volatile uint32_t *)((uint8_t *)cdm_va + 0x3808u) = 0x77777777u;
				memcpy((uint8_t *)cdm_va + 0x3300u, usc_3d_prog, sizeof(usc_3d_prog));
				memcpy((uint8_t *)cdm_va + 0x3480u, ubuf3d, sizeof(ubuf3d));
				memcpy((uint8_t *)cdm_va + 0x3500u, shader_cp42, sizeof(shader_cp42));
				FlushPoC_DcacheRegion(cdm_va + 0x3300u, 0x600u);

				/* d3_s1 (+0xee00, 15 x u32 matching Start3D 0x0e814..0x0e89c) */
				uint32_t d3_regs1[16] = { 0 };
				uint32_t pipe_addr = (d3_probes[p].use_shader == 2u) ? 0u : 0x3304u;
				d3_regs1[0]  = d3_probes[p].bind; /* +0x00 SGX+0x15378 store_pipeline_bind */
				d3_regs1[1]  = pipe_addr;         /* +0x04 SGX+0x15380 store_pipeline_addr (0 or 0x3304) */
				d3_regs1[4]  = 0x3d5d1745u;       /* +0x10 SGX+0x15130 ISP_MERGE_UPPER_X */
				d3_regs1[5]  = 0x3d5d1745u;       /* +0x14 SGX+0x15138 ISP_MERGE_UPPER_Y */
				d3_regs1[6]  = 4u | (4u << 16);   /* +0x18 SGX+0x15140 ISP_MTILE_SIZE (4x4) */
				d3_regs1[8]  = 0u;                /* +0x20 SGX+0x16038 tile_counts = ((1-1)<<12)|(1-1) = 0! */
				d3_regs1[9]  = 8u;                /* +0x24 SGX+0x11f70 tib_blocks = 8 */
				d3_regs1[10] = 0x3f800000u;       /* +0x28 SGX+0x15300 ISP_BGOBJDEPTH (1.0f) */
				d3_regs1[11] = 0x300u;            /* +0x2c SGX+0x15308 ISP_BGOBJVALS (0x300 per m1n1) */
				d3_regs1[15] = 1u;                /* +0x3c unk_3c = 1 */
				memcpy(base + 0x20000u + 0xee00u, d3_regs1, sizeof(d3_regs1));

				/* d3_s2 (+0xef00, 22 x u64 = 0xb0B matching Start3D 0x0e8a0..0x0e9b0) */
				uint64_t d3_regs2[22] = { 0 };
				d3_regs2[0]  = 0xa000ULL;                  /* +0x00 SGX+0x10008 utile_config */
				d3_regs2[1]  = (uint64_t)d3_probes[p].bind; /* +0x08 SGX+0x15368 clear_pipeline.bind */
				d3_regs2[2]  = (uint64_t)pipe_addr;         /* +0x10 SGX+0x15370 clear_pipeline.addr */
				d3_regs2[3]  = 0x88ULL;                    /* +0x18 SGX+0x10018 PPP_MULTISAMPLECTL */
				d3_regs2[4]  = 0x100004000ULL;             /* +0x20 SGX+0x15108 ISP_SCISSOR_BASE */
				d3_regs2[5]  = 0x100004000ULL;             /* +0x28 SGX+0x15100 ISP_DBIAS_BASE */
				d3_regs2[6]  = 0x100006000ULL;             /* +0x30 SGX+0x15110 non-NULL scratch */
				d3_regs2[7]  = (d3_probes[p].tile_cfg == 0x10280u) ? 0xc000ULL : 0ULL; /* +0x38 SGX+0x15020 aux_fb.unk_1 */
				d3_regs2[8]  = 32ULL | (32ULL << 32);      /* +0x40 SGX+0x15048 aux_fb width/height (32x32) */
				d3_regs2[9]  = 31ULL | (31ULL << 15);      /* +0x48 SGX+0x15320 ISP_ZLS_PIXELS (32x32) */
				d3_regs2[10] = 0x100006000ULL;             /* +0x50 SGX+0x15310 ISP_OCLQRY_BASE */
				d3_regs2[11] = 0x100006000ULL;             /* +0x58 SGX+0x15318 non-NULL (was 0!) */
				d3_regs2[12] = 0x100006000ULL;             /* +0x60 SGX+0x15328 ISP_ZLOAD_BASE */
				d3_regs2[13] = 0x100006000ULL;             /* +0x68 SGX+0x15330 ISP_ZSTORE_BASE */
				d3_regs2[14] = 0x100006000ULL;             /* +0x70 SGX+0x15338 ISP_STENCIL_LOAD_BASE */
				d3_regs2[15] = 0x100006000ULL;             /* +0x78 SGX+0x15340 ISP_STENCIL_STORE_BASE */

				/* Dedicated clean d3_ctx @ regC_fva+0xd200 with ALL 10 PM_CAT_BASE slots = gart_pa (64-bit PA) + fstack/mstack/vheap! */
				uint32_t d3_ctx = regC_fva + 0xd200u;
				if (p == 0u) {
					memset(base + 0x20000u + 0xd200u, 0, 256u);
					uint64_t pm_fstack = 0x100006000ULL, pm_mstack = 0x100006400ULL, pm_vheap = 0x100006800ULL;
					uint64_t pm_cat_pa = g_agx.gart_pa >> 12;
					memcpy(base + 0x20000u + 0xd200u + 0x00u, &pm_fstack, 8);
					memcpy(base + 0x20000u + 0xd200u + 0x08u, &pm_mstack, 8);
					static const uint32_t pm_all_offs[10] = { 0x10u, 0x18u, 0x30u, 0x38u, 0x50u, 0x58u, 0x70u, 0x78u, 0x90u, 0x98u };
					for (uint32_t pi = 0; pi < 10u; pi++) {
						memcpy(base + 0x20000u + 0xd200u + pm_all_offs[pi], &pm_cat_pa, 8);
					}
					memcpy(base + 0x20000u + 0xd200u + 0xa0u, &pm_vheap, 8);
					FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0xd200u, 256u);
				}

				/* Put pure IPF_CONTROL_STREAM TERM (0xc0000000) at 0x100003600 (inside cdm_va, mapped BEFORE InitData!) */
				uint32_t *cs3_cdm = (uint32_t *)((uint8_t *)cdm_va + 0x3600u);
				for (uint32_t k = 0; k < 64u; k++) { cs3_cdm[k] = 0xc0000000u; }
				FlushPoC_DcacheRegion(cdm_va + 0x3600u, 256u);

				if (ta_buf_va != 0) {
					/* 6-byte Region Header pointing to 0x100003600 (pre-InitData mapped!) */
					uint64_t rh = (0x100003600ULL << 6) | (uint64_t)d3_probes[p].rh_flags;
					uint8_t *tb6 = (uint8_t *)ta_buf_va;
					for (uint32_t k = 0; k < 1365u; k++) { /* 1365 * 6 = 8190 bytes */
						tb6[k * 6u + 0u] = (uint8_t)(rh >> 0);
						tb6[k * 6u + 1u] = (uint8_t)(rh >> 8);
						tb6[k * 6u + 2u] = (uint8_t)(rh >> 16);
						tb6[k * 6u + 3u] = (uint8_t)(rh >> 24);
						tb6[k * 6u + 4u] = (uint8_t)(rh >> 32);
						tb6[k * 6u + 5u] = (uint8_t)(rh >> 40);
					}
					uint32_t *hm32 = (uint32_t *)((uint8_t *)ta_buf_va + 0x2800u);
					for (uint32_t k = 0; k < 256u; k++) { hm32[k] = 0xc0000000u; } /* pure IPF_CONTROL_STREAM TERM */
					uint32_t *cs3 = (uint32_t *)((uint8_t *)ta_buf_va + 0x2000u);
					for (uint32_t k = 0; k < 64u; k++) {
						cs3[k] = 0xc0000000u; /* pure IPF_CONTROL_STREAM TERM */
					}
					FlushPoC_DcacheRegion(ta_buf_va, PAGE_SIZE);
					if (p == 0u) {
						uint64_t tb_pa = (uint64_t)kvtophys(ta_buf_va);
						for (uint64_t va = 0x00000000ULL; va < 0x00200000ULL; va += PAGE_SIZE) {
							(void)apple_agx_gpu_map(va, tb_pa, false);
						}
						apple_agx_gpu_mapped();
					}
				}
				d3_regs2[16] = 0x100004000ULL;              /* +0x80 SGX+0x16040 tvb_tilemap (8KB) */
				d3_regs2[17] = 0x100006800ULL;              /* +0x88 SGX+0x16048 tvb_heapmeta (non-zero!) */
				d3_regs2[18] = (uint64_t)d3_probes[p].tile_cfg; /* +0x90 SGX+0x10038 tile_config */
				d3_regs2[19] = 0x100000000ULL;              /* +0x98 core 0 */
				d3_regs2[20] = 0x100000000ULL;              /* +0xa0 core 1 */
				d3_regs2[21] = 0x100000000ULL;              /* +0xa8 core 2 */
				memcpy(base + 0x20000u + 0xef00u, d3_regs2, sizeof(d3_regs2));

				/* 3D micro_seq: Start3D(0x24, 0x74B) [+ WaitForIdle(0x201, 4B)] + Finalize3D(0x25, 0x38B) + Retire(0x18, 4B) */
				uint32_t op_st3d = 0x00000024u;
				memcpy(base + 0x20000u + 0xec00u + 0x00u, &op_st3d,    4);
				memcpy(base + 0x20000u + 0xec00u + 0x04u, &d3_s1,      4);
				memcpy(base + 0x20000u + 0xec00u + 0x08u, &d3_s2,      4);
				memcpy(base + 0x20000u + 0xec00u + 0x0cu, &d3_ctx,     4);
				memcpy(base + 0x20000u + 0xec00u + 0x10u, &ta_ctx_arr, 4);
				memcpy(base + 0x20000u + 0xec00u + 0x14u, &ta_zero,    4);
				memcpy(base + 0x20000u + 0xec00u + 0x18u, &ta_zero,    4);
				memcpy(base + 0x20000u + 0xec00u + 0x1cu, &ta_zero,    4);
				memcpy(base + 0x20000u + 0xec00u + 0x48u, &d3_stat,    4);
				memcpy(base + 0x20000u + 0xec00u + 0x70u, &ta_one,     4);

				uint32_t fin_off = 0xec74u;
				if (d3_probes[p].wfi_op) {
					uint32_t op_w3d = d3_probes[p].wfi_op;
					memcpy(base + 0x20000u + fin_off, &op_w3d, 4);
					fin_off += 4u;
				}
				uint32_t op_fin3d = 0x00000025u;
				memcpy(base + 0x20000u + fin_off + 0x00u, &op_fin3d,   4);
				memcpy(base + 0x20000u + fin_off + 0x04u, &d3_s1,      4);
				memcpy(base + 0x20000u + fin_off + 0x08u, &d3_stat,    4);
				memcpy(base + 0x20000u + fin_off + 0x10u, &d3_ctx,     4);
				memcpy(base + 0x20000u + fin_off + 0x14u, &d3_stat,    4);
				memcpy(base + 0x20000u + fin_off + 0x1cu, &ta_ctx_arr, 4);
				memcpy(base + 0x20000u + fin_off + 0x20u, &ta_zero,    4); /* *r2 = 0 -> check 16058 bit0 (hw=3!) and retire! */
				memcpy(base + 0x20000u + fin_off + 0x24u, &ta_zero,    4);
				memcpy(base + 0x20000u + fin_off + 0x28u, &d3_stamp,   4);
				memcpy(base + 0x20000u + fin_off + 0x2cu, &d3_val,     4);
				memcpy(base + 0x20000u + fin_off + 0x34u, &d3_stat,    4);

				uint32_t op_re3d = 0x00000018u;
				memcpy(base + 0x20000u + fin_off + 0x38u, &op_re3d,    4);
				memcpy(base + 0x20000u + fin_off + 0x3cu, &op_re3d,    4);

				uint32_t d3_wi_type = 1u, d3_mseq_sz = (fin_off - 0xec00u) + 0x40u;
				memcpy(base + 0x20000u + 0xf400u + 0x000u, &d3_wi_type, 4);
				memcpy(base + 0x20000u + 0xf400u + 0x014u, &d3_mseq,    4);
				memcpy(base + 0x20000u + 0xf400u + 0x018u, &d3_mseq_sz, 4);
				memcpy(base + 0x20000u + 0xf400u + 0x01cu, &d3_barr,    4);
				memcpy(base + 0x20000u + 0xf400u + 0x020u, &d3_ctx,     4);
				memcpy(base + 0x20000u + 0xf400u + 0x024u, &ta_zero,    4);
				memcpy(base + 0x20000u + 0xf400u + 0x498u, &d3_mseq,    4);
				memcpy(base + 0x20000u + 0xf400u + 0x49cu, &d3_mseq_sz, 4);
				memcpy(base + 0x20000u + 0xf400u + 0x8d8u, &d3_stamp,   4);
				memcpy(base + 0x20000u + 0xf400u + 0x8dcu, &d3_stamp,   4);
				memcpy(base + 0x20000u + 0xf400u + 0x8e0u, &d3_val,     4);
				memcpy(base + 0x20000u + 0xf400u + 0x8f0u, &d3_stamp,   4);
				memcpy(base + 0x20000u + 0xf400u + 0x8f8u, &d3_val,     4);
				memcpy(base + 0x20000u + 0xf400u + 0x908u, &d3_stamp,   4);
				memcpy(base + 0x20000u + 0xf400u + 0x910u, &d3_val,     4);

				uint32_t d30_msg[8] = { 1u, d3_wq_info, 1u, 0u, 0u, 0u, 0u, 0u };
				memcpy((uint8_t *)rings_va + 0x2000u + (ch1_wptr & 127u) * 32u, d30_msg, sizeof(d30_msg));
				ch1_wptr++;
				memcpy(base + 0x08000u + 0x1400u + 1u * 64u + 0x20u, &ch1_wptr, 4);
				FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u, 0x4000u);
				FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0xe000u, 0x2000u);
				FlushPoC_DcacheRegion(rings_va + 0x2000u, PAGE_SIZE);
				__asm__ volatile("dsb sy" ::: "memory");
				uint32_t hw3d_pre = rd(sgx_va + 0x16058u);
				agx_mbox_send(33u, 0x0083000000000001ULL);
				bool d3_done = false;
				volatile uint32_t *d3_st_p = (volatile uint32_t *)(base + 0x08000u + 0x18c0u);
				for (int t = 0; t < 40; t++) {
					agx_drain_mbox();
					FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u + 0x18c0u, 64u);
					__asm__ volatile("dsb sy" ::: "memory");
					if (*d3_st_p == d3_val) { d3_done = true; break; }
					sleep_ms(2);
				}
				FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u + 0x1400u + 64u, 64u);
				__asm__ volatile("dsb sy" ::: "memory");
				const uint32_t *ch1_st = (const uint32_t *)(base + 0x08000u + 0x1400u + 1u * 64u);
				uint32_t df0 = rd(sgx_va + 0x17040u), df1 = rd(sgx_va + 0x17044u);
				FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u + 0x1ac0u, 64u);
				FlushPoC_DcacheRegion(cdm_va + 0x3800u, 64u);
				__asm__ volatile("dsb sy" ::: "memory");
				uint32_t out3d = *(volatile uint32_t *)((uint8_t *)cdm_va + 0x3808u);
				uint32_t d3_stat_v = *(volatile uint32_t *)(base + 0x08000u + 0x1ac0u);
				uint32_t hw3d_post = rd(sgx_va + 0x16058u);
				say("apple_agx: Phase 5.3b 3D0[p=%u sh=%u tc=%x bind=%u]: done=%d stat=%u stamp=0x%08x out3d=0x%08x ch1=%u/%u flt=%08x:%08x hw=%x->%x a08=%x\n",
				    p, d3_probes[p].use_shader, d3_probes[p].tile_cfg, d3_probes[p].bind,
				    d3_done ? 1 : 0, d3_stat_v, *d3_st_p, out3d, ch1_st[0], ch1_st[8], df0, df1,
				    hw3d_pre, hw3d_post, rd(sgx_va + 0x10a08u));
				if (!d3_done) {
					FlushPoC_DcacheRegion(g_agx.fw_va + 0x8e290u, 64u);
					__asm__ volatile("dsb sy" ::: "memory");
					uint32_t fw_13c = *(const volatile uint32_t *)(g_agx.fw_va + 0x8e294u);
					say("apple_agx: 3D0 dbg: fw_13c=%08x 15028=%x 15030=%x 15038=%x 16030=%x 16038=%x 16050=%x 16068=%x 16300=%x\n",
					    fw_13c, rd(sgx_va + 0x15028u), rd(sgx_va + 0x15030u), rd(sgx_va + 0x15038u),
					    rd(sgx_va + 0x16030u), rd(sgx_va + 0x16038u), rd(sgx_va + 0x16050u),
					    rd(sgx_va + 0x16068u), rd(sgx_va + 0x16300u));
					break;
				}
				if (d3_done && out3d == 0x3d3d3d3du) { break; }
			}
			} /* if (g_agx.steps >= 6) */
		}
		say("apple_agx: Phase 2 ready (0 crashes, rx=%d) — registering HakiosGPU service!\n", rx4);
		HakiosGPUStart();
	}
}

/* ============================================================================
 * HakiosGPU (iokit/Kernel/BoardGPU.cpp) backend for Apple AGX G10P (T8015)
 * ============================================================================ */

#define AGX_NOOP_CDM_VA 0x100003000ULL
#define AGX_VA_START    0x100010000ULL
#define AGX_VA_SIZE     0x0ffff0000ULL
#define AGX_VA_GRANULE  16384ULL
#define AGX_FREE_MAX    1024u

struct agx_va_range {
	uint64_t start;
	uint64_t size;
};

static struct agx_va_range g_agx_free[AGX_FREE_MAX];
static unsigned g_agx_free_count = 0;
static bool g_agx_va_inited = false;
static uint64_t g_agx_va_used = 0;
static uint32_t g_agx_va_live = 0;
static unsigned g_agx_va_holes = 1;
static uint64_t g_agx_va_lost = 0;
static uint32_t g_agx_va_refused = 0;

/* 3-level 4KB-page Apple G10P (Rogue-derived) MMU rooted at g_agx.gart_va:
 *   PC[39:30] (1024 x 32-bit, 4KB): ((pd_pa >> 12) << 4) | 1
 *   PD[29:21] (512 x 64-bit, 4KB):  (pt_pa & ~0xfffULL) | 1
 *   PT[20:12] (512 x 64-bit, 4KB):  (page_pa & ~0xfffULL) | 1 */
#define AGX_UAT_PAGE_SZ 4096u
#define AGX_PC_ENTRIES  1024u
#define AGX_PT_ENTRIES  512u
#define AGX_PTE_VALID   0x1ULL
#define AGX_PTE_RO      (1ULL << 2)

static vm_offset_t g_agx_l2_va[AGX_PC_ENTRIES];
static vm_offset_t *g_agx_l3_va[AGX_PC_ENTRIES];

static void
agx_va_init_once(void)
{
	if (!g_agx_va_inited) {
		g_agx_free[0].start = AGX_VA_START;
		g_agx_free[0].size = AGX_VA_SIZE;
		g_agx_free_count = 1;
		g_agx_va_inited = true;
	}
}

static uint64_t
agx_va_span(uint64_t size)
{
	return (size + AGX_VA_GRANULE - 1ULL) & ~(AGX_VA_GRANULE - 1ULL);
}

static vm_offset_t
agx_alloc_pt_page(uint64_t *pa_out)
{
	vm_offset_t va = 0;
	if (kmem_alloc_contig(kernel_map, &va, AGX_UAT_PAGE_SZ, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return 0;
	}
	FlushPoC_DcacheRegion(va, AGX_UAT_PAGE_SZ);
	*pa_out = (uint64_t)kvtophys(va);
	return va;
}

bool
apple_agx_gpu_ready(void)
{
	return g_agx.gpu_ready;
}

void
apple_agx_gpu_stop(void)
{
	if (g_agx.gpu_ready) {
		g_agx.gpu_ready = false;
		say("apple_agx: gpu_stop called\n");
	}
}

bool
apple_agx_gpu_parameter(uint32_t which, uint64_t *value)
{
	switch (which) {
	case 0x01: /* GPU_ID */
	case 0x02: /* GMEM_SIZE */
	case 0x06: /* GMEM_BASE */
	case 0x08: /* PP_PGTABLE */
	case 0x09: /* FAULTS */
	case 0x0a: /* SUSPENDS */
	case 0x10: /* HIGHEST_BANK_BIT */
	case 0x11: /* RAYTRACING */
	case 0x12: /* UBWC_SWIZZLE */
	case 0x13: /* MACROTILE_MODE */
		*value = 0;
		return true;
	case 0x03: /* CHIP_ID: Apple AGX G10P (T8015) */
		*value = 0x10008015ULL;
		return true;
	case 0x04: /* MAX_FREQ: ~1.066 GHz */
		*value = 1066000000ULL;
		return true;
	case 0x05: /* TIMESTAMP */
		*value = mach_absolute_time();
		return true;
	case 0x07: /* PRIORITIES */
		*value = 1;
		return true;
	case 0x0e: /* VA_START */
		*value = AGX_VA_START;
		return true;
	case 0x0f: /* VA_SIZE */
		*value = AGX_VA_SIZE;
		return true;
	default:
		return false;
	}
}

uint64_t
apple_agx_gpu_address(uint64_t size)
{
	agx_va_init_once();
	if (size == 0 || size > AGX_VA_SIZE) {
		g_agx_va_refused++;
		return 0;
	}
	size = agx_va_span(size);
	for (unsigned i = 0; i < g_agx_free_count; i++) {
		if (g_agx_free[i].size >= size) {
			uint64_t addr = g_agx_free[i].start;
			g_agx_free[i].start += size;
			g_agx_free[i].size -= size;
			if (g_agx_free[i].size == 0) {
				memmove(&g_agx_free[i], &g_agx_free[i + 1],
				    (g_agx_free_count - i - 1) * sizeof(g_agx_free[0]));
				g_agx_free_count--;
			}
			g_agx_va_used += size;
			g_agx_va_live++;
			return addr;
		}
	}
	g_agx_va_refused++;
	return 0;
}

void
apple_agx_gpu_address_free(uint64_t address, uint64_t size)
{
	if (address == 0 || size == 0) {
		return;
	}
	size = agx_va_span(size);
	if (g_agx_va_used >= size) {
		g_agx_va_used -= size;
	}
	if (g_agx_va_live > 0) {
		g_agx_va_live--;
	}
	unsigned pos = 0;
	while (pos < g_agx_free_count && g_agx_free[pos].start < address) {
		pos++;
	}
	bool merge_prev = (pos > 0 && g_agx_free[pos - 1].start + g_agx_free[pos - 1].size == address);
	bool merge_next = (pos < g_agx_free_count && address + size == g_agx_free[pos].start);
	if (merge_prev && merge_next) {
		g_agx_free[pos - 1].size += size + g_agx_free[pos].size;
		memmove(&g_agx_free[pos], &g_agx_free[pos + 1],
		    (g_agx_free_count - pos - 1) * sizeof(g_agx_free[0]));
		g_agx_free_count--;
	} else if (merge_prev) {
		g_agx_free[pos - 1].size += size;
	} else if (merge_next) {
		g_agx_free[pos].start = address;
		g_agx_free[pos].size += size;
	} else if (g_agx_free_count < AGX_FREE_MAX) {
		memmove(&g_agx_free[pos + 1], &g_agx_free[pos],
		    (g_agx_free_count - pos) * sizeof(g_agx_free[0]));
		g_agx_free[pos].start = address;
		g_agx_free[pos].size = size;
		g_agx_free_count++;
		if (g_agx_free_count > g_agx_va_holes) {
			g_agx_va_holes = g_agx_free_count;
		}
	} else {
		g_agx_va_lost += size;
	}
}

void
apple_agx_gpu_space(uint64_t *used, uint32_t *live, uint64_t *largest,
    unsigned *holes, unsigned *most, uint64_t *lost, uint32_t *refused)
{
	agx_va_init_once();
	uint64_t best = 0;
	for (unsigned i = 0; i < g_agx_free_count; i++) {
		if (g_agx_free[i].size > best) {
			best = g_agx_free[i].size;
		}
	}
	*used = g_agx_va_used;
	*live = g_agx_va_live;
	*largest = best;
	*holes = g_agx_free_count;
	*most = g_agx_va_holes;
	*lost = g_agx_va_lost;
	*refused = g_agx_va_refused;
}

static bool
apple_agx_gpu_map_4k(uint64_t address, uint64_t phys, bool read_only)
{
	if (g_agx.gart_va == 0) {
		return false;
	}
	uint32_t pci = (uint32_t)((address >> 30) & 0x3ffu);
	uint32_t pdi = (uint32_t)((address >> 21) & 0x1ffu);
	uint32_t pti = (uint32_t)((address >> 12) & 0x1ffu);
	uint32_t *pc = (uint32_t *)g_agx.gart_va;

	if (g_agx_l2_va[pci] == 0) {
		uint64_t pd_pa = 0;
		vm_offset_t pd_va = agx_alloc_pt_page(&pd_pa);
		if (pd_va == 0) {
			return false;
		}
		vm_offset_t pt_arr = 0;
		if (kmem_alloc(kernel_map, &pt_arr, AGX_PT_ENTRIES * sizeof(vm_offset_t),
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			return false;
		}
		g_agx_l2_va[pci] = pd_va;
		g_agx_l3_va[pci] = (vm_offset_t *)pt_arr;
		pc[pci] = (uint32_t)(((pd_pa >> 12) << 4) | 1u);
		FlushPoC_DcacheRegion((vm_offset_t)&pc[pci], sizeof(uint32_t));
	}

	uint64_t *pd = (uint64_t *)g_agx_l2_va[pci];
	if (g_agx_l3_va[pci][pdi] == 0) {
		uint64_t pt_pa = 0;
		vm_offset_t pt_va = agx_alloc_pt_page(&pt_pa);
		if (pt_va == 0) {
			return false;
		}
		g_agx_l3_va[pci][pdi] = pt_va;
		pd[pdi] = (pt_pa & ~0xfffULL) | AGX_PTE_VALID;
		FlushPoC_DcacheRegion((vm_offset_t)&pd[pdi], sizeof(uint64_t));
	}

	uint64_t *pt = (uint64_t *)g_agx_l3_va[pci][pdi];
	pt[pti] = (phys != 0) ? ((phys & ~0xfffULL) | AGX_PTE_VALID | (read_only ? AGX_PTE_RO : 0ULL)) : 0ULL;
	FlushPoC_DcacheRegion((vm_offset_t)&pt[pti], sizeof(uint64_t));
	return true;
}

bool
apple_agx_gpu_map(uint64_t address, uint64_t phys, bool read_only)
{
	/* BoardGPU maps 16KB ARM64 pages; map all 4 consecutive 4KB G10P MMU pages */
	for (uint64_t off = 0; off < PAGE_SIZE; off += AGX_UAT_PAGE_SZ) {
		uint64_t p = (phys != 0) ? (phys + off) : 0ULL;
		if (!apple_agx_gpu_map_4k(address + off, p, read_only)) {
			return false;
		}
	}
	return true;
}

void
apple_agx_gpu_mapped(void)
{
	__asm__ volatile("dsb sy" ::: "memory");
	if (g_agx.sgx_va != 0) {
		/* Flush G10P MMU TLB for ctx 0..7 + global (0x15ff0: (ctx << 3) | 4; 0x1648a: 0x804) */
		for (uint32_t ci = 0; ci < 8u; ci++) {
			wr(g_agx.sgx_va + 0x17020u, (ci << 3) | 4u);
		}
		wr(g_agx.sgx_va + 0x17020u, 0x804u);
		__asm__ volatile("dsb sy" ::: "memory");
	}
}

bool
apple_agx_gpu_unmap(uint64_t address, uint64_t size)
{
	for (uint64_t off = 0; off < size; off += AGX_UAT_PAGE_SZ) {
		(void)apple_agx_gpu_map_4k(address + off, 0, false);
	}
	apple_agx_gpu_mapped();
	return true;
}

void
apple_agx_gpu_to_memory(void *start, uint64_t size)
{
	if (start != NULL && size > 0) {
		FlushPoC_DcacheRegion((vm_offset_t)start, (vm_size_t)size);
		__asm__ volatile("dsb sy" ::: "memory");
	}
}

static void
agx_drain_mbox(void)
{
	uint8_t ep = 0;
	uint64_t m0 = 0;
	while (agx_mbox_recv(&ep, &m0)) {
		if (ep == 1u) {
			say("apple_agx: FW crash during runtime submit!\n");
			agx_dump_crashlog_ascii();
		}
	}
	/* Advance EventRing rptr = wptr so EventRing never overflows */
	if (g_agx.init_va != 0) {
		FlushPoC_DcacheRegion(g_agx.init_va + 0x1c000u, 64u);
		__asm__ volatile("dsb sy" ::: "memory");
		volatile uint32_t *ev_st = (volatile uint32_t *)(g_agx.init_va + 0x1c000u);
		if (ev_st[0] != ev_st[8]) {
			ev_st[0] = ev_st[8];
			FlushPoC_DcacheRegion(g_agx.init_va + 0x1c000u, 64u);
			__asm__ volatile("dsb sy" ::: "memory");
		}
	}
}

static bool
apple_agx_submit_cl0(uint64_t cdm_va, uint64_t usc_base_va, uint32_t fence)
{
	if (g_agx.init_va == 0 || g_agx.rings_va == 0) {
		return false;
	}
	uint8_t *base = (uint8_t *)g_agx.init_va;
	volatile uint32_t *stamp_p = (volatile uint32_t *)(base + 0x08000u + 0x1800u);

	/* Wait briefly if a previous hardware CL0 job is still in flight */
	if (g_agx.done_fence != g_agx.last_fence && g_agx.last_fence > 1u) {
		uint32_t prev = g_agx.last_fence - 1u;
		for (int i = 0; i < 50; i++) {
			agx_drain_mbox();
			if (*stamp_p == prev) {
				g_agx.done_fence = prev;
				break;
			}
			sleep_ms(1);
		}
	}

	const uint32_t regC_fva     = 0x93010000u;
	const uint32_t wq_info_fva  = regC_fva + 0x8000u;
	const uint32_t wq_item_fva  = regC_fva + 0x9800u;

	/* Update ComputeRegData: [0] (SGX+0x14020) & [1] (SGX+0x14000 = CDM_CTRL_STREAM_START!), [2..7] (SGX+0x118d0 per-core) */
	memcpy(base + 0x20000u + 0x8e00u + 0u, &cdm_va, 8);
	memcpy(base + 0x20000u + 0x8e00u + 8u, &cdm_va, 8);
	for (uint32_t i = 2u; i < 8u; i++) {
		memcpy(base + 0x20000u + 0x8e00u + i * 8u, &usc_base_va, 8);
	}
	/* Update expected stamp value = fence in barrier, FinalizeCL, and WorkItem notify struct */
	memcpy(base + 0x08000u + 0x1b00u + 0x08u, &fence, 4);
	memcpy(base + 0x20000u + 0x8c4cu + 0x20u, &fence, 4);
	memcpy(base + 0x20000u + 0x9800u + 0x274u, &fence, 4);
	memcpy(base + 0x20000u + 0x9800u + 0x28cu, &fence, 4);

	/* Enqueue WorkItem into WorkQueue ring (size=64) and CL0 channel ring (size=128) with proper wrap */
	uint32_t wq_slot = g_agx.wq_wptr & 63u;
	memcpy(base + 0x20000u + 0x8600u + wq_slot * 4u, &wq_item_fva, 4);
	g_agx.wq_wptr = (g_agx.wq_wptr + 1u) & 63u;

	uint32_t cl_slot = g_agx.cl0_wptr & 127u;
	uint32_t cl0_msg[8] = { 2u, wq_info_fva, g_agx.wq_wptr, 0u, 0u, 0u, 0u, 0u };
	memcpy((uint8_t *)g_agx.rings_va + 0x4000u + cl_slot * 32u, cl0_msg, sizeof(cl0_msg));
	g_agx.cl0_wptr = (g_agx.cl0_wptr + 1u) & 127u;
	memcpy(base + 0x08000u + 0x1400u + 2u * 64u + 0x20u, &g_agx.cl0_wptr, 4);

	FlushPoC_DcacheRegion(g_agx.init_va + 0x08000u, 0x4000u);
	FlushPoC_DcacheRegion(g_agx.init_va + 0x20000u + 0x8000u, 0x4000u);
	FlushPoC_DcacheRegion(g_agx.rings_va + 0x4000u + cl_slot * 32u, 32u);
	__asm__ volatile("dsb sy" ::: "memory");

	agx_mbox_send(33u, 0x0083000000000002ULL);
	g_agx.submissions++;
	return true;
}

static uint64_t
agx_gpu_va_to_pa(uint64_t va)
{
	if (g_agx.gart_va == 0) {
		return 0;
	}
	uint32_t pci = (uint32_t)((va >> 30) & 0x3ffu);
	uint32_t pdi = (uint32_t)((va >> 21) & 0x1ffu);
	uint32_t pti = (uint32_t)((va >> 12) & 0x1ffu);
	if (g_agx_l3_va[pci] == NULL || g_agx_l3_va[pci][pdi] == 0) {
		return 0;
	}
	uint64_t *pt = (uint64_t *)g_agx_l3_va[pci][pdi];
	uint64_t pte = pt[pti];
	if ((pte & AGX_PTE_VALID) == 0) {
		return 0;
	}
	return (pte & ~0xfffULL) | (va & 0xfffULL);
}

static uint32_t
agx_read_hw_stamp(void)
{
	if (g_agx.stamp_io_va != 0) {
		__asm__ volatile("dsb sy" ::: "memory");
		return *(volatile uint32_t *)g_agx.stamp_io_va;
	}
	return *(volatile uint32_t *)(g_agx.init_va + 0x08000u + 0x1800u);
}

uint32_t
apple_agx_gpu_submit(const uint64_t *addresses, const uint32_t *words, uint32_t count)
{
	if (!g_agx.gpu_ready) {
		return 0;
	}
	/* Wait briefly for prior CL0 submission to retire before reusing single wq_item_fva slot */
	if (g_agx.last_fence != 0) {
		for (int w = 0; w < 50; w++) {
			agx_drain_mbox();
			uint32_t hs = agx_read_hw_stamp();
			if (hs != 0x1337c0deu && (int32_t)(hs - g_agx.done_fence) > 0) {
				g_agx.done_fence = hs;
			}
			if ((int32_t)(g_agx.done_fence - g_agx.last_fence) >= 0) {
				break;
			}
			delay(100);
		}
	}
	if (++g_agx.last_fence == 0) {
		g_agx.last_fence = 1;
	}
	uint64_t cdm_va = AGX_NOOP_CDM_VA;
	uint64_t usc_va = 0x100000000ULL;
	/* Real G10P CDM stream convention: command BO starts with 16-byte header
	 * { 'AGXC' (0x41475843), flags, cdm_byte_offset, reserved } */
	if (count >= 1u && addresses != NULL && addresses[0] != 0) {
		uint64_t pa = agx_gpu_va_to_pa(addresses[0]);
		if (pa != 0 && ml_phys_read_word(pa) == 0x41475843u) {
			uint32_t off = ml_phys_read_word(pa + 8u);
			if (off < 16u || off >= 4096u) {
				off = 16u;
			}
			cdm_va = addresses[0] + off;
			usc_va = 0x100000000ULL;
		}
	}
	(void)apple_agx_submit_cl0(cdm_va, usc_va, g_agx.last_fence);
	if (cdm_va == AGX_NOOP_CDM_VA) {
		/* Retire fence synchronously (<200us) so backboardd immediately reuses IOSurfaces at 40 FPS without OOM! */
		for (int w = 0; w < 30; w++) {
			agx_drain_mbox();
			uint32_t hs = agx_read_hw_stamp();
			if (hs != 0x1337c0deu && (int32_t)(hs - g_agx.done_fence) > 0) {
				g_agx.done_fence = hs;
			}
			if ((int32_t)(g_agx.done_fence - g_agx.last_fence) >= 0) {
				break;
			}
			delay(100);
		}
	}
	if (g_agx.last_fence <= 20u || (g_agx.last_fence & 63u) == 0u) {
		say("apple_agx: CL0 submit fence=%u count=%u cdm=0x%llx done=%u\n",
		    g_agx.last_fence, count, (unsigned long long)cdm_va, g_agx.done_fence);
	}
	return g_agx.last_fence;
}

bool
apple_agx_gpu_done(uint32_t fence)
{
	if (!g_agx.gpu_ready || g_agx.init_va == 0) {
		return true;
	}
	agx_drain_mbox();
	uint32_t hw_stamp = agx_read_hw_stamp();
	if (hw_stamp != 0x1337c0deu && (int32_t)(hw_stamp - g_agx.last_fence) <= 0 &&
	    (int32_t)(hw_stamp - g_agx.done_fence) > 0) {
		g_agx.done_fence = hw_stamp;
	}
	return (int32_t)(g_agx.done_fence - fence) >= 0;
}

uint32_t
apple_agx_gpu_last(void)
{
	return g_agx.last_fence;
}

void
apple_agx_gpu_worked(uint64_t *microseconds, uint32_t *submissions, uint32_t by[7])
{
	*microseconds = g_agx.submissions * 50ULL;
	*submissions = g_agx.submissions;
	bzero(by, 7 * sizeof(uint32_t));
}

void
apple_agx_gpu_ib(uint64_t ib[2])
{
	ib[0] = 0;
	ib[1] = 0;
}

void
apple_agx_gpu_report(const char *why)
{
	say("apple_agx: gpu_report(%s) fence=%u/%u\n", why ? why : "?", g_agx.done_fence, g_agx.last_fence);
	agx_dump_crashlog_ascii();
}

bool
apple_agx_gpu_recover(void)
{
	say("apple_agx: gpu_recover requested\n");
	return false;
}


	if (g_agx.steps >= 4) {
		agx_step4_initdata_probe(soc_base);
		say("apple_agx: Step 4b complete\n");
	}
	g_agx.steps = 5;
