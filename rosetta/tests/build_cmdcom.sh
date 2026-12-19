#!/bin/sh
# Self-hosting build of the real MS-DOS 4.00 COMMAND.COM:
# run the original BUILDMSG/MASM/LINK/EXE2BIN inside the Rosetta
# interpreter. Staging is ephemeral (build/ is git-ignored).
set -e
cd "$(dirname "$0")"
SPEC="../../MS-DOS 4.00"
STAGE=build/cmdstage
RUN=build/runner
mkdir -p "$STAGE"
# Reject stale products from earlier attempts, including DOS-created uppercase names.
rm -f "$STAGE"/*.obj "$STAGE"/*.OBJ "$STAGE"/command.exe \
      "$STAGE"/COMMAND.EXE "$STAGE"/command.com "$STAGE"/COMMAND.COM \
      "$STAGE"/COMMAND.CL? "$STAGE"/command.cl? \
      "$STAGE"/COMMAND.CTL "$STAGE"/command.ctl \
      "$STAGE"/usa-ms.IDX "$STAGE"/usa-ms.idx

echo "== stage sources =="
cp -f "$SPEC"/inc/*.inc "$SPEC"/inc/*.asm "$STAGE"/
cp -f "$SPEC"/inc/dbcs.sw "$SPEC"/inc/macro.def "$STAGE"/
cp -f "$SPEC"/cmd/command/*.asm "$SPEC"/cmd/command/*.skl \
      "$SPEC"/cmd/command/*.equ "$SPEC"/cmd/command/*.lnk "$STAGE"/
cp -f "$SPEC"/messages/usa-ms.msg "$STAGE"/
cp -f "$SPEC"/tools/masm.exe "$SPEC"/tools/link.exe \
      "$SPEC"/tools/exe2bin.exe "$SPEC"/tools/buildmsg.exe \
      "$SPEC"/tools/buildidx.exe "$STAGE"/

# duplicate basenames between inc/ and cmd/command/ would clobber
for f in "$SPEC"/cmd/command/*; do
    b=$(basename "$f")
    if [ -f "$SPEC/inc/$b" ] && ! cmp -s "$f" "$SPEC/inc/$b"; then
        echo "WARN: differing duplicate $b (command/ wins)"
    fi
done

run() {  # run <tool.exe> <cmdtail> <expect-exit>
    # image path is relative to the C: root ($STAGE), not a host path
    timeout 900 "$RUN" --root "$STAGE" --cmdtail "$2" --max-ms 600000 \
        "$1" "$3"
}

echo "== buildidx (message index) =="
run buildidx.exe "usa-ms.msg" 0
test -s "$STAGE/usa-ms.IDX" || { echo "missing usa-ms.IDX" >&2; exit 1; }

echo "== buildmsg (message classes) =="
run buildmsg.exe "usa-ms command.skl" 0
test -s "$STAGE/COMMAND.CTL" || { echo "missing COMMAND.CTL" >&2; exit 1; }

MASM_FILES="command1 command2 rucode rdata init iparse uinit tcode tbatch \
tbatch2 tfor tcmd1a tcmd1b tcmd2a tcmd2b tenv tenv2 tmisc1 tmisc2 tpipe \
parse2 path1 path2 tucode copy copypr1 copypr2 cparse tparse tprintf tdata \
tspc"
for f in $MASM_FILES; do
    echo "== masm $f.asm =="
    run masm.exe "$f.asm,$f.obj,,;" 0
    test -s "$STAGE/$f.obj" || { echo "missing $f.obj" >&2; exit 1; }
done

echo "== link =="
run link.exe "@command.lnk" 0
test -s "$STAGE/COMMAND.EXE" || { echo "missing COMMAND.EXE" >&2; exit 1; }

echo "== exe2bin =="
run exe2bin.exe "command.exe command.com" 0

test -s "$STAGE/command.com" || { echo "missing command.com" >&2; exit 1; }
ls -la "$STAGE/command.com"
echo "COMMAND.COM built OK"
