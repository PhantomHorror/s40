#!/bin/sh
# Optional test with your own PoP 1.4 setup. Work on copies, not original data.
set -eu
cd "$(dirname "$0")"
if [ "$#" -ne 1 ] || [ ! -d "$1" ]; then
    echo "usage: $0 /path/to/PoP-1.4-directory" >&2; exit 2
fi
source_dir=$(CDPATH= cd -- "$1" && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT HUP INT TERM
# Dereference links so the guest cannot write through them to the source tree.
cp -RL "$source_dir"/. "$stage"/
mkdir -p build
${CC:-gcc} -O2 -g -Wall -Wextra -Wno-unused-parameter -std=c11 \
    -o build/pop_setup_regression pop_setup_regression.c ../machine.c ../cpu/x86.c \
    ../bios/bios.c ../dos/dos.c ../host/hal_host.c
echo '== PoP setup with its existing configuration on modeled C: =='
./build/pop_setup_regression "$stage"
# The guest may create a configuration on its current fixed-drive namespace.
# Keep this in the staging copy; A: has different behavior in this setup.
rm -f "$stage/SETUP.DAT" "$stage/setup.dat"
echo '== PoP setup with SETUP.DAT initially absent on modeled C: =='
./build/pop_setup_regression "$stage"
[ -f "$stage/SETUP.DAT" ] || { echo 'FAIL: SETUP.DAT was not created' >&2; exit 1; }
