# Rosetta host interpreter

The host harness runs 16-bit DOS programs using the Rosetta x86 interpreter
and DOS/BIOS implementation. An experimental S40 adapter and app are present,
but are not yet a complete or handset-validated port; see
[S40 status](s40/README.md). There is no operational x86-to-ARM JIT; the
[emitter experiment](jit/README.md) is not connected to execution. See
[Phase 0](docs/PHASE0.md) for the hardware investigation and architecture
decision.

## Host tests

From the repository root, run:

```sh
rosetta/tests/run_tests.sh
```

This builds the runner and guest test programs and checks their results. It
also tests A20 bus wrapping and isolation of guest memory from DOS SFT writes.
The A20 gate resets disabled; guest interfaces for enabling it are not yet
implemented.

## Build MS-DOS 4.00 COMMAND.COM under the interpreter

After building the runner with the test script, run:

```sh
rosetta/tests/build_cmdcom.sh
```

The script stages the original Microsoft sources and tools in the ignored
`rosetta/tests/build/cmdstage/` directory, builds the message index and message
files, assembles the modules, runs LINK with `command.lnk`, then runs EXE2BIN.
It checks that the resulting `command.com` is nonempty. To boot it and check
scripted `VER`, `DIR`, `TYPE`, `ECHO`, and `EXIT` against the text-mode screen,
run:

```sh
rosetta/tests/test_cmdcom.sh
```

The test creates a separate C: fixture and verifies both file contents and the
reported directory size. It is a smoke test, not a claim of complete DOS
compatibility. DOS extended attributes and extended open remain limited; this
is not a substitute for phone testing. The staged products are disposable and
are not checked into Git.
