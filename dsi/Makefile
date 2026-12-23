# OoT DSi build: the game (game/, the 3DS port fork) + the DS renderer (renderer/) + DSi platform code (dsi/src).
# Needs: devkitARM + libnds, game/ set up (make setup + N64 build), tools/mkvrom.py for the asset image.
#   make -C dsi            -> dsi/oot.nds
ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif
include $(DEVKITARM)/ds_rules

ROOT    := $(abspath ..)
GAME    := $(ROOT)/game
REND    := $(ROOT)/renderer
BUILD   := $(ROOT)/dsi/build
VERSION := ntsc-1.0
N64_ELF := $(GAME)/build/$(VERSION)/oot-$(VERSION).elf
TARGET  := $(ROOT)/dsi/oot

ARCH    := -march=armv5te -mtune=arm946e-s -mthumb
GCC_INC := $(shell $(DEVKITARM)/bin/arm-none-eabi-gcc $(ARCH) -print-file-name=include)
LIBNDS  ?= $(DEVKITPRO)/libnds

# ---- game world: decomp C, freestanding (flags of game/Makefile.3ds + __DSI__) ----
GAME_DEFS := -D__3DS__ -D__DSI__ -DCOMPILER_GCC -DNON_MATCHING -DAVOID_UB \
             -DPLATFORM_N64=1 -DPLATFORM_GC=0 -DPLATFORM_IQUE=0 \
             -DOOT_VERSION=NTSC_1_0 -DOOT_REVISION=0 -DOOT_REGION=REGION_US \
             -DLIBULTRA_VERSION=LIBULTRA_VERSION_I -DLIBULTRA_PATCH=1 \
             -DDEBUG_FEATURES=0 -DNDEBUG -DF3DEX_GBI_2 -D_LANGUAGE_C \
             -DMML_VERSION=MML_VERSION_OOT -D_MIPS_SZINT=32 -D_MIPS_SZLONG=32 -D_MIPS_SZPTR=32
GAME_INC  := -nostdinc -isystem $(GCC_INC) -I$(GAME)/port/include -I$(GAME)/port/src -I$(GAME)/port/src/gfx \
             -I$(GAME)/port/src/gfx/PR -I$(GAME)/include -I$(GAME)/include/libc -I$(GAME)/include/audio \
             -I$(GAME)/src -I$(GAME)/build/$(VERSION) -I$(GAME) -I$(GAME)/extracted/$(VERSION)
GAME_CFLAGS := $(ARCH) -std=gnu90 -O2 -fno-strict-aliasing -funsigned-char -fno-toplevel-reorder \
               -Wno-implicit-function-declaration -Wno-builtin-declaration-mismatch -Wno-multichar \
               -ffunction-sections -fdata-sections $(GAME_DEFS) $(GAME_INC) $(GAME_EXTRA)
# The audio tables are a header followed by its entries (NO_REORDER, read as one array): with -fdata-sections the
# linker placed them apart and the game read neighbouring data as soundfont sizes (no music or sound effects).
$(BUILD)/game/src/audio/tables/%.o: GAME_CFLAGS += -fno-data-sections
# The audio microcode (mixer: ADPCM, filters, resampling, envelopes) runs on the ARM9 every audio update: ARM
# mode, where 32x32->64 multiplies are single instructions (Thumb calls a helper for each).
$(BUILD)/game/port/src/audio_microcode.o: GAME_CFLAGS += -marm -O3
# GAME_EXTRA: test hooks of the 3DS fork, e.g. GAME_EXTRA=-DPORT_DEBUG_BOOT (straight into gameplay);
# rebuild the touched file after changing it (rm dsi/build/game/src/overlays/gamestates/ovl_opening/*)

# ---- platform world: libnds + the renderer ----
NDS_CFLAGS := $(ARCH) -std=gnu11 -O2 -Wall -ffunction-sections -fdata-sections -DARM9 -D__NDS__ -D__DSI__ \
              -D_LANGUAGE_C -DF3DEX_GBI_2 -Wno-missing-braces -I$(LIBNDS)/include -I$(DEVKITPRO)/calico/include \
              -I$(REND)/include -I$(REND)/src -I$(ROOT)/dsi/src -I$(GAME)/include
# NDS_EXTRA: renderer/platform debug defines, e.g. NDS_EXTRA=-DRSP_TP_LOG=20
NDS_CFLAGS += $(NDS_EXTRA)
# GEO_CACHE=1 (default): static room geometry kept as GE commands and sent again by DMA (renderer/src/geo_cache.c);
# GEO_CACHE=0 turns it off
GEO_CACHE ?= 1
ifeq ($(GEO_CACHE),1)
NDS_CFLAGS  += -DGEO_CACHE
$(BUILD)/glue/dsi/src/game/dsi_gfx.o: GAME_CFLAGS += -DGEO_CACHE
endif
# AUDIO_HW=1: the game's notes play on the DS's 16 sound channels (dsi/src/game/dsi_audio_hw.c, dsi/arm7/audio_hw.c)
# from samples converted at build time (tools/mksnd.py), without the N64's reverb and filters; AUDIO_HW=0: the
# software mixer on the ARM9, with them (7 to 16 ms per frame more)
AUDIO_HW ?= 1
ifeq ($(AUDIO_HW),1)
GAME_CFLAGS += -DAUDIO_HW
NDS_CFLAGS  += -DAUDIO_HW
endif
# SKY_DIRECT=1 (default): the sky cube goes to the GE through one scaled matrix instead of CPU-clipped layers
SKY_DIRECT ?= 1
ifeq ($(SKY_DIRECT),1)
NDS_CFLAGS  += -DSKY_DIRECT
endif
# BAKE_GREY=1 (default): combiner bakes of I and IA textures run the combiner once per value, not per texel
BAKE_GREY ?= 1
ifeq ($(BAKE_GREY),1)
NDS_CFLAGS  += -DBAKE_GREY
endif
# FADE_BANDS=1 (default): translucent triangles whose vertices differ in alpha are cut into bands of one alpha
FADE_BANDS ?= 1
ifeq ($(FADE_BANDS),1)
NDS_CFLAGS  += -DFADE_BANDS
endif
# DECAL_DIRECT=1 (default): decals drawn through one scaled matrix instead of CPU clip coordinates per triangle
DECAL_DIRECT ?= 1
ifeq ($(DECAL_DIRECT),1)
NDS_CFLAGS  += -DDECAL_DIRECT
endif
# OBJ_CACHE=1 (default, needs GEO_CACHE): actors' display lists kept as GE commands too, lit by the GE's lights
# (renderer/src/obj_cache.c); OBJ_CACHE=0 turns it off. NDS_EXTRA=-DOBJ_NO_GE_LIGHT: their colors made by the CPU
OBJ_CACHE ?= $(GEO_CACHE)
# OBJ_ROOM=1 (default): rooms use these blocks as well, instead of geo_cache.c's own
OBJ_ROOM ?= 1
ifeq ($(OBJ_CACHE),1)
NDS_CFLAGS  += -DOBJ_CACHE
ifeq ($(OBJ_ROOM),1)
NDS_CFLAGS  += -DOBJ_ROOM
endif
$(BUILD)/glue/dsi/src/game/dsi_gfx.o: GAME_CFLAGS += -DOBJ_CACHE
endif
# DSI_KEYS: scripted input for unattended tests, "at:keys:len;..." in VBlanks since boot, "@at:keys:len;..." in game
# frames (keys: A B S=start Z R X Y E=select U D L G=right)
ifneq ($(DSI_KEYS),)
NDS_CFLAGS += -DDSI_AUTOKEYS='"$(DSI_KEYS)"'
endif

GAME_EXCLUDE := \
  src/boot/build.c src/code/fault_gc_drawer.c \
  src/boot/z_std_dma.c src/libu64/runtime.c src/libc64/malloc.c \
  src/code/z_kaleido_manager.c src/code/sched.c src/libu64/loadfragment2_n64.c \
  src/boot/assert.c src/libc64/sleep.c src/code/sys_cfb.c src/boot/driverominit.c \
  src/code/z_nulltask.c \
  %_gc.c %_ique.c %_gc_%.c %_ique_%.c %_mq.c
# Bottom screen: the touch panel (dsi/src/dsi_panel.c) by default; the debug log console with DSI_CONSOLE=1, or when
# a debug flag that logs to the screen is given (DSI_QUIET, DSI_MISS_DUMP, DSI_RECT_DUMP, RSP_TP_LOG, RSP_TRI_LOG)
DSI_CONSOLE ?= $(if $(filter -DDSI_QUIET% -DDSI_MISS_DUMP% -DDSI_RECT_DUMP% -DRSP_TP_LOG% -DRSP_TRI_LOG% \
                 -DDSI_DEBUG_CONSOLE%,$(GAME_EXTRA) $(NDS_EXTRA)),1)
ifneq ($(DSI_CONSOLE),)
GAME_CFLAGS += -DDSI_DEBUG_CONSOLE
NDS_CFLAGS  += -DDSI_DEBUG_CONSOLE
endif

GAME_DECOMP := $(filter-out $(GAME_EXCLUDE), \
    $(patsubst $(GAME)/%,%,$(shell find $(GAME)/src/code $(GAME)/src/audio $(GAME)/src/overlays $(GAME)/src/boot \
        $(GAME)/src/libu64 $(GAME)/src/libc64 $(GAME)/src/buffers -name '*.c' ! -name '*.inc.c'))) \
    $(patsubst $(GAME)/%,%,$(wildcard $(GAME)/src/libultra/gu/*.c))
# port shims of the 3DS fork that are platform-neutral; native-asset tables are left out
# (the DSi streams assets from the VROM image, tools/mkvrom.py)
PORT_GAME := \
  port/src/ultra_shims.c port/src/ultra_shims2.c port/src/ultra_shims3.c \
  port/src/dma_shim.c port/src/sched_shim.c port/src/arena_shim.c \
  port/src/rdram_shim.c port/src/boot_globals.c port/src/sleep_shim.c \
  port/src/syscfb_shim.c port/src/runtime_shim.c port/src/loadfragment_shim.c \
  port/src/kaleido_shim.c port/src/audio_microcode.c port/src/misc_freestanding.c \
  port/src/port_link_stubs.c port/src/kanread_port.c \
  port/src_gen/sequence_font_table_data.c port/src_gen/u32_asset_ranges.c

# Overlays (actors, effects, gamestates) go to the DSi-only ARM9i binary: calico's ds9.ld places files named
# *.twl.* there, since the DS-mode ARM9 binary is limited to 3.5 MB.
GAME_TWL  := $(filter src/overlays/%,$(GAME_DECOMP))
GAME_OBJS := $(addprefix $(BUILD)/game/,$(patsubst %.c,%.o,$(filter-out $(GAME_TWL),$(GAME_DECOMP)) $(PORT_GAME))) \
             $(addprefix $(BUILD)/game/,$(patsubst %.c,%.twl.o,$(GAME_TWL)))
REND_SRCS := $(wildcard $(REND)/src/*.c)
NDS_SRCS  := $(wildcard $(ROOT)/dsi/src/*.c) $(REND_SRCS)
# DSi glue that needs the game's headers (ultra64 types) compiles in the game world
GLUE_SRCS := $(wildcard $(ROOT)/dsi/src/game/*.c)
GLUE_OBJS := $(patsubst $(ROOT)/%.c,$(BUILD)/glue/%.o,$(GLUE_SRCS))
# the renderer's per-vertex/per-triangle code runs from ITCM (32K, no wait states) in ARM mode, its small copy
# loops inline (-fno-tree-loop-distribute-patterns: not calls to memcpy/memset in main RAM):
# calico's ds9.ld places files named *.itcm.* there
# (tex_cache.c, ~0.3% of the samples, stays in main RAM: the audio kernels of audio_microcode.c take its room)
# (-DRSP_GBI_AUDIT builds keep rsp_decode.c in main RAM: its counters do not fit in ITCM)
REND_HOT  := $(addprefix $(REND)/src/,$(if $(findstring -DRSP_GBI_AUDIT,$(NDS_EXTRA)),,rsp_decode.c) rsp_cc.c ge_nds.c \
             rsp_light.c)
# platform code that runs from ITCM too: int -> float conversions (dsi_fp.c)
REND_HOT  += $(ROOT)/dsi/src/dsi_fp.c
NDS_OBJS  := $(patsubst $(ROOT)/%.c,$(BUILD)/nds/%.o,$(filter-out $(REND_HOT),$(NDS_SRCS))) \
             $(patsubst $(ROOT)/%.c,$(BUILD)/nds/%.itcm.o,$(REND_HOT))
# single-precision soft-float (ARM code in libgcc), called all over the game logic: from ITCM too, as copies of
# the libgcc members renamed *.itcm.o; linked before libgcc, so its own members are not pulled in
LIBGCC    := $(shell $(DEVKITARM)/bin/arm-none-eabi-gcc $(ARCH) -print-libgcc-file-name)
FP_ITCM   := $(addprefix $(BUILD)/fp/,$(addsuffix .itcm.o,_arm_cmpsf2 _arm_unordsf2 _arm_fixsfsi))
# add, multiply and divide: dsi_fparith.s in ITCM; libgcc's own, renamed __gcc_*, in main RAM for its rare cases
FP_ITCM   += $(BUILD)/fp/dsi_fparith.itcm.o
FP_ITCM   += $(addprefix $(BUILD)/fp/,_arm_addsubsf3.slow.o _arm_muldivsf3.slow.o)
OBJS      := $(GAME_OBJS) $(NDS_OBJS) $(GLUE_OBJS) $(FP_ITCM)

comma := ,

.PHONY: all clean
all: $(TARGET).nds

# the renderer's main RAM files (texture loads and decoding, matrices, layers, bakes): ARM mode, where 32x32->64
# multiplies are single instructions (Thumb calls __aeabi_lmul for each of mtx_mul's 64) and code runs from cache
$(BUILD)/nds/renderer/src/%.o: NDS_CFLAGS += -marm
# the panel reads the game's port_minimap.h
$(BUILD)/nds/dsi/src/dsi_panel.o: NDS_CFLAGS += -I$(GAME)/port/include
# objects that depend on the console/panel choice are rebuilt when it changes
MODE_STAMP := $(BUILD)/mode_$(if $(DSI_CONSOLE),console,panel).stamp
$(MODE_STAMP):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD)/mode_*.stamp
	@touch $@
# objects that depend on AUDIO_HW
AUDIO_STAMP := $(BUILD)/audio_$(if $(filter 1,$(AUDIO_HW)),hw,sw).stamp
$(AUDIO_STAMP):
	@mkdir -p $(dir $@)
	@rm -f $(BUILD)/audio_*.stamp
	@touch $@
$(addprefix $(BUILD)/game/src/audio/internal/,heap.o load.o playback.o synthesis.o thread.o seqplayer.o effects.o) \
  $(BUILD)/nds/dsi/src/dsi_audio.o $(BUILD)/glue/dsi/src/game/dsi_audio_hw.o $(BUILD)/glue/dsi/src/game/dsi_gfx.o \
  $(BUILD)/game/port/src/audio_microcode.o $(BUILD)/game/src/code/z_bgcheck.o $(BUILD)/game/src/code/z_lights.o \
  $(BUILD)/game/src/libultra/gu/mtxutil.o $(BUILD)/arm7.o: $(AUDIO_STAMP)
$(BUILD)/nds/dsi/src/dsi_main.o $(BUILD)/nds/dsi/src/dsi_platform.o $(BUILD)/nds/dsi/src/dsi_panel.o \
  $(BUILD)/glue/dsi/src/game/dsi_gfx.o: $(MODE_STAMP)

$(BUILD)/game/%.twl.o: $(GAME)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAME_CFLAGS) -MMD -MP -c -o $@ $< || (echo "FAIL: $<" && false)

$(BUILD)/game/%.o: $(GAME)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAME_CFLAGS) -MMD -MP -c -o $@ $< || (echo "FAIL: $<" && false)

$(BUILD)/glue/%.o: $(ROOT)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(GAME_CFLAGS) -I$(REND)/include -MMD -MP -c -o $@ $< || (echo "FAIL: $<" && false)

$(BUILD)/nds/%.itcm.o: $(ROOT)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(NDS_CFLAGS) -marm -O2 -fno-tree-loop-distribute-patterns -MMD -MP -c -o $@ $< || (echo "FAIL: $<" && false)

$(BUILD)/fp/%.itcm.o: $(LIBGCC) $(firstword $(MAKEFILE_LIST)) # the recipe weakens symbols
	@mkdir -p $(dir $@)
	cd $(dir $@) && $(DEVKITARM)/bin/arm-none-eabi-ar x $(LIBGCC) $*.o && \
	  $(DEVKITARM)/bin/arm-none-eabi-objcopy -W __aeabi_i2f -W __floatsisf -W __aeabi_ui2f -W __floatunsisf \
	    -W __aeabi_fcmpeq -W __aeabi_fcmplt -W __aeabi_fcmple -W __aeabi_fcmpge -W __aeabi_fcmpgt $*.o $*.itcm.o && \
	  rm $*.o

$(BUILD)/fp/%.slow.o: $(LIBGCC) $(firstword $(MAKEFILE_LIST))
	@mkdir -p $(dir $@)
	cd $(dir $@) && $(DEVKITARM)/bin/arm-none-eabi-ar x $(LIBGCC) $*.o && \
	  $(DEVKITARM)/bin/arm-none-eabi-objcopy -W __aeabi_i2f -W __floatsisf -W __aeabi_ui2f -W __floatunsisf \
	    $(foreach s,frsub fsub fadd fmul fdiv,--redefine-sym __aeabi_$(s)=__gcc_$(s)) \
	    $(foreach s,addsf3 subsf3 mulsf3 divsf3,--redefine-sym __$(s)=__gcc_$(s)) $*.o $*.slow.o && \
	  rm $*.o

$(BUILD)/fp/dsi_fparith.itcm.o: $(ROOT)/dsi/src/dsi_fparith.s
	@mkdir -p $(dir $@)
	$(CC) -x assembler-with-cpp $(ARCH) -c -o $@ $<

$(BUILD)/nds/%.o: $(ROOT)/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(NDS_CFLAGS) -MMD -MP -c -o $@ $< || (echo "FAIL: $<" && false)

# asset symbols the code references: their N64 addresses, segment-tagged (tools/mksyms.py)
$(BUILD)/asset_syms.ld: $(OBJS) $(ROOT)/tools/mksyms.py
	@python3 $(ROOT)/tools/mksyms.py $(N64_ELF) $@ $(OBJS)

$(TARGET).elf: $(OBJS) $(BUILD)/asset_syms.ld
	$(CC) $(ARCH) -specs=$(DEVKITPRO)/calico/share/ds9.specs -L$(DEVKITPRO)/calico/lib -Wl,-Map,$(BUILD)/oot.map \
	  $(if $(findstring -DDSI_DIAG,$(NDS_EXTRA)),-Wl$(comma)--wrap=fread) \
	  -o $@ $(OBJS) $(GAME)/port/rom_symbols.ld $(GAME)/port/audio_syms_stub.ld $(BUILD)/asset_syms.ld -L$(LIBNDS)/lib -L$(DEVKITPRO)/calico/lib -lfilesystem -lfat -lnds9 -lcalico_ds9 -lm

# NitroFS: the asset image (tools/mkvrom.py) rides inside the .nds as nitro:/oot/oot_dsi.vrom
VROM  := $(GAME)/build/dsi/oot_dsi.vrom
NITRO := $(BUILD)/nitro
$(NITRO)/oot/oot_dsi.vrom: $(VROM)
	@mkdir -p $(dir $@)
	ln -f $< $@

# the sound samples of AUDIO_HW=1, a file of their own (the asset image stays as it is)
SND_TOOL := $(BUILD)/dssnd
SND      := $(BUILD)/oot_dsi.snd
$(SND_TOOL): $(ROOT)/tools/dssnd.c $(ROOT)/tools/adpcm-xq/adpcm-lib.c
	@mkdir -p $(dir $@)
	cc -O2 -Wall -o $@ $^ -lm
$(SND): $(SND_TOOL) $(ROOT)/tools/mksnd.py
	python3 $(ROOT)/tools/mksnd.py $(SND_TOOL) $@
$(NITRO)/oot/oot_dsi.snd: $(SND) $(AUDIO_STAMP)
	@mkdir -p $(dir $@)
	ln -f $< $@

# overlays' initial .data, read back when the game loads one again (dsi/src/dsi_ovl.c)
$(NITRO)/oot/ovl_statics.bin: $(TARGET).elf $(ROOT)/tools/mkovlstatics.py
	@mkdir -p $(dir $@)
	python3 $(ROOT)/tools/mkovlstatics.py $< $(BUILD)/oot.map $(GAME)/port/rom_symbols.ld $@

# ARM7: calico's default without maxmod, plus the DSi sound output setup (dsi/arm7/main.c)
ARM7_ELF := $(BUILD)/arm7.elf
$(BUILD)/arm7.o: $(ROOT)/dsi/arm7/main.c
	@mkdir -p $(dir $@)
	$(CC) -march=armv4t -mthumb -mcpu=arm7tdmi -O2 -Wall -DARM7 -D__NDS__ $(if $(filter 1,$(AUDIO_HW)),-DAUDIO_HW) -I$(DEVKITPRO)/calico/include -c -o $@ $<
$(BUILD)/arm7_audio_hw.o: $(ROOT)/dsi/arm7/audio_hw.c $(ROOT)/dsi/src/dsi_audio_hw.h
	@mkdir -p $(dir $@)
	$(CC) -march=armv4t -mthumb -mcpu=arm7tdmi -O2 -Wall -DARM7 -D__NDS__ -I$(DEVKITPRO)/calico/include -c -o $@ $<
ARM7_OBJS := $(BUILD)/arm7.o $(if $(filter 1,$(AUDIO_HW)),$(BUILD)/arm7_audio_hw.o)
$(ARM7_ELF): $(ARM7_OBJS)
	$(CC) -march=armv4t -mthumb -mcpu=arm7tdmi -specs=$(DEVKITPRO)/calico/share/ds7.specs $(ARM7_OBJS) -L$(DEVKITPRO)/calico/lib -lcalico_ds7 -o $@

# menu icon: Navi from the 3DS port (game/port/icon.png), 32x32 16 colors (tools/mkicon.py)
ICON := $(ROOT)/dsi/icon.bmp
$(ICON): $(GAME)/port/icon.png $(ROOT)/tools/mkicon.py
	python3 -I $(ROOT)/tools/mkicon.py $< $@
$(TARGET).nds: $(TARGET).elf $(ARM7_ELF) $(NITRO)/oot/oot_dsi.vrom $(NITRO)/oot/ovl_statics.bin $(ICON) \
  $(if $(filter 1,$(AUDIO_HW)),$(NITRO)/oot/oot_dsi.snd)
	$(if $(filter 1,$(AUDIO_HW)),,@rm -f $(NITRO)/oot/oot_dsi.snd)
	ndstool -c $@ -9 $< -7 $(ARM7_ELF) -d $(NITRO) -b $(ICON) "Ocarina of Time;DSi port;rddtz"

clean:
	rm -rf $(BUILD) $(TARGET).elf $(TARGET).nds

-include $(OBJS:.o=.d)
