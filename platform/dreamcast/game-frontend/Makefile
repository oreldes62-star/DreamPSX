TARGET = dreampsx-game.elf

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
    ../../../src/gpu/gpu_hw.c \
    ../../../src/media/iso9660.c \
    ../../../src/media/disc_image.c \
    ../../../src/media/xa_adpcm.c \
    ../../../src/media/mdec.c \
    ../../../src/media/boot_config.c \
    ../../../src/media/psx_exe.c \
    ../../../src/machine/machine.c \
    ../../../src/fast/fast_cpu.c \
    ../../../src/jit/jit.c \
    ../../../src/system/timers.c \
    ../../../src/platform/dreamcast/kos_audio_backend.c

CORE_OBJECTS = $(CORE_SOURCES:.c=.o)
CFLAGS += -I../../../include -DDREAMPSX_KOS -DJIT_BATCH_CYCLES=1024 -DDREAMPSX_HWGPU

all: libdreampsx_game_core.a $(TARGET)

include $(KOS_BASE)/Makefile.rules

libdreampsx_game_core.a: $(CORE_OBJECTS)
	kos-ar rcs $@ $(CORE_OBJECTS)

$(TARGET): main.o hw_pvr.o libdreampsx_game_core.a
	kos-cc -Wl,--wrap=cdrom_read_toc -o $@ main.o hw_pvr.o libdreampsx_game_core.a

clean:
	-rm -f $(TARGET) main.o hw_pvr.o libdreampsx_game_core.a $(CORE_OBJECTS)

.PHONY: all clean
