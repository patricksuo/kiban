#!/bin/sh
# Build the E-Ink 4 Plus bootloader (kiban design/006 §9). usage: build.sh norollback|rollback OUTDIR
# Needs the IDF 6.1.1 environment (. ~/esp/esp-idf-v6.1/export.sh). Writes OUTDIR/bootloader.bin and OUTDIR/sdkconfig.
set -eu
variant=$1; out=$2
here=$(cd "$(dirname "$0")" && pwd -P)
defaults="$here/sdkconfig.defaults"
[ "$variant" = rollback ] && defaults="$defaults;$here/sdkconfig.rollback"
[ "$variant" = norollback ] || [ "$variant" = rollback ] || { echo "variant: norollback|rollback" >&2; exit 2; }
mkdir -p "$out"
idf.py -C "$here" -B "$out/build" -DSDKCONFIG="$out/sdkconfig" -DSDKCONFIG_DEFAULTS="$defaults" bootloader >"$out/build.log" 2>&1 \
  || { tail -20 "$out/build.log"; exit 1; }
cp "$out/build/bootloader/bootloader.bin" "$out/bootloader.bin"
ls -l "$out/bootloader.bin"
