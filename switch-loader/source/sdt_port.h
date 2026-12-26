/* sdt_port.h -- what is specific to this port (the sdt_ prefix is inherited
 * from SonicDreamTeam-NX, so fixes can be compared between the trees).
 *
 *   sdt_shim.c     missing libc/NDK imports, AAudio, thread names, env.txt
 *   sdt_vulkan.c   "libvulkan.so": the statically linked NVK driver
 *   peak_gc.c      stopping threads for the garbage collector
 *   bp_config.c    config.txt
 * MIT. */
#ifndef SDT_PORT_H
#define SDT_PORT_H

#include <stddef.h>
#include <stdint.h>

/* layout on the SD card, under the game root */
#define SDT_APK_NAME   "base.apk"      /* stored zip with assets/bin/Data; made by tools/recomp/make_sd.py */
#define SDT_LIB_DIR    "lib"
#define SDT_FILES_DIR  "files"         /* persistentDataPath: saves, StreamingAssets/maps */

void  sdt_env_init(void);
const char *sdt_apk_path(void);
const char *sdt_files_path(void);
long  sdt_syscall(long number, long a, long b, long c, long d, long e, long f, int *handled);
void  sdt_main_thread_is_this(void);
int   sdt_prctl(int option, unsigned long a2, unsigned long a3, unsigned long a4, unsigned long a5);

typedef struct { const char *name; void *fn; } SdtVkEntry;
extern const SdtVkEntry sdt_vk_table[];
extern const size_t     sdt_vk_table_n;
void *sdt_vk_dlsym(const char *name);  /* NULL when not a Vulkan entry point */

#endif
