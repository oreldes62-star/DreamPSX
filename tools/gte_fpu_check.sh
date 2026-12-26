#!/bin/sh
# Calcul 3D par le FPU du SH4 compare a la version entiere. Demande sh-elf-gcc (environ.sh de KallistiOS), sh4-linux-gnu-gcc et qemu-sh4.
set -e
cd "$(dirname "$0")/.."
sh-elf-gcc -O2 -w -ml -m4-single -fno-leading-underscore -DGTE_FPU_CHECK -Iinclude -c src/gte/gte.c -o /tmp/gte_fpu.o
sh4-linux-gnu-gcc -O2 -w -static -Iinclude tools/gte_fpu_check.c /tmp/gte_fpu.o -o /tmp/gte_fpu_check 2>/dev/null
qemu-sh4 /tmp/gte_fpu_check
