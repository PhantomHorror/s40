# Experimental S40 adapter — incomplete

`bash homebrew/build.sh rosetta` selects the firmware-hosted app. It needs the
SDK's documented ARM GNU, LLVM, Java 8, legacy compiler, S40 classes and
ProGuard dependencies (see `docs/building.md`). An earlier build reached the
COMMAND.COM prompt on an RM-217; the current build and its other features have
not been fully validated on hardware. **Do not treat this as a finished port or
rely on it for important data.** The manifest targets MIDP 2.0 and CLDC 1.1;
that metadata alone does not establish handset compatibility. Transfer the
matching `S40Rosetta.jar` and `S40Rosetta.jad` from the same build together.

The prototype expects `E:\ROSETTA\COMMAND.COM`; optional `E:\ROSETTA\A.IMG`
is a writable sector image for DOS A:. DOS C: maps beneath `E:\ROSETTA\` via
resolved firmware file calls, not to the phone's C: drive. Only use disposable
copies of files. There is no disk image, ROM, or COMMAND.COM embedded in the
JAR. `rosetta/tests/build_cmdcom.sh` builds the latter from repository sources.

* Soft left toggles the on-screen keyboard; soft right rotates. Landscape
  renders a 320x200 guest viewport and a 40-pixel bar onto the 240x320 panel
  with a software rotation; portrait renders a 240x280 viewport plus the bar.
  By default, text uses full-width glyphs and long DOS rows wrap on screen;
  portrait uses taller cells. Long, uncolored rows may lose leading indentation
  and break at spaces; colored and active cursor rows keep fixed-column wraps.
  This changes the view, not DOS's screen memory. Programs that rely on exact
  columns or spacing can use the compressed 80-column view instead. Graphics
  mode remains 320x200 in landscape. Wrapped text is not suitable for
  position-dependent DOS setup screens; switch to compressed view for those.
  Text includes CP437 box-drawing glyphs, though a few extended mathematical
  glyphs still fall back to `?` and setup program compatibility is unverified.
* Without the keyboard, D-pad supplies PC arrows, center supplies Enter, `#`
  supplies Backspace and digits use multi-tap (commit after 750 ms). The `1`
  cycle is `1 . , : - / \ _`; tap it eight times for `_`. Hold a digit for
  750 ms to enter that digit directly. Tap `*` for a literal asterisk; hold
  `*` for 750 ms to switch wrapped/compressed text, even when the on-screen
  keyboard is closed. In the keyboard, use D-pad and center; in landscape,
  directions follow the rotated screen (turn the phone counterclockwise).
  Digits and `#` also work while the keyboard is visible. The short hint at
  the right describes the selected key. S is Space, E Enter, B Backspace,
  X Escape, V switches text views, ^ Ctrl, @ Alt and Sh is one-shot Shift.
  Select Sh then `y` to send uppercase `Y`. The fifth row has T (Tab), F1
  through F9, F0 (F10), and a literal underscore `_`. Close the keyboard to
  send D-pad arrows to DOS; in landscape those arrows follow the rotated
  screen. BIOS and DOS character input support extended arrows, but programs
  using direct keyboard hardware rather than BIOS are not yet supported.
  Long-press and directional mappings need handset validation. Ctrl/Alt/Shift
  are one-shot BIOS key translations; they do **not** emulate physical modifier
  make/break or BIOS shift-state flags, so some programs may not work.
* The status bar reports whether optional `A.IMG` opened for read/write; this
  does not validate its FAT12 contents. A: uses a FAT12 floppy image, while C:
  remains loose host files. Startup still loads C: COMMAND.COM; it does not
  boot or fall back to the image. FAT16 and C.IMG are not implemented; the
  DOS filesystem rejects FAT16-sized BPBs. The FAT12 implementation is not
  safe for important data: its FAT cache can discard changes on sector eviction
  and it does not maintain the second FAT copy. In a host test, merely starting
  Prince of Persia v1.4 setup created backup entries with invalid FAT chains.
  Do not use images for data you care about or run programs that write to them;
  even setup may write immediately. Use disposable, backed-up images only.
  Raw INT 13h access bypasses DOS BPB checks.
  A larger FAT12 geometry is possible without FAT16: on a PC,
  `python3 rosetta/tools/mkfat12.py A.IMG --mib 16` creates a **new** 16 MiB
  image (also accepts 4 or 8). It refuses to overwrite an existing file. This
  geometry was tested for reading past 3 MiB and for logical end-of-file in the
  host model, and inspected by an independent FAT parser. A handset user
  reported guest CPU faults when running programs from a 16 MiB image; their
  cause is not yet established.
  Populate it offline with an appropriate FAT tool;
  never edit the image on the PC while Rosetta has it open. **The FAT write
  defects above apply to the larger image too; do not rely on it for installs
  or anything you cannot discard.** Larger FAT12 images are not necessarily
  compatible with every DOS utility. This is not FAT16 support.
  The default COMMAND.COM environment displays the current DOS path in the
  prompt. A: `CD..` and nested paths are covered by host tests, not handset
  validation; changing the prompt does not repair damaged FAT entries.
  The adapter closes raw firmware handles on normal exit and runtime-managed
  focus/error exits; a power loss or external process kill cannot be guaranteed
  to run cleanup. These paths have not been validated on the handset.
* The current SDK firmware bindings have no directory enumeration or rmdir.
  C: `DIR` with arbitrary wildcards and `CD` therefore do not work. To let
  COMMAND.COM find external programs without an enumeration API, a limited
  fallback probes an exact 8.3 filename, or probes only `.COM`, `.EXE` and
  `.BAT` for a fixed `NAME.???` query. It cannot enumerate directories or all
  files matching a wildcard. For these synthetic results the archive attribute
  and zero date/time are placeholders, not actual filesystem metadata. The
  fallback has been tested with a modeled no-enumeration HAL, not the phone.
  Rename and atomic create-new are also unavailable: the published binding has
  no atomic exclusive-open flag and the SDK's rename is a non-atomic copy.
  Existing files can be opened, read, written and removed; create/truncate is
  supported, but untested on hardware. DOS extended-open create-new will fail.
* Audio is not wired up: the BIOS has no PC-speaker PCM producer and does not
  emulate Sound Blaster/OPL hardware. Selecting a sound device in a DOS setup
  does not provide that hardware or guarantee sound; a driver can hang while
  probing it. Video support is also incomplete despite reporting a VGA display
  combination for detection; only a subset of VGA behavior is implemented.
* The CPU interpreter covers a subset of 8086/80186/80286 real mode. It does
  not implement the 386 protected-mode environment required by DOS Doom; a
  larger image cannot make Doom compatible.
* The interpreter uses a 20,000-instruction event-pump slice on the phone.
  The SDK's cache-synchronization descriptor is wired for a future JIT, but
  there is no operational JIT, executable cache, or self-modifying-code tracking
  yet. A disconnected, test-only emitter experiment is in `rosetta/jit/`.

The fixed allocations requested directly by this adapter/machine include
1,114,112 guest-memory bytes, a 179,200-byte rendering buffer and a
153,600-byte SDK source surface. Their sum (1,446,912 bytes) is only a lower
bound, not total dynamic or peak RAM. CPU/BIOS/DOS objects, firmware allocations,
SDK presentation buffers, loader/stack (including a temporary status-bar
buffer), file objects and Java heap are extra.
Exact native image/static RAM requires a successful ARM build and peak dynamic
RAM requires measurement; no 5–6 MiB device-budget claim is made.

`rosetta/tests/run_tests.sh` includes host-modeled SDK tests for orientation,
input queues, descriptor zero and safe failure of unsupported operations. These
exercise adapter logic, not real firmware, physical keys, timing or the LCD.

The Rosetta app uses the common default native image/allocation budget, rather
than `NATIVE_PAYLOAD_BUDGET=1`. These are build/loader guards, not a measured
phone memory ceiling. Rotation is selected at runtime by the right softkey;
the landscape transform is fixed counterclockwise.

## Diagnosing arrow keys

`bash rosetta/tools/build_keycheck.sh` builds
`rosetta/tests/build/KEYCHECK.COM` using GNU binutils. It refuses to overwrite
an existing output; the host test suite also builds this file. Copy it to
`E:\ROSETTA\KEYCHECK.COM`, start it from the DOS prompt with `KEYCHECK`,
and choose B for BIOS or D for DOS. This requires a Rosetta JAR containing the
limited filename-search fallback above; older JARs report "Bad command or file
name" even when the file is present. Then **close the on-screen keyboard** and
press each D-pad direction. In portrait, BIOS words should be 4800 (up), 5000
(down), 4B00 (left), and 4D00 (right); landscape rotates these directions.
DOS mode prints 0000 followed by the relevant scan byte, e.g. 0050 for down.
To exit, open the keyboard and select X (Escape). The tool tests BIOS and DOS
console input, not keyboard-controller ports or IRQs. An installer can still
fail even when this diagnostic passes. Both orientations are tested with
modeled SDK events, not actual firmware or the specific installer.

An optional host integration test runs an English Prince of Persia v1.4
`SETUP.EXE` and checks menu navigation and a 32-byte configuration save with
modeled missing enumeration/rename. Provide your own setup directory,
including its supporting files: `bash rosetta/tests/test_pop_setup.sh /path/to/game`.
The script copies the directory into a temporary staging area and runs the
copy; no game files are supplied here. Different releases or languages may
have different menu text and may not work with this test. A pass is not a
handset test.
