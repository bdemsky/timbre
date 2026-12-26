# SPDX-License-Identifier: GPL-3.0-only
# Builds build/Timbre.bin.
CROSS ?= riscv32-elf-
CC = $(CROSS)gcc
OBJCOPY = $(CROSS)objcopy
PYTHON ?= python3
B = build
# Fixes the build date stored in the image, so everyone gets the same file.
SOURCE_DATE_EPOCH ?= 1797984000
export SOURCE_DATE_EPOCH

ARCH = -march=rv32imfcp_zicsr_zifencei_xandes -mabi=ilp32f -mtune=andes-25-series -mno-save-restore
WARN = -Wall -Wextra -Wconversion -Werror
CFLAGS = $(ARCH) -std=c11 -Os $(WARN) -Iinclude -Itarget -I$(B)
BARE = -ffreestanding -fno-stack-protector -mno-relax -msmall-data-limit=0

# This order is part of the image. Keep it for a reproducible build.
OBJECTS = $(addprefix $(B)/, \
  recovery-entry.o local.o cold.o profile-read.o profile-write.o normal.o platform.o mmio.o interrupt.o ring.o audio_pll.o \
  first.o pair.o timer.o clock.o i2c.o serial_audio.o usb_bus.o usb_irq.o application.o \
  spv5048.o audio_link.o audio.o boot.o capture.o controls.o dac.o descriptors.o editor.o \
  measured.o phone.o profiles.o recovery.o reply.o runtime.o settings.o space.o stream.o usb.o \
  adc_load.o adc_codec.o adc_stream.o adc_scheduler.o usb_mic.o adc_stage.o adaptive.o \
  coax.o journal.o profile_store.o profile_rom.o copy.o hot-end.o)

# Code that runs for every packet or sample is copied to instruction RAM at
# startup. Everything else runs from flash.
HOT_UNITS = platform mmio interrupt ring pair timer clock usb_bus usb_irq application adaptive controls usb
HOT_FUNCTIONS = ear tone render render.part.0 space_span space_frame space_clear stereo_scene \
  power10 unpack cascade process quantize clear_state stereo_band stereo_pair cascade_span fade_span timbre_volume \
  timbre_enqueue timbre_flush timbre_gain_step timbre_render timbre_eq_span current dop_inhibit \
  dop_prefix timbre_receive timbre_fill timbre_interval timbre_play timbre_next timbre_feedback \
  timbre_tick_frames measured_clear timbre_post measured_frame tap measured_span base_span dynamics room fir_pair \
  timbre_report timbre_expire profile_response zeros
SPLIT_UNITS = audio runtime stream space editor measured profiles
hot = --rename-section $(1)=.timbre.hot

all: $(B)/Timbre.bin

$(B):
	mkdir -p $@

$(B)/adc_coefficients.inc: tools/adc_design.py | $(B)
	$(PYTHON) $< > $@.tmp && mv $@.tmp $@
$(B)/adaptive_table.h: tools/adaptive_table.py | $(B)
	$(PYTHON) $< > $@.tmp && mv $@.tmp $@

HEADERS = Makefile $(wildcard include/timbre/*.h src/*.h target/*.h) target/factory.inc \
  $(B)/adc_coefficients.inc $(B)/adaptive_table.h

$(B)/%.o: target/%.c $(HEADERS)
	$(CC) $(CFLAGS) $(TARGET_FLAGS) -c $< -o $@
	$(if $(filter $*,$(HOT_UNITS)),$(OBJCOPY) $(call hot,.text) $@)
$(B)/%.o: src/%.c $(HEADERS)
	$(CC) $(CFLAGS) $(if $(filter $*,$(SPLIT_UNITS)),-ffunction-sections) -c $< -o $@
	$(if $(filter $*,$(SPLIT_UNITS)),$(OBJCOPY) $(foreach f,$(HOT_FUNCTIONS),$(call hot,.text.$(f))) $@)
	$(if $(filter $*,$(HOT_UNITS)),$(OBJCOPY) $(call hot,.text) $@)

TARGET_FLAGS = $(BARE)
$(B)/adaptive.o: TARGET_FLAGS =
# Runs before compressed and DSP instructions are allowed.
$(B)/cold.o: TARGET_FLAGS = $(BARE) -march=rv32imf_zicsr_zifencei

$(B)/%.o: entry/%.S entry/trace.inc entry/profile-guard.inc Makefile | $(B)
	$(CC) $(ARCH) -mno-relax -c $< -o $@
$(B)/copy.o: Makefile | $(B)
	$(CC) $(ARCH) -r -nostdlib -Wl,--no-relax,-u,memcpy,-u,memset -lc -o $@
	$(OBJCOPY) $(call hot,.text) $(call hot,.text.memcpy) $@

$(B)/firmware.o: $(OBJECTS)
	$(CC) $(ARCH) -r -nostdlib -Wl,--no-relax $^ -lc -lgcc -o $@

LINK = $(CC) $(ARCH) -mno-relax -nostdlib -static -T timbre.ld -Wl,--no-relax,--build-id=none
# The header holds a byte sum of the image, so link once to measure it.
$(B)/Timbre.elf: $(B)/firmware.o $(B)/metadata.o timbre.ld tools/image.py
	$(LINK),--defsym=timbre_sum=0 $(B)/firmware.o $(B)/metadata.o -o $(B)/sum.elf
	$(OBJCOPY) -O binary --gap-fill=0 $(B)/sum.elf $(B)/sum.bin
	$(PYTHON) tools/image.py sum $(B)/sum.bin > $(B)/sum.ld
	$(LINK),-Map=$(B)/Timbre.map $(B)/sum.ld $(B)/firmware.o $(B)/metadata.o -o $@
$(B)/Timbre.bin: $(B)/Timbre.elf
	$(OBJCOPY) -O binary --gap-fill=0 $< $@.tmp
	$(PYTHON) tools/image.py check $@.tmp
	mv $@.tmp $@

clean:
	rm -rf $(B)
.PHONY: all clean
.DELETE_ON_ERROR:
