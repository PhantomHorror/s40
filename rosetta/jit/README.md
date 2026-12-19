# ARMv5 JIT research (not integrated)

`armv5.c` is a disabled-by-default emitter experiment, enabled in its tests
with `ROSETTA_JIT`. It emits A32 register effects for **one** unprefixed x86
`MOV r16,imm16` or `NOP`. It is not linked into the app, does not dispatch,
execute blocks, maintain guest IP/flags/instruction accounting, or accelerate
DOS. All builds and runs still use the interpreter. Unsupported and truncated
input is rejected without modifying the output buffer. The emitter's `strh`
target is an aligned host register array; it never accesses guest memory.

`bash rosetta/tests/run_tests.sh` checks encodings and rejection paths. With
Python Unicorn installed, run `python3 rosetta/tests/test_jit_unicorn.py` for
1,000 register-effect comparisons against `x86_step` on an ARM926 emulator.
This is **not** a .COM/.EXE execution test through a JIT, a cache/SMC test,
QEMU verification, executable-memory test, or hardware verification.

Before enabling any execution:

* Design an explicit opt-in dispatcher that safely falls back to `x86_step`,
  preserves interrupt/flag/budget/stop semantics and handles IP wrapping, A20,
  prefixes and faults. The experiment deliberately does not do these things.
* Allocate a bounded code cache only after proving executable permissions and
  availability of a correct clean-D/invalidate-I operation on the device.
  The loader's allocation/budget settings do not prove that 1–1.5 MiB more is
  available; allocation failure must retain the interpreter.
* Track all guest memory writes, including the direct DMA-like DOS reads, file
  loading and INT 13h paths, not only `x86_write8`. Invalidate every block
  covering changed guest pages, including aliases/cross-page blocks and A20
  changes, before redispatch. Handle wrap and cache eviction safely.
* Synchronize the complete emitted/overwritten executable ranges before use;
  never treat an absent cache-sync callback as sufficient on the ARM phone.
  The current S40 wrapper can silently no-op when its descriptor is missing,
  so a non-null HAL callback alone is not evidence that synchronization works.
  Changing metadata alone is not a substitute for syncing modified code.
* Add differential tests covering flags, faults, unaligned guest accesses,
  SMC, page and cache boundaries, eviction, reset and failed allocation;
  compare complete `.COM`/`.EXE` programs against the interpreter under ARM
  emulation, then independently test on the actual handset.
