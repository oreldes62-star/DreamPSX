#!/bin/sh
# Compile le test differentiel du JIT pour SH4 et le lance sous qemu-sh4. Usage : tools/test_jit_qemu.sh [rounds]
set -e
R=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-/tmp/dpx_jit}
mkdir -p "$OUT"
SRC=$(ls "$R"/src/*/*.c)
sh4-linux-gnu-gcc -O2 -g -static -I"$R/include" "$R/tests/test_jit_sh4.c" $SRC -o "$OUT/test_jit_sh4" -lm
qemu-sh4 "$OUT/test_jit_sh4" "${1:-200}"
LITE=1 qemu-sh4 "$OUT/test_jit_sh4" "${1:-200}"
GTE=1 qemu-sh4 "$OUT/test_jit_sh4" "${1:-200}"
