/* config.h -- build-time settings of the port. MIT. */
#ifndef BP_CONFIG_H
#define BP_CONFIG_H

#ifndef DEBUG_LOG
#define DEBUG_LOG 1                    /* debug.log; make RELEASE=1 turns it off */
#endif
#define CRASH_DUMP       1
#define DEBUG_JNI_TRACE  0
#define TRACE_IO         0
#define TRACE_MMAP       0

#define BP_LIB_MAIN   "libmain.so"
#define BP_LIB_UNITY  "libunity.so"
#define BP_LIB_IL2CPP "libil2cpp.so"
#define BP_ASSET_DIR  "assets"

#define GAME_HOME "sdmc:/switch/peak-nx"
#define LOG_NAME  "sdmc:/switch/peak-nx/debug.log"
#define CS_PACKAGE      "peaknx.game"
#define CS_VERSION_NAME "3.2.0--logFile"   /* exactly PEAK's Application.version */
#define CS_VERSION_CODE 1
#define CS_APP_GUID     ""

extern int bp_res_w, bp_res_h;
#define BP_RENDER_W bp_res_w
#define BP_RENDER_H bp_res_h
extern int screen_width, screen_height;

#define BP_NET_ENABLE              1
#define BP_NET_SOCKETPAIR_LOOPBACK 0
#define BP_NET_REACH_CACHE_MS      1000
#define BP_NET_BLOCK_ADS           0
#define BP_NET_TRACE               0
#define BP_NET_CONNECT_TIMEOUT_MS  0

extern int bp_mmap_arena_mb;
#define MMAP_ARENA_ALIGN ((size_t)256 * 1024 * 1024)
#ifndef LOAD_ADDRESS
#define LOAD_ADDRESS 0xC0000000
#endif
/* kept out of the heap for the system services the driver and libnx open */
#define GFX_RESERVE_MB 192u

#define BP_AUDIO_DEVICE_RATE       48000
#define BP_AUDIO_FRAMES_PER_BUFFER 64
#define BP_AUDIO_CALLBACK_FRAMES   1024
#define BP_AUDIO_PERIOD_FRAMES     256
#define BP_AUDIO_UPFRONT_BUFFERS   4

#define BP_JNI_LEDGER     1
#define BP_JNI_QUARANTINE 512
#define BP_JNI_SDK_NULL   1
#endif
