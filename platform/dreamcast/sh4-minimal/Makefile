TARGETS = dreampsx-sh4-minimal.elf dreampsx-sh4-blocking.elf
CFLAGS += -O2 -Wall -Wextra

all: $(TARGETS)

include $(KOS_BASE)/Makefile.rules

dreampsx-sh4-minimal.elf: main.o
	kos-cc -o $@ $^

dreampsx-sh4-blocking.elf: main_blocking.o
	kos-cc -o $@ $^

clean:
	-rm -f $(TARGETS) main.o main_blocking.o

.PHONY: all clean
