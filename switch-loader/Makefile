# peak-nx loader: runs PEAK's own code (IL2CPP, arm64) on Unity's Android engine
# under Horizon OS. Derived from SonicDreamTeam-NX (MIT, see LICENSE).
#
#   make NVK_SDK=... PORTROOT=...      debug build (debug.log)
#   make RELEASE=1                     no log
#
# NVK_SDK   the Mesa Horizon SDK (libvulkan.a), see docs/true-recompilation.md
# PORTROOT  a portlibs folder with SDL2, zlib, expat, zstd, opus
ifeq ($(strip $(DEVKITPRO)),)
export DEVKITPRO := /opt/devkitpro
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

SCRATCH     ?= $(TOPDIR)/../scratch/recomp/nvk
NVK_SDK     ?= $(SCRATCH)/sdk/opt/devkitpro/portlibs/switch
PORTROOT    ?= $(SCRATCH)/portroot/opt/devkitpro/portlibs/switch
TARGET      := peak-nx-recomp
APP_TITLE   := PEAK Recompiled
APP_AUTHOR  := peak-nx
APP_VERSION := 0.1.0
BUILD       := build
export NVK_SDK PORTROOT APP_TITLE APP_AUTHOR APP_VERSION TARGET

ARCH    := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
DEFS    := -D__SWITCH__ -DVK_USE_PLATFORM_VI_NN -DCRASH_LOG_PRINTF=crashPrintf -DLOAD_ADDRESS=0xC0000000 $(if $(RELEASE),-DDEBUG_LOG=0)
CFLAGS   = -g -Wall -O2 -ffunction-sections $(ARCH) $(DEFS) $(DEFINES) $(INCLUDE) \
           -Werror=implicit-function-declaration -Werror=implicit-int -Werror=int-conversion -Werror=incompatible-pointer-types
CXXFLAGS = -g -Wall -O2 $(ARCH) $(DEFS) $(INCLUDE) -fno-rtti -fno-exceptions
ASFLAGS := -g $(ARCH)
LDFLAGS  = -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map) \
           -Wl,--wrap,malloc -Wl,--wrap,calloc -Wl,--wrap,realloc -Wl,--wrap,memalign -Wl,--wrap,free \
           -Wl,--wrap,_malloc_r -Wl,--wrap,_memalign_r -Wl,--wrap,_realloc_r -Wl,--wrap,_free_r \
           -Wl,--wrap,nvMapCreate -Wl,--wrap,nvMapClose -Wl,--wrap,__malloc_lock -Wl,--wrap,__malloc_unlock \
           -Wl,--wrap,nouveau_horizon_log -Wl,--wrap,nouveau_horizon_channel_submit \
           -Wl,--wrap,nouveau_horizon_va_create -Wl,--wrap,nouveau_horizon_va_put \
           -Wl,--wrap,os_get_available_system_memory -Wl,--allow-multiple-definition -Wl,--no-relax
# the SDK archive's index leaves out its Rust members: an indexed copy is linked
LIBS    := -lSDL2 -lopus -Wl,--start-group nvk/libvulkan.a $(NVK_SDK)/lib/libmesa_util.a $(NVK_SDK)/lib/libmesa_util_c11.a \
           $(NVK_SDK)/lib/libmesa_util_simd.a $(NVK_SDK)/lib/libblake3.a $(NVK_SDK)/lib/libxmlconfig.a \
           -lexpat -lzstd -lz -lnx -lm -lstdc++ -Wl,--end-group

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(CURDIR)/source $(CURDIR)/third_party/meshoptimizer
export DEPSDIR  := $(CURDIR)/$(BUILD)
export LD       := $(CXX)
export OFILES   := $(patsubst %.c,%.o,$(notdir $(wildcard source/*.c))) $(patsubst %.s,%.o,$(notdir $(wildcard source/*.s))) \
                   $(patsubst %.cpp,%.o,$(notdir $(wildcard source/*.cpp third_party/meshoptimizer/*.cpp)))
export INCLUDE  := -I$(CURDIR)/source -I$(NVK_SDK)/include -I$(PORTROOT)/include -I$(PORTROOT)/include/SDL2 -I$(LIBNX)/include
export LIBPATHS := -L$(PORTROOT)/lib -L$(LIBNX)/lib
.PHONY: all clean
all:
	@mkdir -p $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
clean:
	@rm -rf $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf
else
NROFLAGS := --nacp=$(OUTPUT).nacp --icon=$(TOPDIR)/icon.jpg
all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp
$(OUTPUT).elf: $(OFILES) nvk/libvulkan.a
# after a compiler update every object is made again: island10's loader was a mix of two versions
$(OFILES): compiler.txt
compiler.txt: FORCE
	@$(CC) --version | head -1 | cmp -s - $@ || $(CC) --version | head -1 > $@
FORCE:
nvk/libvulkan.a: $(NVK_SDK)/lib/libvulkan.a
	@mkdir -p nvk && cp $< $@ && $(AR:ar=ranlib) $@
-include $(OFILES:.o=.d)
endif
