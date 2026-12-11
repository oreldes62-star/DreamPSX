TARGET = dreampsx-startup-noapi.elf

all: $(TARGET)

include $(KOS_BASE)/Makefile.rules

entry.o: entry.S
	$(KOS_AS) $(KOS_AFLAGS) $< -o $@

$(TARGET): entry.o bare.ld
	$(KOS_CC) -nostdlib -nostartfiles -Wl,-T,bare.ld -Wl,-e,_start -Wl,--build-id=none -o $@ entry.o

clean:
	-rm -f $(TARGET) entry.o

.PHONY: all clean
