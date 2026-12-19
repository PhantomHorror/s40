#!/bin/sh
# Build a DOS diagnostic without overwriting an existing output.
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
out=${1:-"$here/../tests/build/KEYCHECK.COM"}
if [ -e "$out" ]; then echo "Refusing to overwrite: $out" >&2; exit 1; fi
mkdir -p "$(dirname "$out")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
as --32 -o "$tmp/keycheck.o" "$here/keycheck.s"
ld -m elf_i386 -Ttext=0x100 --oformat binary -o "$tmp/KEYCHECK.COM" "$tmp/keycheck.o"
# noclobber protects the final copy as well.
(set -C; cat "$tmp/KEYCHECK.COM" > "$out")
printf 'Built %s\n' "$out"
