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
for t in exit0 exit42 int20 arith fileio readkey pspver execp fatrw \
         conout finds freesp ivec nested; do
    as --32 -o build/$t.o asm/$t.s
    ld -m elf_i386 -Ttext=0x100 --oformat binary \
       -o build/$t.com build/$t.o
    rm -f build/$t.o
done
# nested-EXEC chain + EXEC child (loaded by parents, not run directly)
for t in exec_child nest2 nest3; do
    as --32 -o build/$t.o asm/$t.s
    ld -m elf_i386 -Ttext=0x100 --oformat binary -o build/$t.com build/$t.o
    rm -f build/$t.o
done

echo "== build MZ .EXE test =="
as --32 -o build/mz43.o asm/mz43.s
ld -m elf_i386 -Ttext=0 -o build/mz43.elf build/mz43.o
objcopy -O binary build/mz43.elf build/mz43.bin
MARKER_OFF=$(objdump -t build/mz43.elf | awk '/ marker$/{print "0x"$1}')
python3 mk_mz.py build/mz43.bin build/mz43.exe "$MARKER_OFF"
rm -f build/mz43.o build/mz43.elf build/mz43.bin

echo "== build A: FAT12 image =="
./build/mkfat12 build/a.img

# fresh C: root per run
rm -f HELLO.TXT

fail=0
run() {  # run <name[.ext]> <expect> [runner opts...]
    t=$1; expect=$2; shift 2
    case "$t" in *.*) img="build/$t" ;; *) img="build/$t.com" ;; esac
    if timeout 30 ./build/runner --root . --aimg build/a.img \
                      "$@" "$img" "$expect"; then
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

# MZ executable: header parse + relocation
run mz43.exe 43

# EXEC 4Bh spawn + AH=4Dh return code
run execp 0

# A: FAT12 create/write/read/delete round-trip
run fatrw 0

# console -> B800 text buffer
run conout 0 --expect-text "ROSETTA!"
# find first/next counts exactly 2
run finds 2
# free space on C: and A:
run freesp 0
# interrupt vector set/get round-trip
run ivec 0
# 3-level nested EXEC with return-code chain 77 -> 78 -> 0
run nested 0

echo
if [ "$fail" -eq 0 ]; then echo "ALL TESTS PASSED"; else
    echo "$fail TEST(S) FAILED"; exit 1; fi
