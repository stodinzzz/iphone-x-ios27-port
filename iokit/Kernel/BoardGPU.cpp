#define GPU_KEPT_BYTES          (32ull << 20)
			uint32_t um_b = 0, um_s = 0;
			while (IOMemoryMap * um = removeMappingForDescriptor(b->memory)) {
				um->unmap();
				um->release();
				um_b++;
			}
			if (b->surface != NULL && b->surface->memory != NULL) {
				while (IOMemoryMap * um = removeMappingForDescriptor(b->surface->memory)) {
					um->unmap();
					um->release();
					um_s++;
				}
				static uint32_t umLogged;
				if (b->size >= (4ull << 20) && umLogged++ < 5) {
					IOLog("BoardGPU: freeBuffer sid=%u um_b=%u um_s=%u b_rc=%d s_rc=%d\n",
					    b->surface->sid, um_b, um_s, b->memory->getRetainCount(),
					    b->surface->memory->getRetainCount());
				}
			}
			while (IOMemoryMap * um = removeMappingForDescriptor(left->memory)) {
				um->unmap();
				um->release();
			}
			if (left->surface != NULL && left->surface->memory != NULL) {
				while (IOMemoryMap * um = removeMappingForDescriptor(left->surface->memory)) {
					um->unmap();
					um->release();
				}
			}
