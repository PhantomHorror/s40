#!/bin/sh
# Rosetta host test suite: builds the runner + .COM tests, runs them.
set -e
cd "$(dirname "$0")"
mkdir -p build rootc

CC=${CC:-gcc}
CFLAGS="-O2 -g -Wall -Wextra -Wno-unused-parameter -std=c11"

echo "== build runner =="
$CC $CFLAGS -o build/runner \
    runner.c ../machine.c ../cpu/x86.c ../bios/bios.c ../dos/dos.c \
    ../host/hal_host.c

echo "== build mkfat12 =="
$CC $CFLAGS -o build/mkfat12 mkfat12.c

echo "== assemble .COM tests =="
for t in exit0 exit42 int20 arith fileio readkey pspver; do
    as --32 -o build/$t.o asm/$t.s
    ld -m elf_i386 -Ttext=0x100 --oformat binary \
       -o build/$t.com build/$t.o
    rm -f build/$t.o
done

echo "== build A: FAT12 image =="
./build/mkfat12 build/a.img

# fresh C: root per run
rm -f HELLO.TXT

fail=0
run() {  # run <com> <expect> [runner opts...]
    t=$1; expect=$2; shift 2
    if ./build/runner --root . --aimg build/a.img \
                      "$@" "build/$t.com" "$expect"; then
        :
    else
        fail=$((fail+1))
    fi
}

echo "== tests =="
run exit0   0
run exit42  42
run int20   0
run arith   44
run pspver  0
run fileio  0

# file side-effect: C:\HELLO.TXT must contain HELLO
if [ "$(cat HELLO.TXT 2>/dev/null)" = "HELLO" ]; then
    echo "PASS file side-effect (HELLO.TXT)"
else
    echo "FAIL file side-effect"; fail=$((fail+1))
fi

# blocked console read: key appears only after 3 input polls
RK_A_BIT=20   # RK_A = 20 in rosetta_hal.h enum
run readkey 97 --keys $((1 << RK_A_BIT)) --key-after 3

echo
if [ "$fail" -eq 0 ]; then echo "ALL TESTS PASSED"; else
    echo "$fail TEST(S) FAILED"; exit 1; fi
