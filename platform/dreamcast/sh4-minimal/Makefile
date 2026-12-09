TARGET = dreampsx-sh4-minimal.elf
CFLAGS += -O2 -Wall -Wextra
all: $(TARGET)
include $(KOS_BASE)/Makefile.rules
$(TARGET): main.o
	kos-cc -o $@ main.o
clean:
	-rm -f $(TARGET) main.o
.PHONY: all clean
