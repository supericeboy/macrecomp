#!/usr/bin/env python3
"""Compare runtime/toolutil.c and sane.c with a real Macintosh ROM.

    rom_check.py <quadra 800 rom> <ram image> [-n CASES] [--seed N] [--system FILE] [name...]

The RAM image is physical memory of a Mac running that ROM (QEMU: `pmemsave 0 0x4000000
ram.bin` once the Finder is up), taken in 24-bit mode; it holds the trap tables. Every call
is made from the same random input to the ROM's routine in Unicorn and to ours, and the
results, the memory written, the stack pointer and the condition codes are compared. That
ROM does SANE on the 68040's floating-point unit, so Unicorn's model of it sets limits:
exception flags and the quotient of a remainder are not compared, NaNs count as equal
whatever their code and so do subnormal results (the model scales them as Intel does, by
half), infinity is only given with its top bit set, the comp format is left
out, numbers stay within single's range when the rounding precision is reduced, and
conversions that overflow an integer are not made (Apple's manual gives the least integer
for them, a 68040 the nearest) or in a direction other than nearest (this ROM ignores the
direction, the manual does not). Elementary functions are compared in units of the last
place; sines and powers are left out, because the ROM's need instructions the model has
wrong (it makes 3^2.5 nine). The
ROM is only called, never read. Bring your own; neither file belongs in this repository.

--system is the resource fork of the Mac's System file. The colour conversions are in its
PACK 12, not in the ROM, and are compared only with it.

Needs a C compiler and `pip install unicorn`.
"""
import argparse
import ctypes
import os
import random
import struct
import subprocess
import sys
import tempfile

from unicorn import *
from unicorn.m68k_const import *

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STOP, ARENA, STACK = 0xC3FFF0, 0xC20000, 0xC1F000
P = struct.pack


class Mac:
    def __init__(s, rom, ram):
        s.ram0=open(ram,'rb').read()[:0x1000000]; rom=open(rom,'rb').read()
        s.u=u=Uc(UC_ARCH_M68K,UC_MODE_BIG_ENDIAN); u.ctl_set_cpu_model(UC_CPU_M68K_M68040)
        s.ram0=s.ram0[:0x800000]+rom+s.ram0[0x900000:]      # the ROM's 24-bit address
        s.mem=ctypes.create_string_buffer(s.ram0,0x1000000); p=ctypes.addressof(s.mem); u.mem_map_ptr(0,0x1000000,UC_PROT_ALL,p)
        u.mem_map(0x40800000,0x100000); u.mem_write(0x40800000,rom); u.mem_map(0x50F00000,0x100000)
        s.bad=None
        def un(u,acc,a,n,v,_):                      # 24-bit Memory Manager: flags in the high byte of a pointer
            if a>>24 in (0x20,0x40,0x60,0x80,0xA0,0xC0,0xE0) and a>>20!=0x408: u.mem_map_ptr(a&0xFF000000,0x1000000,UC_PROT_ALL,p); return True
            s.bad=f'access {a:x} at {u.reg_read(UC_M68K_REG_PC):x}'; return False
        def intr(u,n,_):
            pc=u.reg_read(UC_M68K_REG_PC); sp=u.reg_read(UC_M68K_REG_A7); op=bytes(u.mem_read(pc,4))
            if n==4 and op[0]==0x4C and op[1]>>3 in (0,5) and (op[2]<<8|op[3])&0x0400:  # mul?.l <ea>,Dh:Dl -- Unicorn lacks it
                w=op[2]<<8|op[3]; D=lambda i: UC_M68K_REG_D0+i; h,l,k=w&7,w>>12&7,op[1]&7
                if op[1]>>3: a=int.from_bytes(u.mem_read(u.reg_read(UC_M68K_REG_A0+k)+int.from_bytes(u.mem_read(pc+4,2),'big',signed=True),4),'big'); pc+=2
                else: a=u.reg_read(D(k))&0xFFFFFFFF
                a,b=a,u.reg_read(D(l))&0xFFFFFFFF
                if w&0x0800: a-=(a>>31)<<32; b-=(b>>31)<<32
                r=a*b&0xFFFFFFFFFFFFFFFF; u.reg_write(D(h),r>>32); u.reg_write(D(l),r&0xFFFFFFFF)
                u.reg_write(UC_M68K_REG_SR,(u.reg_read(UC_M68K_REG_SR)&~15)|(8 if r>>63 else 0)|(4 if r==0 else 0)); u.reg_write(UC_M68K_REG_PC,pc+4); return
            if n==10:                                                   # A-line: through the ROM's own dispatcher
                sp-=8; u.mem_write(sp,struct.pack('>HIH',u.reg_read(UC_M68K_REG_SR)&0xFFFF,pc,0x28)); u.reg_write(UC_M68K_REG_A7,sp)
                u.reg_write(UC_M68K_REG_PC,struct.unpack('>I',u.mem_read(0x28,4))[0]); return
            if n==11 and op[0]==0xF4: u.reg_write(UC_M68K_REG_PC,pc+2); return      # cache flush
            s.bad=f'exception {n} pc {pc:x} {op.hex()}'; u.emu_stop()
        u.hook_add(UC_HOOK_MEM_UNMAPPED,un); u.hook_add(UC_HOOK_INTR,intr)
        s.a5=struct.unpack('>I',s.ram0[0x904:0x908])[0]
    def vec(s,w):
        a=0xE00+4*(w&0x3FF) if w&0x800 else 0x400+4*(w&0xFF)
        return struct.unpack('>I',s.u.mem_read(a,4))[0]
    def call(s,w,stack=b'',arena=b'',d0=0,d1=0,a0=0,a1=0,ret=0,fpstate=None,low=()):
        u=s.u; s.bad=None
        u.mem_write(ARENA,arena.ljust(0x400,b'\0'))
        for a,b in low: u.mem_write(a,b)
        sp=STACK-len(stack)-ret; u.mem_write(sp,stack+b'\x5a'*ret); sp-=4; u.mem_write(sp,struct.pack('>I',STOP))
        for r,v in ((UC_M68K_REG_SR,0x2000),(UC_M68K_REG_A7,sp),(UC_M68K_REG_A5,s.a5),(UC_M68K_REG_D0,d0),(UC_M68K_REG_D1,w if not w&0x800 else d1),(UC_M68K_REG_A0,a0),(UC_M68K_REG_A1,a1)): u.reg_write(r,v&0xFFFFFFFF)
        for i in range(2,8): u.reg_write(UC_M68K_REG_D0+i,0xD0D0D000+i)
        try: u.emu_start(s.vec(w),STOP,count=2000000)
        except UcError as e: s.bad=s.bad or str(e)
        if s.bad or u.reg_read(UC_M68K_REG_PC)!=STOP: return None
        e=u.reg_read(UC_M68K_REG_A7)
        sr=u.reg_read(UC_M68K_REG_SR)
        return dict(sp=e-(STACK-len(stack)-ret),out=bytes(u.mem_read(e,max(0,STACK-e))) if e<=STACK else b'',arena=bytes(u.mem_read(ARENA,0x400)),d0=u.reg_read(UC_M68K_REG_D0)&0xFFFFFFFF,a0=u.reg_read(UC_M68K_REG_A0)&0xFFFFFFFF,ccr=sr&31)

def add_pack12(mac, system):
    """Puts the colour package in memory and calls it there."""
    import macresources
    at, pack = 0xC40000, next(bytes(r.data) for r in macresources.parse_file(open(system, "rb").read())
                              if bytes(r.type) == b"PACK" and r.id == 12)
    mac.u.mem_write(at, pack)

    def skip(u, a, n, _):     # it finds and locks its own handle, but it is in no heap here
        if at <= a < at + len(pack) and int.from_bytes(u.mem_read(a, 2), "big") in (0xA128, 0xA029, 0xA02A):
            u.reg_write(UC_M68K_REG_PC, a + 2)
    mac.u.hook_add(UC_HOOK_CODE, skip, begin=at, end=at + len(pack))
    others = mac.vec
    mac.vec = lambda w: at if w == 0xA82E else others(w)


class State(ctypes.Structure):
    _fields_ = [("d", ctypes.c_uint32 * 8), ("a", ctypes.c_uint32 * 8), ("pc", ctypes.c_uint32), ("x", ctypes.c_int),
                ("n", ctypes.c_int), ("z", ctypes.c_int), ("v", ctypes.c_int), ("c", ctypes.c_int),
                ("mem", ctypes.c_void_p), ("memsize", ctypes.c_uint32)]


class Ours:
    def __init__(self, tmp, mac):
        src, lib = os.path.join(tmp, "x.c"), os.path.join(tmp, "x.so")
        with open(src, "w") as f:
            f.write('#include "macrecomp/m68k.h"\nM68K M; uint32_t g_watch_addr=MR_WATCH_OFF;\n'
                    "void mr_watch_hit(uint32_t a,uint32_t v){(void)a;(void)v;} void *state(void){ return &M; }\n")
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-shared", "-fPIC", "-I" + ROOT + "/include", src,
                        ROOT + "/runtime/toolutil.c", ROOT + "/runtime/sane.c", "-lm", "-o", lib], check=True)
        self.lib = ctypes.CDLL(lib)
        self.lib.state.restype = ctypes.POINTER(State)
        self.s, self.mac = self.lib.state().contents, mac
        self.mem = ctypes.create_string_buffer(mac.ram0, 0x1000000)
        self.s.mem, self.s.memsize = ctypes.addressof(self.mem), 0x1000000

    def poke(self, a, b): ctypes.memmove(ctypes.addressof(self.mem) + a, bytes(b), len(b))
    def peek(self, a, n): return self.mem[a:a + n]

    def call(self, w, stack=b"", arena=b"", d0=0, a0=0, a1=0, ret=0, low=()):
        s = self.s
        self.poke(ARENA, arena.ljust(0x400, b"\0"))
        for a, b in low: self.poke(a, b)
        sp = STACK - len(stack) - ret
        self.poke(sp, stack + b"\x5a" * ret)
        for i in range(8): s.d[i], s.a[i] = 0xD0D0D000 + i, 0
        s.d[0], s.a[0], s.a[1], s.a[5], s.a[7] = d0 & 0xFFFFFFFF, a0, a1, self.mac.a5, sp
        s.x = s.n = s.z = s.v = s.c = 0
        if not self.lib.tu_trap(w): return None
        e = s.a[7]
        return dict(sp=e - sp, out=self.peek(e, max(0, STACK - e)), arena=self.peek(ARENA, 0x400), d0=s.d[0], a0=s.a[0],
                    ccr=s.x << 4 | s.n << 3 | s.z << 2 | s.v << 1 | s.c)


FORMATS = {0: 10, 1: 8, 2: 4, 4: 2, 5: 4}


def numbers(r):
    long_ = lambda: r.choice((r.randrange(-2**31 + 1, 2**31), r.randrange(-2**31 + 1, 2**31), r.randrange(-2**17, 2**17), r.randrange(-9, 10)))
    word = lambda: r.choice((r.randrange(-2**15, 2**15), r.randrange(-9, 10)))
    return long_, word


def extended(r, narrow=False):
    k = r.random()
    s = r.getrandbits(1) << 15
    if k < .05: return P(">HQ", s, 0)
    if k < .08: return P(">HQ", s | 0x7FFF, 1 << 63)
    if k < .11: return P(">HQ", s | 0x7FFF, 1 << 62 | r.randrange(1, 40) << 48)
    if k < .30:
        v = r.choice((r.randrange(1, 20), r.randrange(1, 70000), r.getrandbits(40) + 1)); e = v.bit_length()
        return P(">HQ", s | 16383 + e - 1 - r.choice((0, 0, 1, 2)), v << 64 - e)
    if narrow: return P(">HQ", s | 16383 + r.randrange(-25, 25), 1 << 63 | r.getrandbits(63))
    if k < .85: return P(">HQ", s | 16383 + r.randrange(-70, 70), 1 << 63 | r.getrandbits(63))
    return P(">HQ", s | r.randrange(1, 0x7FFF), 1 << 63 | r.getrandbits(63))


def in_format(r, f, narrow=False):
    if f == 0: return extended(r, narrow)
    if narrow and f < 3: return P(">d" if f == 1 else ">f", r.uniform(-9, 9))
    if f == 1: return P(">d", r.choice((r.uniform(-9, 9), r.uniform(-1e9, 1e9), 0.0, -0.0, 5e-324, 1e308, float(r.randrange(-99, 99)))))
    if f == 2: return P(">f", r.choice((r.uniform(-9, 9), r.uniform(-1e9, 1e9), 0.0, 1e-45, 3e38, float(r.randrange(-99, 99)))))
    n = FORMATS[f] * 8
    v = r.choice((r.randrange(-2**(n - 1) + 1, 2**(n - 1)), r.randrange(-99, 99)))
    return v.to_bytes(n // 8, "big", signed=True)


def cases(r, qd):
    """name -> (function making the arguments of one call, what to compare)"""
    long_, word = numbers(r)
    two = lambda w: lambda: dict(w=w, stack=P(">ii", long_(), long_()), ret=4)
    text = lambda n: bytes(r.choice(b"aAbBzZ` 019-+\x80\x8a\x88\xcb\xca\xd8\xbf\xae") if r.random() < .7 else r.randrange(256) for _ in range(n))
    env = lambda: r.choice((0, 0, 0, 0x2000, 0x4000, 0x6000, 0x20, 0x40))

    def compare(w):
        a = text(r.randrange(6)); b = r.choice((a, a.upper(), a.lower(), text(len(a)), text(r.randrange(6))))
        return dict(w=w, arena=a.ljust(16, b"\0") + b, d0=len(a) << 16 | len(b), a0=ARENA, a1=ARENA + 16)

    def arithmetic(op):
        f, e = r.choice(list(FORMATS)), env()
        return dict(w=0xA9EB, stack=P(">HII", f << 11 | op, ARENA + 16, ARENA), env=e,
                    arena=in_format(r, f, e & 0x60).ljust(16, b"\0") + extended(r, e & 0x60))

    def convert():
        f, e = r.choice(list(FORMATS)), env()
        if f in (4, 5): e &= 0x60
        x = extended(r, e & 0x60)
        while f in (4, 5) and (int.from_bytes(x[:2], "big") & 0x7FFF) >= 16383 + (14 if f == 4 else 30): x = extended(r, True)
        return dict(w=0xA9EB, stack=P(">HII", f << 11 | 0x10, ARENA + 16, ARENA), arena=x, env=e)

    def one(w, op):
        e = env()
        return dict(w=w, stack=P(">HI", op, ARENA), arena=extended(r, e & 0x60), env=e)

    def time():
        body = bytearray(32)
        body[10], body[11] = r.choice((0, 1, 2, 255)), r.randrange(8) << 5
        body[12:20], body[20], body[21:29] = b" AM\0 pm\0", 58, b"a\0ccwxyz"
        a = bytearray(0x200)
        a[0x100:0x104], a[0x110:0x130] = P(">I", ARENA + 0x110), body
        return dict(w=0xA9ED, stack=P(">HIIHI", 0x10, ARENA + 0x100, ARENA, r.choice((0, 0x100)), r.getrandbits(32)), arena=bytes(a))

    def date():
        d = [r.randrange(1904, 2040), r.randrange(1, 13), r.randrange(1, 32), r.randrange(24), r.randrange(60), r.randrange(60), 0]
        if r.random() < .3: d[2:6] = [v + r.randrange(-3, 40) for v in d[2:6]]
        return dict(w=0xA9C7, arena=P(">7h", *d), a0=ARENA)

    digits = lambda: (r.choice((b"", b"", b"-", b"+")) + b"%d" % r.getrandbits(r.randrange(1, 40)))
    out, state = ("sp", "out", "arena"), ("sp", "number")
    t = {
        "FixMul": (two(0xA868), out), "FixDiv": (two(0xA84D), out), "FracMul": (two(0xA84A), out), "FracDiv": (two(0xA84B), out),
        "FixRatio": (lambda: dict(w=0xA869, stack=P(">hh", r.choice((word(), 0)) if r.random() < .05 else word() or 1, word()), ret=4), out),
        "FixRound": (lambda: dict(w=0xA86C, stack=P(">i", long_()), ret=2), out),
        "LongMul": (lambda: dict(w=0xA867, stack=P(">Iii", ARENA, long_(), long_())), ("sp", "arena")),
        "Random": (lambda: dict(w=0xA861, ret=2, low=[(qd - 126, P(">I", r.randrange(1, 2**31)))]), out),
        "CmpString": (lambda: compare(r.choice((0xA03C, 0xA23C, 0xA43C, 0xA63C))), ("sp", "d0", "arena")),
        "UprString": (lambda: dict(w=r.choice((0xA054, 0xA254)), arena=text(40), d0=40, a0=ARENA), ("sp", "arena")),
        "NumToString": (lambda: dict(w=0xA9EE, stack=P(">H", 0), d0=long_(), a0=ARENA), ("sp", "arena")),
        "StringToNum": (lambda: (lambda s: dict(w=0xA9EE, stack=P(">H", 1), arena=bytes([len(s)]) + s, a0=ARENA))(digits()), ("sp", "d0")),
        "SecondsToDate": (lambda: dict(w=0xA9C6, d0=r.getrandbits(32), a0=ARENA), ("sp", "arena")),
        "DateToSeconds": (date, ("sp", "d0")), "IUTimePString": (time, ("sp", "arena")),
        "FCMP": (lambda: arithmetic(8), ("sp", "ccr")), "FREM": (lambda: arithmetic(0x0C), state),
        "FX2": (convert, state), "FZ2X": (lambda: arithmetic(0x0E), state),
    }
    part = lambda: r.choice((r.randrange(65536), r.randrange(256) * 257, r.randrange(9), 0, 65535))
    for name, op in (("RGB2HSV", 8), ("HSV2RGB", 7)):
        t[name] = (lambda op=op: dict(w=0xA82E, stack=P(">HII", op, ARENA + 16, ARENA), arena=P(">HHH", part(), part(), part())), ("sp", "arena"))
    for name, op in (("FADD", 0), ("FSUB", 2), ("FMUL", 4), ("FDIV", 6)): t[name] = (lambda op=op: arithmetic(op), state)
    for name, op in (("FSQRT", 0x12), ("FRINT", 0x14), ("FTINT", 0x16), ("FNEG", 0x0D), ("FABS", 0x0F)): t[name] = (lambda op=op: one(0xA9EB, op), state)
    return t


def number(arena, at, stack):
    """The operand after the call, with NaNs made alike and infinity's top bit clear."""
    op = int.from_bytes(stack[:2], "big")
    f = op >> 11 & 7 if op & 0xFF == 0x10 else 0
    b = arena[at:at + FORMATS[f]]
    if f == 0 and len(b) == 10:
        e, m = struct.unpack(">HQ", b)
        if not e & 0x7FFF and 0 < m < 1 << 63: return b"subnormal"
        if e & 0x7FFF == 0x7FFF: return b"NaN" if m << 1 & (1 << 64) - 1 else P(">HQ", e, 0)
    if f == 1 and b[:1] in (b"\x7f", b"\xff") and b[1] >= 0xF0 and (b[1] > 0xF0 or any(b[2:])): return b"NaN"
    if f == 2 and b[:1] in (b"\x7f", b"\xff") and b[1] >= 0x80 and (b[1] > 0x80 or any(b[2:])): return b"NaN"
    return b


def run(m, k, env):
    """One call; SANE calls between setting the environment and reading it back."""
    if env is None: return m.call(**k)
    m.call(0xA9EB, P(">HI", 1, ARENA), P(">H", env))
    r = m.call(**k)
    e = m.call(0xA9EB, P(">HI", 3, ARENA))
    if r: r["env"] = e["arena"][:2] if e else b""
    return r


def elementary(mac, ours, r, n):
    import math
    for name, op, low, high in (("ln", 0, 1e-3, 1e3), ("exp", 8, -20, 20), ("atan", 0x1E, -9, 9)):
        worst = 0
        for _ in range(n):
            x = P(">d", r.uniform(low, high))
            m, e = math.frexp(struct.unpack(">d", x)[0])
            x = P(">HQ", (m < 0) << 15 | 16382 + e, int(abs(m) * 2**64))
            k = dict(w=0xA9EC, stack=P(">HI", op, ARENA), arena=x)
            a, b = [run(q, k, 0) for q in (mac, ours)]      # not in the environment of the last case
            if not a or not b: worst = None; break
            v = [int.from_bytes(q["arena"][:10], "big") for q in (a, b)]
            worst = max(worst, abs((v[0] & (1 << 79) - 1) - (v[1] & (1 << 79) - 1)))
        print(f"{name:14} " + ("not run" if worst is None else f"within {worst} units of the last place"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("rom")
    ap.add_argument("ram")
    ap.add_argument("only", nargs="*")
    ap.add_argument("--system")
    ap.add_argument("-n", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    mac, failed = Mac(a.rom, a.ram), 0
    if a.system: add_pack12(mac, a.system)
    qd = struct.unpack(">I", mac.ram0[mac.a5:mac.a5 + 4])[0]
    with tempfile.TemporaryDirectory() as tmp:
        ours = Ours(tmp, mac)
        for name, (make, what) in cases(random.Random(a.seed), qd).items():
            if (a.only and name not in a.only) or ("HSV" in name and not a.system): continue
            bad, first, ran = 0, None, 0
            for _ in range(a.n):
                k = make()
                e = k.pop("env", None)
                x, y = [run(m, k, e) for m in (mac, ours)]
                if x is None: first = first or f"ROM: {mac.bad}"; continue
                ran += 1
                y = y or {}
                if "number" in what:
                    at = 16 if len(k["stack"]) == 10 else 0
                    for q in (x, y): q["number"] = number(q.get("arena", b""), at, k["stack"])
                diff = [w for w in what if x[w] != y.get(w)]
                if diff:
                    bad += 1
                    if bad == 1:
                        show = lambda v: v[:40].hex() if isinstance(v, bytes) else hex(v or 0)
                        first = "; ".join(f"{w}: ROM {show(x[w])} ours {show(y.get(w, b''))}" for w in diff[:2]) + \
                                f"  [stack {k.get('stack', b'').hex()} arena {k.get('arena', b'')[:26].hex()} d0 {k.get('d0', 0):x} env {e or 0:x}]"
            failed += bool(bad or not ran)
            print(f"{name:14} {ran - bad}/{ran}" + (f"  {first}" if first else ""))
        if not a.only or "Elems" in a.only: elementary(mac, ours, random.Random(a.seed), a.n)
    return failed > 0


if __name__ == "__main__":
    sys.exit(main())
