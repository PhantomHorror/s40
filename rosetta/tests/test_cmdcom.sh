#!/bin/sh
# Run after build_cmdcom.sh; verify command *results*, not just echoed input.
set -eu
cd "$(dirname "$0")"
ROOT=build/shelltest
mkdir -p "$ROOT"
rm -f "$ROOT"/command.com "$ROOT"/DEMO.TXT "$ROOT"/KEYCHECK.COM
cp build/cmdstage/command.com "$ROOT/command.com"
printf 'Hello from TYPE\r\n' > "$ROOT/DEMO.TXT"
# Commands use newline -> BIOS Enter. The sample fits on a single screen.
output=$(timeout 30 ./build/runner --root "$ROOT" --aimg build/a.img \
    --max-ms 12000 --dump-text --script "VER
DIR
TYPE DEMO.TXT
ECHO OK
EXIT
" command.com 0 2>&1) || { printf '%s\n' "$output"; exit 1; }
printf '%s\n' "$output"
printf '%s\n' "$output" | grep -Fq '| MS-DOS Version 4.01'
printf '%s\n' "$output" | grep -Eq '^\| DEMO +TXT +17 '
printf '%s\n' "$output" | grep -Fq '| Hello from TYPE'
printf '%s\n' "$output" | grep -Fxq '| OK'
printf '%s\n' "$output" | grep -Fq 'PASS C:command.com'
if printf '%s\n' "$output" | grep -Eq 'Bad command|File not found|Extended Error'; then
    echo 'FAIL unexpected shell error' >&2; exit 1
fi
echo 'PASS COMMAND.COM scripted shell'

# The standard COMMAND.COM defaults to a drive-only prompt unless PROMPT is
# set. Our default environment should show each directory, and CD.. must
# ascend on A: without requiring a prior DIR.
rm -f build/cmd-cd.img
python3 ../tools/mkfat12.py build/cmd-cd.img --mib 16
python3 prepare_big_fat12.py build/cmd-cd.img
before=$(sha256sum build/cmd-cd.img | cut -d' ' -f1)
output=$(timeout 30 ./build/runner --root "$ROOT" --no-find \
    --aimg build/cmd-cd.img --max-ms 12000 --dump-text --script "A:
CD PARENT
CD CHILD
CD..
CD..
EXIT
" command.com 0 2>&1) || { printf '%s\n' "$output"; exit 1; }
printf '%s\n' "$output"
printf '%s\n' "$output" | grep -Fxq '| A:\>CD PARENT'
printf '%s\n' "$output" | grep -Fxq '| A:\PARENT>CD CHILD'
printf '%s\n' "$output" | grep -Fxq '| A:\PARENT\CHILD>CD..'
printf '%s\n' "$output" | grep -Fxq '| A:\PARENT>CD..'
printf '%s\n' "$output" | grep -Fxq '| A:\>EXIT'
if printf '%s\n' "$output" | grep -Fq 'Invalid directory'; then exit 1; fi
after=$(sha256sum build/cmd-cd.img | cut -d' ' -f1)
[ "$before" = "$after" ] || { echo 'FAIL directory test changed image'; exit 1; }
echo 'PASS COMMAND.COM nested A: prompt and CD..'

# The phone does not support native directory enumeration. COMMAND.COM uses
# FindFirst before EXEC, so verify the bounded filename probes actually allow
# a child program to start and return to the shell in this configuration.
sh ../tools/build_keycheck.sh "$ROOT/KEYCHECK.COM"
for cmd in KEYCHECK KEYCHECK.COM; do
    script="$(printf '%s\nb\002\033EXIT' "$cmd")
"
    output=$(timeout 30 ./build/runner --root "$ROOT" --no-find \
        --max-ms 12000 --dump-text --script "$script" command.com 0 2>&1) || {
        printf '%s\n' "$output"; exit 1;
    }
    printf '%s\n' "$output"
    printf '%s\n' "$output" | grep -Fq '| KEYCHECK: press B for BIOS'
    printf '%s\n' "$output" | grep -Fq '| BIOS AX=5000'
    printf '%s\n' "$output" | grep -Fxq '| C:\>EXIT'
    if printf '%s\n' "$output" | grep -Fq 'Bad command'; then exit 1; fi
    echo "PASS COMMAND.COM $cmd without directory enumeration"
done
