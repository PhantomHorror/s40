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
  mode remains 320x200 in landscape.
* Without the keyboard, D-pad supplies PC arrows, center supplies Enter, `#`
  supplies Backspace and digits use multi-tap (commit after 750 ms). Tap `*`
  for a literal asterisk; hold `*` for 750 ms to switch wrapped/compressed text,
  even when the on-screen keyboard is closed. In the keyboard, use D-pad and
  center; in landscape, directions follow the rotated screen (turn the phone
  counterclockwise). Digits and `#` also work while the keyboard is visible.
  `_` is Space, E Enter, B Backspace, X Escape, V switches text views, ^ Ctrl
  and @ Alt. Long-press and directional mappings need handset validation.
  Ctrl/Alt are one-shot and change the emitted BIOS key word;
  they do **not** yet emulate physical modifier make/break or BIOS shift-state
  flags, so programs that inspect modifier state may not work.
* The current SDK firmware bindings have no directory enumeration or rmdir.
  These operations deliberately fail; C: `DIR` and `CD` therefore do not work.
  Rename and atomic create-new are also unavailable: the published binding has
  no atomic exclusive-open flag and the SDK's rename is a non-atomic copy.
  Existing files can be opened, read, written and removed; create/truncate is
  supported, but untested on hardware. DOS extended-open create-new will fail.
* Audio is not wired up: the BIOS has no PC-speaker PCM producer. The HAL does
  not claim that the device is making sound.
* The interpreter uses a 20,000-instruction event-pump slice on the phone.
  The SDK's cache-synchronization descriptor is wired for a future JIT, but
  there is no JIT, executable cache, or self-modifying-code tracking yet.

The fixed allocations requested directly by this adapter/machine include
1,114,112 guest-memory bytes, a 179,200-byte rendering buffer and a
153,600-byte SDK source surface. Their sum (1,446,912 bytes) is only a lower
bound, not total dynamic or peak RAM. CPU/BIOS/DOS objects, firmware allocations,
SDK presentation buffers, loader/stack, file objects and Java heap are extra.
Exact native image/static RAM requires a successful ARM build and peak dynamic
RAM requires measurement; no 5–6 MiB device-budget claim is made.

`rosetta/tests/run_tests.sh` includes host-modeled SDK tests for orientation,
input queues, descriptor zero and safe failure of unsupported operations. These
exercise adapter logic, not real firmware, physical keys, timing or the LCD.
