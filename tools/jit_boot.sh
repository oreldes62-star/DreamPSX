#!/bin/sh
# Compile tools/jit_boot.c pour SH4 et le lance sous qemu-sh4 (memes arguments). DEFS : options de compilation en plus.
set -e
R=$(cd "$(dirname "$0")/.." && pwd); X=${OUT:-/tmp/jit_boot_sh4}
sh4-linux-gnu-gcc -O2 -static -DJIT_BATCH_CYCLES=${BATCH:-512} $DEFS -I"$R/include" "$R/tools/jit_boot.c" "$R"/src/*/*.c -o "$X" -lm
exec qemu-sh4 "$X" "$@"
