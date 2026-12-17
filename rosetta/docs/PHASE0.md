# Phase 0 — Reconnaissance & Architecture Decision

Target: **native ARM port of MS-DOS 4.00 + Rosetta-like x86→ARMv5 engine for
Nokia S40, primary target Nokia 6300 (RM-217, firmware 07.21 / 07.30).**

This document records what was verified in the repository before any
implementation code was written, the RAM budget, and the resulting
Option 1 / Option 2 decision. Every claim is tagged **[verified]** (read from
this repository or from `s40homebrew/linux`) or **[unverified]** (requires
dumping / testing on physical hardware).

---

## 1. How the SDK executes native payloads on RM-217

### 1.1 Execution model — firmware-hosted, not bare-metal **[verified]**

Sources: `README.md`, `homebrew/docs/architecture.md`,
`homebrew/src/bootstrap/{loader.S,loader.c,rm443_stage.S}`,
`homebrew/src/java/launcher/NativeSession.java`,
`homebrew/src/java/profiles/Rm217Profile.java`.

The chain:

1. The `Image.getRGB` integer-overflow exploit gives an out-of-bounds pixel
   write, then arbitrary aligned reads/writes in the KVM's mapped address space
   (`README.md` §3).
2. The launcher follows live object pointers to KVM class/method records and
   redirects a native method entry to a Thumb carrier
   (`NativeSession.java`: `findNativeMethod`, `METHOD_CODE`, `METHOD_FLAGS`).
3. Calling that method from Java enters native code **on the launcher's OS
   task, with its own stack** (`architecture.md`: "Native code runs on the
   launcher's OS task with its own stack. It does not run in the background or
   create another task.").
4. The bootstrap `loader.c` (`FW_COMMAND_INSTALL`) copies the callable loader
   out of the Java heap into firmware-allocated storage, then
   `FW_COMMAND_ALLOCATE` reserves the application image, `FW_COMMAND_TRANSFER`
   fills it, and `FW_COMMAND_RUN` applies relocations, binds firmware API
   imports and calls `on_native_stack(entry, stack_top, …)`.

**Conclusion:** the SDK payload **stays resident under S40 firmware services**.
It never takes over the MMU, never disables firmware interrupts, and never
reclaims the rest of RAM. This is exactly *Option 1 (Firmware-hosted HAL)*.
A bare-metal takeover exists only in `s40homebrew/linux` (see §1.4).

### 1.2 Privilege level **[verified — mode itself unverified on hardware]**

- The payload runs in the CPU mode the S40 task/KVM runs in (ARM or Thumb
  state via the native BLX dispatcher) — i.e. the **firmware task context**,
  not a privileged bare-metal mode. `loader.S`/`on_native_stack` only switch
  stacks; no `MRC/MCR p15` mode changes, no TTBR writes.
- CP15 access is *indirect*: the payload calls a **discovered ROM helper**
  for cache maintenance (§1.3) rather than executing `MCR` itself. (The
  `s40homebrew/linux` port shows the CPU is an ARM926EJ-S, MIDR
  `0x41069265` on RM-443; RM-217 is also ARM926-class **[unverified — confirm
  MIDR on a 6300]**.)
- **[unverified]** whether the task runs in system or user mode on RM-217;
  either way the payload has no MMU/table control under Option 1, and does not
  need it.

### 1.3 I-cache / D-cache flushing and executable memory **[verified]**

**Cache flush** — a firmware ROM helper discovered by signature, exposed to
the payload as `cache_sync(void *start, uint32_t byte_length)`:

- Pattern `CACHE` (`homebrew/src/firmware/signatures/profiles/Rm443Patterns.S`,
  shared by Rm217Profile via `common[ResolverPatterns.CACHE]`):

  ```asm
  push {r4, r5, r6, lr}
  add  r5, r0, r1
  bic  r0, r0, #0x1f
  mcr  p15, 0, r0, c7, c14, 1   @ clean D-cache line
  mcr  p15, 0, r0, c7, c5, 1    @ invalidate I-cache line
  add  r0, r0, #0x20            @ 32-byte lines, loop
  ...
  mcr  p15, 0, r5, c7, c10, 4   @ drain write buffer
  pop  {r4, r5, r6, pc}
  ```

  So the target provides **explicit range-based D-cache clean + I-cache
  invalidate + write-buffer drain**, callable after any code emission. The
  loader calls it after copying itself (`api->synchronize(self, bytes)`) and
  before running the image (`api->synchronize(base, image)`); the Java
  bootstrap synchronizes the carrier/stage lines before the first entry
  (`rm443_stage.S` comment; `NativeSession` `cacheSync`).
- This is precisely what the ARMv5 JIT requires: **after emitting or
  patching a translated block, call `cache_sync(block, len)`; after SMC
  invalidation, clean+invalidate the same range.** No CP15 privileges are
  needed in the payload.

**Executable memory** — no `mprotect`-style API exists; instead:

- Code/data live in ordinary firmware OS-heap blocks from
  `OS_BLOCK_ALLOC_NO_WAIT` / `OS_BLOCK_DEALLOC` (recipes
  `Rm217MemoryPatterns.S`, bound as `FW_LOADER_API_ALLOCATE/FREE` and
  available natively). The firmware MMU maps this RAM cached **and
  executable** — the loader literally copies itself into such a block and
  executes it (`loader.S`: "tail-free self: no instruction in freed RAM
  follows").
- The loader also writes the native method slot
  (`*(volatile u32*)method_slot = (u32)self`) — self-modifying KVM metadata is
  handled by the same cache-sync discipline.

**Implication for the x86 engine:** both the interpreter (pure data) and the
JIT (emit → `cache_sync` → execute) fit the firmware-hosted model with no
unverified hardware assumptions.

### 1.4 Comparison with `s40homebrew/linux` bare-metal takeover **[verified, RM-443 only]**

Sources: `s40homebrew/linux` branch `s40-linux`, `s40/README.md`,
`s40/docs/hardware.md`, `s40/handoff/arm926_enter.S`.

| Aspect | SDK (RM-217 path) | Linux port (RM-443 only) |
| --- | --- | --- |
| Entry | Java ME app → exploit → native | Same launcher, then a one-way handoff |
| OS | S40 keeps running; payload is a task | S40 is quiesced; ARM926 transition (`arm926_enter.S`: clean+invalidate D-cache, I-cache off, new TTBR, domain 0 client) |
| RAM | OS-heap blocks only (3–4 MiB budget) | **30 MiB of 32 MiB** reclaimed |
| Drivers | Firmware services (display/input/files/PCM) | Own LCD, keypad, timer, watchdog, USB, SD/MMC drivers |
| Exit | Return to Java on `s40_finish` / focus loss | Reboot |
| Device docs | Profiles for RM-217/443/614/813/839 | Hardware offsets for **RM-443 only** (RAPS V3, PA 0x10000000 DDR, register map, RETU/pmic docs under `s40/docs/`) |

**No RM-217 bare-metal offsets exist in `s40homebrew/linux`** — the display
controller, keypad matrix, SD/MMC and watchdog registers for the 6300's
platform have not been published there. `grep -r "6300\|RM-217"` over the
linux port returns nothing.

### 1.5 Device profiles & firmware offsets found in `homebrew/` **[verified]**

Question: *are there firmware offsets for the main target (RM-217)?* — **Yes.**

- `homebrew/src/java/profiles/Rm217Profile.java` + `Rm217Memory.java`
  describe the full discovery contract for **Nokia 6300 / RM-217**:
  - ROM `0xF0100400..0xF2000000`, RAM `0xD8000000..0xD9000000`
    (**16 MiB SDRAM window, confirming the 16 MB budget**),
  - display 240×320, keypad layout, legacy canvas, timer message IDs
    (`timerMessageLast = 478`),
  - 40+ named bindings: KNI param/return, cache sync, task loop/receive/
    timers, `FILE_ADAPTER_OPEN/UNLINK/MKDIR`, `FILE_READ_NATIVE`,
    `OS_BLOCK_ALLOC_NO_WAIT/DEALLOC`, `FOREGROUND_RENDER/PRESENT`,
    `FORMAT_TO_HAL`, time, subscriptions, …
- Signature sources with real instruction patterns:
  `homebrew/src/firmware/signatures/profiles/Rm217Patterns.S` (26 patterns)
  and `Rm217MemoryPatterns.S` (4 recipes), plus shared service signatures
  (audio/video/battery/bridge/com).
- `homebrew/docs/devices.md`: **RM-217 07.21 and 07.30** are listed with a
  shared native launcher and optional PCM audio, both marked *provisional*
  ("matching firmware layouts but still need handset validation"). Discovery
  validates the running firmware at runtime rather than allowlisting.
- Other documented profiles with offsets: **RM-443** (08.90/10.12, full),
  **RM-614** (04.60/08.63 — notably has `DCACHE_VENEER`, `ICACHE_VENEER`,
  `DCACHE_RANGE`, `ICACHE_RANGE`, `DCACHE_ALL` patterns, i.e. per-device
  cache primitives), **RM-813/RM-839** (audio-only standalone bindings).

**Gap [unverified]:** 07.21/07.30 layouts are provisional — no physical
handset validation yet. Everything the HAL needs *structurally* (alloc, cache
sync, display present, file I/O, keys, PCM) has recipes; exact RAM free
watermark and PCM availability must be confirmed on hardware.

---

## 2. Free RAM budget (16 MB SDRAM)

**[verified numbers, budget is a design choice]**

| Fact | Source |
| --- | --- |
| RM-217 RAM window = 16 MiB (`0xD8000000..0xD9000000`) | `Rm217Profile.java` |
| Stock Java arena on 6300 = **2.5 MiB**, RAM Booster expands to **5 MiB** | `homebrew/apps/ram_booster/README.md` |
| "Native games use separate OS allocations and do not need the Java heap boost" | same |
| Default native budget: **3 MiB image, 4 MiB allocation**, opt-in larger via `NATIVE_PAYLOAD_BUDGET=1` | `homebrew/tools/gen_native_limits.py`, `docs/applications.md` |
| S40 firmware + Java VM + DSP + device buffers occupy RAM outside the Java arena | `s40/docs/hardware.md` (RM-443, same principle) |

Realistic native budget on RM-217 (Option 1): **≈ 5–6 MiB total** of the
16 MiB — enough for a 1 MiB guest address space + 64 KiB HMA image, DOS data
structures (~256 KiB), interpreter state, a 480×640×16bpp backbuffer is *not*
affordable (see display plan: render direct to the SDK's RGB565 video
surface), and a **bounded 1–1.5 MiB JIT code cache**. This is chosen
explicitly below.

---

## 3. Option 1 vs Option 2 — decision

### Option 1 (Firmware-hosted HAL) — **CHOSEN**

- Display/input/files/timing/PCM are already resolved for RM-217 by the SDK
  (`FOREGROUND_RENDER/PRESENT`, `FILE_ADAPTER_*`, `FILE_READ_NATIVE`, task
  message pump; audio provisional) — weeks of bring-up saved.
- `cache_sync(start,len)` + executable OS-heap blocks satisfy the JIT's two
  hard requirements with **zero unverified hardware offsets**.
- RAM: 4–6 MiB native is sufficient for the DOS machine + bounded JIT cache
  on a 16 MiB device (§2).
- Reliability: the phone stays a phone — focus loss ends the session cleanly,
  no watchdog/PMIC takeover risk, no flash risk, reboot not required to exit.
- The whole chain already passes the SDK's host checks in this repo
  (`bootstrap/verify.py`, `resolver/check.sh` — see README status).

### Option 2 (Bare-metal takeover, like `s40homebrew/linux`) — rejected for now

- Would reclaim ~12–14 MiB, but **no RM-217 display/keypad/SD/watchdog
  offsets are published anywhere in these repos** — they would have to be
  reverse-engineered from 07.21/07.30 dumps plus a 6300 schematic
  [unverified gap], violating the "never fake hardware addresses" rule until
  dumped and tested.
- The Linux port itself is RM-443-only and its handoff is one-way.
- The gain (extra RAM) is not needed for correctness; the cost (full driver
  bring-up, power/watchdog ownership, no fallback UI) is high.
- **HAL design keeps Option 2 possible later**: `rosetta/hal/rosetta_hal.h`
  is a pure vtable; a future `hal_rm217_bare.c` can implement the same
  interface if offsets are ever verified.

---

## 4. Target architecture (as requested, with HAL boundary)

```
+--------------------------- host / phone ----------------------------+
|  DOS shell & programs: COMMAND.COM / 4DOS, .COM, MZ .EXE           |
+---------------------------+-----------------------------------------+
                            | x86 real-mode ABI (1 MB + HMA, IVT, BDA,
                            |  video RAM, IN/OUT ports, INT nn)
+--------------------------v------------------------------------------+
|  Rosetta engine                                                     |
|   Step 1: 8086/186/286 real-mode INTERPRETER (correctness first)     |
|   Step 2: x86→ARMv5TEJ JIT, bounded LRU/ring code cache (1–1.5 MiB) |
|   - unaligned-safe bus access (no HW unaligned LDR/LDRH on ARM926)   |
|   - D-clean + I-inv via HAL cache_sync() after emit/invalidate       |
|   - SMC detection on writes to translated guest pages                |
+--------------------------+------------------------------------------+
                            | rosetta_hal vtable
        +-------------------+--------------------+-------------------+
        |                   |                    |                   |
+-------v--------+ +---------v--------+ +--------v-------+ +---------v------+
| HAL host       | | HAL S40 (RM-217) | | (future: other | | (future:       |
| (tests, headless) | SDK: video.h,  | | profiles)       | | bare-metal)    |
|                | | events, files,   | |                 | |                |
|                | | PCM, cache_sync) | |                 | |                |
+----------------+ +------------------+ +-----------------+ +----------------+
```

- **Native DOS/BIOS layer (C + ARMv5 asm later):** `INT 21h` (file I/O over
  FAT12/16 images on HAL storage, handles, FCB subset, dirs, MCB allocator,
  PSP, EXEC `AH=4Bh`, DOS-4.00 structures: MCB/arena from `inc/arena.inc`,
  DPB from `inc/dpb.inc`, CDS from `inc/curdir.inc`, PSP from `inc/pdb.inc`),
  PC BIOS (`INT 10h/11h/12h/13h/16h/1Ah/1Ch`), matching `MS-DOS 4.00/`
  semantics — the assembly tree (`dos/*.asm`, `inc/*.inc`, `h/*.h`) is the
  normative reference; `cmd/command/` holds COMMAND.COM sources (the tree
  even ships the original `masm.exe`/`link.exe` tools, usable later as an
  interpreter self-hosting test).
- **Display:** 240×320 portrait — 80×25 text rendered with a scaled bitmap
  font + panning; 320×240 landscape — Mode 13h (320×200) pixel-exact with a
  40-px status strip; CGA/EGA text & graphics modes composited into the SDK
  RGB565 `s40_video_*` surface (bounded RAM: guest VRAM is emulated, the
  phone surface is 240×320/320×240 RGB565 ≈ 150–190 KiB).
- **Input:** D-pad/T9 soft-mapping + toggleable on-screen QWERTY (Ctrl, Alt,
  Esc, Tab, Fn) through `s40_events`/`s40_input`.
- **Audio:** PC-speaker square wave + SB-style PCM mixed to
  `s40_audio_*` (11025/22050 Hz) when the RM-217 PCM binding validates.
- **Networking:** see §6.

---

## 5. Toolchain status in this workspace (Milestone 2 evidence)

The exact scripts (`tools/setup.py`, `homebrew/build.sh`,
`homebrew/tools/*`) run unmodified; offline substitutes live under
`tools/.deps/` (git-ignored) and are documented in `rosetta/README.md`:

| Need | Substitute (offline) |
| --- | --- |
| Arm GNU toolchain + newlib | PyPI `vs-arm-none-eabi-gcc-binary` (14.2.1) |
| `clang`, `ld.lld`, `llvm-*` | wrappers in `tools/.deps/llvm-shim/` (GCC + `zig cc` integrated assembler for `llvm-mc`, GNU binutils for the rest) |
| Java 8 `java`/`javap`/`javac` | PyPI `jdk4py` runtime + wrappers (`tools/.deps/jdk-shim/`) |
| JDK 1.4.2 legacy compiler | javac v8 classes from `dougxc/SquawkVM` `builder/javac.jar`, relocated by `tools/prepare_javac.py` (its `-source` flag predates the option; the launcher wrapper drops the no-op pair) |
| ProGuard `-microedition` | ProGuard **5.1** from the AOSP mirror `platform.external.proguard` `lib/proguard.jar` (7.10.0's GitHub release is unreachable offline; 5.1 provides the same CLDC StackMap preverification) |

Verified in this workspace:

```text
bash homebrew/build.sh hello            → dist/hello/S40Hello.jar (+ .jad)
python3 homebrew/tests/bootstrap/verify.py homebrew/build/hello
      → PASS (unicorn-executed Thumb carrier + ARM loader, cache args,
              self-copy, KNI balance, bounds checks, tail-free)
bash homebrew/tests/resolver/check.sh hello
      → PASS ×6 (stage placement, device selection, ROM recipes,
                 typed exports, audio bounds, launch progress)
```

---

## 6. Networking scope guardrail **[verified]**

`homebrew/docs/architecture.md` states plainly: *"Networking, threads,
dynamic native libraries and C++ unwinding are unsupported."* Neither
`docs/` nor `homebrew/` documents any packet driver, SLIP, serial-line or
socket interface usable from a native payload. Therefore:

- **Out of scope for this project's first milestones** — no bare-metal
  GSM/GPRS drivers will be written.
- The DOS side reserves the standard hook (packet driver `INT 60h` /
  `INT 2Fh` multiplex discovery) behind the same HAL vtable so that, **if**
  a verified transport later appears (e.g. a firmware socket binding like the
  existing `ComMgr`/`Phonet` service recipes, or USB serial via PC Bridge),
  a packet-driver or SLIP backend can be dropped in without touching the DOS
  or engine layers.
- Until such an interface is documented and verified, the README marks
  networking **unimplemented** rather than stubbing silent success.

---

## 7. Milestone plan (mapped to the requested workflow)

1. **Phase 0 audit & memory plan** — this document. ✅
2. **Minimal native S40 build verified** — `hello` JAR/JAD + SDK checks
   pass (§5). ✅
3. **x86 bus + DOS/BIOS INT layer + interpreter with host test suite** —
   `rosetta/` with real `.COM` tests assembled from `rosetta/tests/asm`,
   asserting registers, memory and file effects (see `rosetta/README.md`).
4. **S40 HAL integration + JAR for RM-217, then JIT** — `rosetta/s40/`
   builds through the same `homebrew/build.sh` path; JIT lands only after the
   interpreter boots a shell and the tests are green, per the
   correctness-first requirement.
