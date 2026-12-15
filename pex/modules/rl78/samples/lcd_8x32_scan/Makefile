# Build & flash RL78/L13 (R5F10WMG / QB-R5F10WMG-TB) 8x32 LCD element scan test
#
# Examples:
#   make                                    # Internal boost (1/4 bias, COM0..7 x SEG4..35)
#   make VMODE=cap_split STEP_MS=150        # Capacitor split mode, 150 ms/element
#   make VMODE=ext_res SCAN_ORDER=seg       # External resistor divider, SEG-major order
#   make flash HOST=192.168.8.1 VDD_MV=3300 # Flash directly to RL78/L13 via BTGW TOOL0

LLVM_RL78_BIN ?= $(HOME)/.local/opt/llvm-for-renesas-rl78/bin
CC            := $(LLVM_RL78_BIN)/clang
OBJCOPY       := $(LLVM_RL78_BIN)/llvm-objcopy
OBJDUMP       := $(LLVM_RL78_BIN)/llvm-objdump
SIZE          := $(LLVM_RL78_BIN)/llvm-size

REPO_ROOT     := $(abspath ../../../../..)
PACK_TAR      := $(REPO_ROOT)/tools/pack_rl78_tar.py
FLASH_TOOL    := $(REPO_ROOT)/tools/rl78_flash.py

# User-configurable LCD parameters
# VMODE: boost | cap_split | ext_res
VMODE         ?= boost
# VLCD: boost reference (0x04=4.00V, 0x06=4.40V nominal / ~4.15V loaded at 1/4 bias)
VLCD          ?= 0x06
# USE_XT1: 0 = internal fIL 15 kHz (~58.6 Hz), 1 = XT1 32.768 kHz (64 Hz)
USE_XT1       ?= 0
# STEP_MS: dwell time per element (ms)
STEP_MS       ?= 250
# ALL_ON_MS: startup all-ON check (ms, 0 to skip)
ALL_ON_MS     ?= 1000
# ALL_ON_ONLY: 1 = hold all 8x32 elements continuously ON (diagnostic mode)
ALL_ON_ONLY   ?= 0
# SCAN_ORDER: com (COM0..7 outer) | seg (SEG4..35 outer)
SCAN_ORDER    ?= com
# SEG_FIRST / SEG_COUNT: physical segment range (default SEG4..SEG35)
SEG_FIRST     ?= 4
SEG_COUNT     ?= 32

# Flashing defaults (BTGW over USB CDC-NCM)
HOST          ?= 192.168.8.1
TOOL0         ?= 21
RESET_PIN     ?= 20
BAUD          ?= 500000
VDD_MV        ?= 3300

ifeq ($(VMODE),boost)
  VMODE_NUM := 1
else ifeq ($(VMODE),cap_split)
  VMODE_NUM := 2
else ifeq ($(VMODE),ext_res)
  VMODE_NUM := 0
else
  $(error Invalid VMODE='$(VMODE)': expected boost, cap_split, or ext_res)
endif

ifeq ($(SCAN_ORDER),com)
  SCAN_SEG_FIRST := 0
else ifeq ($(SCAN_ORDER),seg)
  SCAN_SEG_FIRST := 1
else
  $(error Invalid SCAN_ORDER='$(SCAN_ORDER)': expected com or seg)
endif

BUILD_DIR := build
TARGET    := $(BUILD_DIR)/lcd_8x32_scan

CFLAGS := \
	--target=rl78 \
	-mcpu=S2 \
	-Os \
	-ffreestanding \
	-fno-builtin \
	-Wall -Wextra -Werror \
	-DLCD_VOLTAGE_MODE=$(VMODE_NUM)u \
	-DLCD_VLCD=$(VLCD)u \
	-DLCD_USE_XT1=$(USE_XT1)u \
	-DLCD_STEP_MS=$(STEP_MS)u \
	-DLCD_ALL_ON_MS=$(ALL_ON_MS)u \
	-DLCD_ALL_ON_ONLY=$(ALL_ON_ONLY)u \
	-DLCD_SCAN_SEG_FIRST=$(SCAN_SEG_FIRST)u \
	-DLCD_SEG_FIRST=$(SEG_FIRST)u \
	-DLCD_SEG_COUNT=$(SEG_COUNT)u

ASFLAGS := --target=rl78 -mcpu=S2

LDFLAGS := \
	--target=rl78 \
	-mcpu=S2 \
	-nostdlib \
	-fuse-ld=lld \
	-T r5f10wmg.ld \
	-Wl,-Map=$(TARGET).map

ALL_OUTPUTS := $(TARGET).mot $(TARGET).hex $(TARGET).lst
ifneq ($(wildcard $(PACK_TAR)),)
  ALL_OUTPUTS += $(TARGET).tar
endif

.PHONY: all clean flash info

all: $(ALL_OUTPUTS)
	$(SIZE) $(TARGET).elf

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/startup.o: startup.S | $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/main.o: main.c r5f10wmg_sfr.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(BUILD_DIR)/startup.o $(BUILD_DIR)/main.o r5f10wmg.ld
	$(CC) $(LDFLAGS) $(BUILD_DIR)/startup.o $(BUILD_DIR)/main.o -o $@

$(TARGET).mot: $(TARGET).elf
	$(OBJCOPY) -O srec $< $@

$(TARGET).hex: $(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

$(TARGET).lst: $(TARGET).elf
	$(OBJDUMP) -d -S $< > $@

$(TARGET).tar: $(TARGET).mot
	python3 $(PACK_TAR) $< --out $@ --target rl78_l13 --print-manifest

flash: $(TARGET).mot
	python3 $(FLASH_TOOL) --host $(HOST) --tool0 $(TOOL0) --reset-pin $(RESET_PIN) --baud $(BAUD) --vdd-mv $(VDD_MV) flash $<

info:
	python3 $(FLASH_TOOL) --host $(HOST) --tool0 $(TOOL0) --reset-pin $(RESET_PIN) --baud $(BAUD) --vdd-mv $(VDD_MV) info

clean:
	rm -rf $(BUILD_DIR)
