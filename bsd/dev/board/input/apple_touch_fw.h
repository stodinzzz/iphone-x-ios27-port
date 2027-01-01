/*
 * Packed HBPP firmware table for Apple D221 (iPhone X, C1R1FC0,*), built from Firmware/D221_Multitouch.im4p
 * by repo/tools/extract_d221_touch_fw.py and loaded from /hakios/fw/d221_touch.bin via hakios_image_file().
 */
#ifndef _HAKIOS_APPLE_TOUCH_FW_H
#define _HAKIOS_APPLE_TOUCH_FW_H

#include <stdint.h>

#define APPLE_TOUCH_FW_MAGIC    0x31323244u     /* "D221" little-endian */
#define APPLE_TOUCH_FW_VERSION  1u

enum {
	APPLE_TOUCH_OP_BINARY   = 1,    /* write Payload to addr (arg1 = blob off, arg2 = len) */
	APPLE_TOUCH_OP_RMW      = 2,    /* addr: mask = arg1, value = arg2, flags = skip_check */
	APPLE_TOUCH_OP_POLL     = 3,    /* addr: mask = arg1, value = arg2, extra = timeout_ms */
	APPLE_TOUCH_OP_PROPERTY = 4,    /* DT property name at blob+arg2 written to addr (max_size = arg1) */
};

struct apple_touch_fw_hdr {
	uint32_t magic;
	uint32_t version;
	uint32_t nprofiles;
	uint32_t blob_off;
};

struct apple_touch_fw_profile {
	char     name[24];
	uint32_t first_op;
	uint32_t num_ops;
};

struct apple_touch_fw_op {
	uint8_t  op;
	uint8_t  flags;
	uint16_t reserved;
	uint32_t addr;
	uint32_t arg1;
	uint32_t arg2;
	uint32_t extra;
};

#endif /* _HAKIOS_APPLE_TOUCH_FW_H */
