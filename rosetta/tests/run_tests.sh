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

echo "== test BIOS input/video =="
$CC $CFLAGS -o build/bios_regression bios_regression.c ../machine.c ../cpu/x86.c \
    ../bios/bios.c ../dos/dos.c ../host/hal_host.c
./build/bios_regression

echo "== test S40 HAL against modeled SDK =="
python3 ../../homebrew/tools/gen_imports.py build/s40-includes
# Catch APIs missing from the SDK's freestanding libc headers, which differ
# from the host headers used by the executable regression tests below.
echo "== syntax-check app sources with SDK libc headers =="
for source in ../s40/app.c ../s40/hal_s40.c ../machine.c ../cpu/x86.c ../bios/bios.c ../dos/dos.c; do
    $CC -std=c11 -ffreestanding -fno-builtin -Werror=implicit-function-declaration \
        -I../../homebrew/include/libc -I../../homebrew/include \
        -I../../homebrew/src/native -Ibuild/s40-includes -fsyntax-only "$source"
done
$CC $CFLAGS -Werror -I../../homebrew/include -I../../homebrew/src/native \
    -Ibuild/s40-includes -o build/s40_regression \
    s40_regression.c ../s40/hal_s40.c ../../homebrew/src/native/libc/path.c \
    ../machine.c ../cpu/x86.c ../bios/bios.c ../dos/dos.c
./build/s40_regression

echo "== test S40 app lifetime cleanup =="
$CC $CFLAGS -Werror -I../../homebrew/include -I../../homebrew/src/native \
    -Ibuild/s40-includes -o build/s40_lifetime_regression \
    s40_lifetime_regression.c ../s40/app.c
./build/s40_lifetime_regression

echo "== test disabled-by-default ARMv5 JIT emitter =="
$CC $CFLAGS -Werror -DROSETTA_JIT -o build/jit_emit_regression \
    jit_emit_regression.c ../jit/armv5.c
./build/jit_emit_regression

echo "== test A20 bus =="
$CC $CFLAGS -o build/a20 a20.c ../cpu/x86.c
./build/a20

echo "== build mkfat12 =="
$CC $CFLAGS -o build/mkfat12 mkfat12.c

echo "== assemble .COM tests =="
for t in exit0 exit42 int20 arith fileio readkey pspver execp fatrw \
         conout finds freesp ivec nested sftsafe bcd dosfix overlay shellapi fatbad fatbig fatshort chdir setblock envcheck envpar findprob; do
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
# Keep the DOS 8.3 name used by execp in a fresh build directory.
cp build/exec_child.com build/child.com

echo "== build key input diagnostic =="
rm -f build/KEYCHECK.COM
sh ../tools/build_keycheck.sh build/KEYCHECK.COM

echo "== build MZ .EXE test =="
as --32 -o build/mz43.o asm/mz43.s
ld -m elf_i386 -Ttext=0 -o build/mz43.elf build/mz43.o
objcopy -O binary build/mz43.elf build/mz43.bin
MARKER_OFF=$(objdump -t build/mz43.elf | awk '/ marker$/{print "0x"$1}')
python3 mk_mz.py build/mz43.bin build/mz43.exe "$MARKER_OFF"
rm -f build/mz43.o build/mz43.elf build/mz43.bin
# Minimal MZ overlay: one relocation at offset zero, initialized to 1.
python3 - <<'PYFIXTURE'
import struct
hdr = bytearray(32)
hdr[:2] = b'MZ'
for off, value in ((2, 34), (4, 1), (6, 1), (8, 2), (0x18, 0x1c)):
    struct.pack_into('<H', hdr, off, value)
with open('build/ovtest.exe', 'wb') as out:
    out.write(hdr + b'\x01\x00')
PYFIXTURE

echo "== build A: FAT12 image =="
./build/mkfat12 build/a.img

# fresh C: root per run
rm -f HELLO.TXT FIND1.TXT FIND2.TXT
trap 'rm -f FIND1.TXT FIND2.TXT' EXIT HUP INT TERM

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
run sftsafe 0
run bcd     0
run dosfix  0
run overlay 0
rm -f build/XOPEN.TMP
run shellapi 0
rm -f build/XOPEN.TMP

# file side-effect: C:\HELLO.TXT must contain HELLO
if [ "$(cat HELLO.TXT 2>/dev/null)" = "HELLO" ]; then
    echo "PASS file side-effect (HELLO.TXT)"
else
    echo "FAIL file side-effect"; fail=$((fail+1))
fi

# blocked console read: key appears only after 3 input polls
RK_A_BIT=20   # RK_A = 20 in rosetta_hal.h enum
run readkey 97 --keys $((1 << RK_A_BIT)) --key-after 3

# The diagnostic shows the BIOS word and DOS extended scan byte.
run KEYCHECK.COM 0 --script "$(printf 'b\002\033')" --expect-text 'BIOS AX=5000'
run KEYCHECK.COM 0 --script "$(printf 'd\002\033')" --expect-text 'DOS AL=0050'
# Simulate the S40 backend, where directory enumeration is unavailable.
printf C > build/TESTPROB.COM
printf E > build/TESTPROB.EXE
printf B > build/TESTPROB.BAT
run findprob 0 --no-find
rm -f build/TESTPROB.COM build/TESTPROB.EXE build/TESTPROB.BAT

# MZ executable: header parse + relocation
run mz43.exe 43

# EXEC 4Bh spawn + AH=4Dh return code
run execp 0

# A: FAT12 create/write/read/delete round-trip
run fatrw 0

# Read an independently populated large FAT12 image well beyond floppy size.
rm -f build/large-fat12.img
python3 ../tools/mkfat12.py build/large-fat12.img --mib 16
python3 prepare_big_fat12.py build/large-fat12.img
before=$(sha256sum build/large-fat12.img | cut -d' ' -f1)
run fatbig 0 --aimg build/large-fat12.img
run fatshort 0 --aimg build/large-fat12.img
run chdir 0 --aimg build/large-fat12.img
run setblock 0
run envcheck 0
run envpar 0
after=$(sha256sum build/large-fat12.img | cut -d' ' -f1)
if [ "$before" != "$after" ]; then echo "FAIL read-only FAT12 image modified"; fail=$((fail+1)); fi
if python3 ../tools/mkfat12.py build/large-fat12.img --mib 16 >/dev/null 2>&1; then
    echo "FAIL image tool overwrote an existing file"; fail=$((fail+1))
fi

# A FAT16-sized BPB must not be interpreted as FAT12 or changed on disk.
python3 - <<'PYFAT'
from pathlib import Path
import struct
image = bytearray(Path("build/a.img").read_bytes())
image.extend(bytes(512 * (10000 - len(image) // 512)))
struct.pack_into("<H", image, 19, 10000)
struct.pack_into("<H", image, 22, 40)
Path("build/fat16-rejected.img").write_bytes(image)
PYFAT
before=$(sha256sum build/fat16-rejected.img | cut -d' ' -f1)
run fatbad 0 --aimg build/fat16-rejected.img
after=$(sha256sum build/fat16-rejected.img | cut -d' ' -f1)
if [ "$before" != "$after" ]; then echo "FAIL FAT16 image modified"; fail=$((fail+1)); fi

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
