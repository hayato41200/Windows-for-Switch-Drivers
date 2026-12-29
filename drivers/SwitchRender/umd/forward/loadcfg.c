/* swrumd.dll itself: an ARM64X image whose two export tables forward to swrumd_a64.dll and swrumd_x64.dll.
 * The linker puts the relocations that turn the ARM64 view into the x64 view where this structure points. */
#include <windows.h>
#ifdef __arm64ec__
extern const char __chpe_metadata[];
#define CHPE (ULONGLONG)__chpe_metadata
#else
#define CHPE 0
#endif
const IMAGE_LOAD_CONFIG_DIRECTORY64 _load_config_used = { .Size = sizeof(IMAGE_LOAD_CONFIG_DIRECTORY64), .CHPEMetadataPointer = CHPE };

/* Never called, but needed: Windows 11 23H2 refuses the image (0xC000007B) when neither half has any
 * code (desk-0717/0718). */
BOOL WINAPI swrumd_unused(HINSTANCE i, DWORD r, LPVOID p) { (void)i; (void)r; (void)p; return TRUE; }
