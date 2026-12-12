# DreamPSX KallistiOS cross-build: complete emulator core + audio smoke app
TARGET = dreampsx-audio-smoke.elf
CORE_PROBE_TARGET = dreampsx-core-init-probe.elf
HOME_BOOT_TARGET = dreampsx-homebrew-boot-probe.elf
HOME_AUDIO_BOOT_TARGET = dreampsx-homebrew-audio-boot-probe.elf
AICA_PROBE_TARGET = dreampsx-aica-probe.elf
SPU_AICA_PROBE_TARGET = dreampsx-spu-aica-probe.elf

CORE_SOURCES = \
    ../../../src/bus/bus.c \
    ../../../src/bus/cdrom.c \
    ../../../src/bus/dma.c \
    ../../../src/bus/irq.c \
    ../../../src/bus/irq_mmio.c \
    ../../../src/bus/memory.c \
    ../../../src/bus/spu.c \
    ../../../src/bus/sio.c \
    ../../../src/audio/spu_adpcm.c \
    ../../../src/audio/audio_buffer.c \
    ../../../src/audio/xa_resampler.c \
    ../../../src/audio/dreamcast_audio_stream.c \
    ../../../src/cpu/cop0.c \
    ../../../src/cpu/cop0_irq.c \
    ../../../src/cpu/cpu.c \
    ../../../src/gte/gte.c \
    ../../../src/gpu/gpu.c \
    ../../../src/media/iso9660.c \
    ../../../src/media/disc_image.c \
    ../../../src/media/xa_adpcm.c \
    ../../../src/media/boot_config.c \
    ../../../src/media/psx_exe.c \
    ../../../src/machine/machine.c \
    ../../../src/system/timers.c \
    ../../../src/platform/dreamcast/kos_audio_backend.c

CORE_OBJECTS = $(CORE_SOURCES:.c=.o)

CFLAGS += -I../../../include

all: libdreampsx_core.a $(TARGET) $(CORE_PROBE_TARGET) $(HOME_BOOT_TARGET) $(HOME_AUDIO_BOOT_TARGET) $(AICA_PROBE_TARGET) $(SPU_AICA_PROBE_TARGET)

include $(KOS_BASE)/Makefile.rules

libdreampsx_core.a: $(CORE_OBJECTS)
	kos-ar rcs $@ $(CORE_OBJECTS)

$(TARGET): main.o libdreampsx_core.a
	kos-cc -o $@ main.o libdreampsx_core.a

$(CORE_PROBE_TARGET): core-init-probe.o libdreampsx_core.a
	kos-cc -o $@ core-init-probe.o libdreampsx_core.a

$(HOME_BOOT_TARGET): homebrew-boot-probe.o libdreampsx_core.a
	kos-cc -o $@ homebrew-boot-probe.o libdreampsx_core.a

$(HOME_AUDIO_BOOT_TARGET): homebrew-audio-boot-probe.o libdreampsx_core.a
	kos-cc -o $@ homebrew-audio-boot-probe.o libdreampsx_core.a

$(AICA_PROBE_TARGET): aica-isolated-probe.o libdreampsx_core.a
	kos-cc -o $@ aica-isolated-probe.o libdreampsx_core.a

$(SPU_AICA_PROBE_TARGET): spu-aica-integration-probe.o libdreampsx_core.a
	kos-cc -o $@ spu-aica-integration-probe.o libdreampsx_core.a

clean:
	-rm -f $(TARGET) $(CORE_PROBE_TARGET) $(HOME_BOOT_TARGET) $(HOME_AUDIO_BOOT_TARGET) $(AICA_PROBE_TARGET) $(SPU_AICA_PROBE_TARGET) main.o core-init-probe.o homebrew-boot-probe.o homebrew-audio-boot-probe.o aica-isolated-probe.o spu-aica-integration-probe.o libdreampsx_core.a $(CORE_OBJECTS)

dist: $(TARGET)
	$(KOS_STRIP) $(TARGET)

.PHONY: all clean dist
