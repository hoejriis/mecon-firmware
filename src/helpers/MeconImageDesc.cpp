// The self-described image's descriptor (src/helpers/updates/UpdLoader.h, IMG_DESC_OFF): {"MIMG", length} in the first
// bytes after the framework's 512-byte vector table. The linker scripts in boards/ put this section straight after
// .isr_vector and fail the link if it lands anywhere but image start + 0x200. The length is left erased here; the
// post-build step bin/mecon_image.py writes it and appends the trailer, so every released image describes itself.
#ifdef NRF52_PLATFORM
#include <stdint.h>

extern "C" {
// extern: a const object has internal linkage in C++, and the linker script names this symbol.
extern const uint32_t mecon_img_desc[2];
__attribute__((used, section(".mecon_img_desc"), aligned(4)))
const uint32_t mecon_img_desc[2] = {0x474D494Du /* "MIMG" */, 0xFFFFFFFFu /* length: written after the link */};
}
#endif
