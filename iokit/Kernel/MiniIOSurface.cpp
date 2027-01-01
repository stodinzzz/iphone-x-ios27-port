		static uint32_t notKeptLogged;
		if (notKeptLogged++ < 5) {
			IOLog("MiniIOSurface: surfaceMemoryBack retain=%d cap=%lu\n",
			    memory->getRetainCount(), (unsigned long)memory->getCapacity());
		}
	if (format == '&w3r' || format == '&w4a' || format == 'w40a') {
	if (lossless && alloc > needed) {
		/* Lossless '&w4a' asks for 23MB (8B/px), but we store plain 4B/px BGRA (11MB) — avoid 2x wired RAM OOM! */
		alloc = (uint32_t) needed;
	}
