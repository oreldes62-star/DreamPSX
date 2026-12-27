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
    ../../../src/media/game_image.c \
    ../../../src/media/xa_adpcm.c \
    ../../../src/media/mdec.c \
    ../../../src/media/boot_config.c \
    ../../../src/media/psx_exe.c \
    ../../../src/media/memcard.c \
    ../../../src/machine/machine.c \
    ../../../src/fast/fast_cpu.c \
    ../../../src/jit/jit.c \
    ../../../src/system/timers.c \
    ../../../src/system/tweaks.c \
    ../../../src/system/native.c \
    ../../../src/system/native_crash2.c \
    ../../../src/platform/dreamcast/kos_audio_backend.c

CHD = ../../../third_party/libchdr
CORE_SOURCES += $(wildcard $(CHD)/src/*.c $(CHD)/lzma/*.c $(CHD)/zlib/*.c)

CORE_OBJECTS = $(CORE_SOURCES:.c=.o)
FRONT_OBJECTS = main.o menu.o covers.o storage.o hw_pvr.o
CFLAGS += -I../../../include -DDREAMPSX_KOS -DJIT_BATCH_CYCLES=1024 -DDREAMPSX_CHD -DDREAMPSX_CHD_NO_ECC -DZ7_ST \
    -I$(CHD)/include -I$(CHD)/shim -I$(CHD)/lzma -I$(CHD)/zlib

all: libdreampsx_game_core.a $(TARGET)

include $(KOS_BASE)/Makefile.rules

# un en-tete modifie : tout recompiler (des objets d'epoques differentes ne s'accordent pas sur la taille des structures)
$(CORE_OBJECTS) $(FRONT_OBJECTS): $(wildcard ../../../include/dreampsx/*.h *.h)

libdreampsx_game_core.a: $(CORE_OBJECTS)
	kos-ar rcs $@ $(CORE_OBJECTS)

$(TARGET): $(FRONT_OBJECTS) libdreampsx_game_core.a
	kos-cc -Wl,--wrap=cdrom_read_toc -Wl,--gc-sections -o $@ $(FRONT_OBJECTS) libdreampsx_game_core.a -lkosfat

clean:
	-rm -f $(TARGET) $(FRONT_OBJECTS) libdreampsx_game_core.a $(CORE_OBJECTS)

.PHONY: all clean
