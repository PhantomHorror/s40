# SPDX-License-Identifier: MIT
ARTIFACT=S40Rosetta
APP_SOURCES=("$WORKSPACE_DIR/rosetta/s40/app.c" "$WORKSPACE_DIR/rosetta/s40/hal_s40.c"
    "$WORKSPACE_DIR/rosetta/machine.c" "$WORKSPACE_DIR/rosetta/cpu/x86.c"
    "$WORKSPACE_DIR/rosetta/bios/bios.c" "$WORKSPACE_DIR/rosetta/dos/dos.c")
