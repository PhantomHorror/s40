#!/bin/sh
# Run after build_cmdcom.sh; verify command *results*, not just echoed input.
set -eu
cd "$(dirname "$0")"
ROOT=build/shelltest
mkdir -p "$ROOT"
rm -f "$ROOT"/command.com "$ROOT"/DEMO.TXT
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
