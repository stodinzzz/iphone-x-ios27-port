int hakios_apple_pmgr_enable_id(uint16_t id);
void hakios_apple_pmgr_dump_matching(void);

int
hakios_apple_pmgr_enable_id(uint16_t id)
{
	return apple_pmgr_enable_id(id, 0);
}

void
hakios_apple_pmgr_dump_matching(void)
{
	for (uint32_t i = 0; i < apple_pmgr_dev_count; i++) {
		const struct apple_pmgr_device *dev = &apple_pmgr_devs[i];
		char n[17];
		memcpy(n, dev->name, 16);
		n[16] = '\0';
		if (strnstr(n, "SMC", 16) || strnstr(n, "I2C", 16) ||
		    strnstr(n, "SPMI", 16) || strnstr(n, "PMU", 16) ||
		    strnstr(n, "GPIO", 16)) {
			uint64_t pa = 0;
			vm_offset_t va = apple_pmgr_dev_va(dev, &pa);
			uint32_t val = (va != 0) ? *(volatile uint32_t *)va : 0xdeadbeefu;
			char line[128];
			snprintf(line, sizeof(line), "apple_smc: PMGR id=0x%04x name=%s pa=0x%llx val=0x%08x\n",
			    (unsigned)apple_pmgr_dev_id(dev), n, (unsigned long long)pa, val);
			loader_log_line(line);
		}
	}
}

void hakios_apple_pmgr_dump_gfx(void);

void
hakios_apple_pmgr_dump_gfx(void)
{
	for (uint32_t i = 0; i < apple_pmgr_dev_count; i++) {
		const struct apple_pmgr_device *dev = &apple_pmgr_devs[i];
		char n[17];
		memcpy(n, dev->name, 16);
		n[16] = '\0';
		if (strnstr(n, "GFX", 16) || strnstr(n, "SGX", 16) ||
		    strnstr(n, "GPU", 16) || strnstr(n, "PMP", 16)) {
			uint64_t pa = 0;
			vm_offset_t va = apple_pmgr_dev_va(dev, &pa);
			uint32_t val = (va != 0) ? *(volatile uint32_t *)va : 0xdeadbeefu;
			char line[144];
			snprintf(line, sizeof(line),
			    "apple_agx: PMGR id=0x%04x name=%s pa=0x%llx val=0x%08x\n",
			    (unsigned)apple_pmgr_dev_id(dev), n,
			    (unsigned long long)pa, val);
			loader_log_line(line);
		}
	}
}

void hakios_apple_pmgr_dump_ans(void);

void
hakios_apple_pmgr_dump_ans(void)
{
	for (uint32_t i = 0; i < apple_pmgr_dev_count; i++) {
		const struct apple_pmgr_device *dev = &apple_pmgr_devs[i];
		char n[17];
		memcpy(n, dev->name, 16);
		n[16] = '\0';
		if (strnstr(n, "ANS", 16) || strnstr(n, "NVM", 16) ||
		    strnstr(n, "SART", 16) || strnstr(n, "NAND", 16) ||
		    strnstr(n, "DART", 16)) {
			uint64_t pa = 0;
			vm_offset_t va = apple_pmgr_dev_va(dev, &pa);
			uint32_t val = (va != 0) ? *(volatile uint32_t *)va : 0xdeadbeefu;
			char line[144];
			snprintf(line, sizeof(line),
			    "apple_nvme: PMGR id=0x%04x name=%s pa=0x%llx val=0x%08x\n",
			    (unsigned)apple_pmgr_dev_id(dev), n,
			    (unsigned long long)pa, val);
			loader_log_line(line);
		}
	}
}

