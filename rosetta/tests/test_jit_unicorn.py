#!/usr/bin/env python3
"""Compare experimental emitted effects with x86_step on Unicorn ARM926.

Requires a C compiler and the optional `unicorn` Python package. This does not
exercise an integrated JIT, code cache, SMC invalidation or the phone firmware.
"""
import ctypes as C
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import UC_CPU_ARM_926, UC_ARM_REG_R0, UC_ARM_REG_LR

ROOT = Path(__file__).resolve().parents[2]
U8, U16, U32, U64 = C.c_uint8, C.c_uint16, C.c_uint32, C.c_uint64

with tempfile.TemporaryDirectory() as tmp:
    lib = Path(tmp) / "jit-test.so"
    subprocess.run([os.environ.get("CC", "gcc"), "-shared", "-fPIC", "-std=c11",
                    "-O2", "-DROSETTA_JIT", "-o", str(lib),
                    str(ROOT / "rosetta/jit/armv5.c"),
                    str(ROOT / "rosetta/cpu/x86.c"),
                    str(ROOT / "rosetta/tests/jit_reference.c")], check=True)
    dll = C.CDLL(str(lib))
    emit = dll.rosetta_armv5_emit_one
    emit.argtypes = [C.POINTER(U8), C.c_size_t, C.POINTER(U32), C.c_size_t, C.POINTER(C.c_size_t)]
    emit.restype = C.c_size_t
    reference = dll.jit_reference
    reference.argtypes = [C.POINTER(U8), C.POINTER(U16), C.POINTER(U16),
                          C.POINTER(U32), C.POINTER(U16), C.POINTER(U64)]
    reference.restype = C.c_int
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_926)
    uc.mem_map(0x1000, 0x2000)
    rng = random.Random(0x6300)
    for case in range(1000):
        code = [0x90 if case % 13 == 0 else 0xb8 + (case % 8),
                rng.randrange(256), rng.randrange(256)]
        guest = (U8 * 3)(*code)
        old = (U16 * 8)(*(rng.randrange(65536) for _ in range(8)))
        expected = (U16 * 8)()
        flags = U32(rng.randrange(0x10000)); old_flags = flags.value
        ip, retired, consumed = U16(), U64(), C.c_size_t()
        assert reference(guest, old, expected, C.byref(flags), C.byref(ip), C.byref(retired)) == 0
        arm = (U32 * 4)()
        count = emit(guest, 3, arm, 4, C.byref(consumed))
        assert count and ip.value == 0x100 + consumed.value and retired.value == 1
        assert flags.value == old_flags
        data = struct.pack("<8H", *old)
        uc.mem_write(0x2000, data)
        uc.mem_write(0x1000, struct.pack("<" + "I" * count, *arm[:count]))
        uc.ctl_remove_cache(0x1000, 0x1010)
        uc.reg_write(UC_ARM_REG_R0, 0x2000)
        uc.reg_write(UC_ARM_REG_LR, 0x1ff0)
        uc.emu_start(0x1000, 0x1ff0, count=8)
        assert list(struct.unpack("<8H", uc.mem_read(0x2000, 16))) == list(expected), case
    print("PASS 1000 ARM926 emitter effects vs x86 interpreter (Unicorn)")
