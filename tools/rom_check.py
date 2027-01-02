#!/usr/bin/env python3
"""Compare the runtime's Toolbox routines with a real Macintosh ROM.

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

--fonts is a folder of font files' resource forks (*.rsrc, FOND and NFNT); text is only
compared with it.

Drawing is compared pixel by pixel: the ROM draws into a bitmap in memory, in an old or a
colour port of any depth with random regions, pen, patterns and colours, and so do we from
a copy of the same memory. The top bit of a 16-bit pixel is not compared.

Windows are compared on a screen in memory, with --system and --fonts: after a call on a
few random windows, the list of them, their regions and every pixel have to be the same.
Menus likewise, except for the two that the system adds to the bar; while the mouse is down
the screen is compared just before the button goes up as well. Dialogs are compared at every
event they ask for; what is not ours is the ROM's on both sides.
Lists are compared with the System file's package, text being edited with the ROM's TextEdit.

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
STOP, ARENA, STACK = 0xC3FFF0, 0xC20000, 0        # the stack is the Mac's own (Mac.__init__)
P = struct.pack


class Mac:
    def __init__(s, rom, ram, mem=None):
        s.ram0=open(ram,'rb').read()[:0x1000000]; rom=open(rom,'rb').read()
        s.u=u=Uc(UC_ARCH_M68K,UC_MODE_BIG_ENDIAN); u.ctl_set_cpu_model(UC_CPU_M68K_M68040)
        s.ram0=s.ram0[:0x800000]+rom+s.ram0[0x900000:]      # the ROM's 24-bit address
        s.mem=mem or ctypes.create_string_buffer(s.ram0,0x1000000); p=ctypes.addressof(s.mem); u.mem_map_ptr(0,0x1000000,UC_PROT_ALL,p)
        u.mem_map_ptr(0xFC000000,0x100000,UC_PROT_ALL,p+0xC00000)     # slot C, where STACK and ARENA are, in 32-bit form
        u.mem_map(0x40800000,0x100000); u.mem_write(0x40800000,rom); u.mem_map(0x50F00000,0x100000)
        global STACK
        STACK=struct.unpack('>I',s.ram0[0x908:0x90C])[0]-0x100          # CurStackBase
        s.bad=None
        def un(u,acc,a,n,v,_):                      # 24-bit Memory Manager: flags in the high byte of a pointer
            if a>>24 in (*range(1,16),0x20,0x40,0x60,0x80,0xA0,0xC0,0xE0) and a>>20!=0x408:     # or a window's variation
                u.mem_map_ptr(a&0xFF000000,0x800000 if a>>24==0x40 else 0x1000000,UC_PROT_ALL,p); return True
            s.bad=f'access {a:x} at {u.reg_read(UC_M68K_REG_PC):x}'; return False
        def intr(u,n,_):
            pc=u.reg_read(UC_M68K_REG_PC); sp=u.reg_read(UC_M68K_REG_A7); op=bytes(u.mem_read(pc,4))
            if n==4 and op[0]==0x4C and op[1]>>3==8 and (op[2]<<8|op[3])&0x0400:         # div?.l Dn,Dr:Dq, 64 bits by 32
                w=op[2]<<8|op[3]; D=lambda i: UC_M68K_REG_D0+i; q,h=w>>12&7,w&7; b=u.reg_read(D(op[1]&7))&0xFFFFFFFF
                a=(u.reg_read(D(h))&0xFFFFFFFF)<<32|u.reg_read(D(q))&0xFFFFFFFF
                if w&0x800: a-=(a>>63)<<64; b-=(b>>31)<<32
                if b:
                    k=abs(a)//abs(b)*(1 if (a<0)==(b<0) else -1); lo,hi=(-2**31,2**31) if w&0x800 else (0,2**32)
                    sr=u.reg_read(UC_M68K_REG_SR)&~15
                    if lo<=k<hi: u.reg_write(D(h),(a-k*b)&0xFFFFFFFF); u.reg_write(D(q),k&0xFFFFFFFF); sr|=(k<0)<<3|(k==0)<<2
                    else: sr|=2
                    u.reg_write(UC_M68K_REG_SR,sr); u.reg_write(UC_M68K_REG_PC,pc+4); return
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
            if n==11 and op[0]==0xF5 and op[2:]==b"\x4e\x7a":                   # ptest (An) ; movec mmusr,Rn: all is mapped as is
                ext=int.from_bytes(u.mem_read(pc+4,2),'big')
                if ext&0xFFF==0x805:
                    u.reg_write((UC_M68K_REG_A0 if ext>>15 else UC_M68K_REG_D0)+(ext>>12&7),u.reg_read(UC_M68K_REG_A0+(op[1]&7))&0xFFFFF000|1)
                    u.reg_write(UC_M68K_REG_PC,pc+6); return
            if n==11 and op[0]==0xF6 and op[1]<0x28:                               # move16: 16 bytes, aligned
                k=UC_M68K_REG_A0+(op[1]&7); form=op[1]>>3
                if form==4:
                    to=UC_M68K_REG_A0+(op[2]>>4&7); a,b=u.reg_read(k)&0xFFFFFFFF,u.reg_read(to)&0xFFFFFFFF
                    u.reg_write(k,a+16)
                    if to!=k: u.reg_write(to,b+16)
                    size=4
                else:
                    a=u.reg_read(k)&0xFFFFFFFF; b=int.from_bytes(u.mem_read(pc+2,4),'big')
                    if form<2: u.reg_write(k,a+16)
                    if form&1: a,b=b,a
                    size=6
                u.mem_write(b&~15,bytes(u.mem_read(a&~15,16))); u.reg_write(UC_M68K_REG_PC,pc+size); return
            if n==11 and (op[0]==0xF4 or op[0]==0xF5 and op[1]<0x20): u.reg_write(UC_M68K_REG_PC,pc+2); return      # cache flush
            s.bad=f'exception {n} pc {pc:x} {op.hex()}'; u.emu_stop()
        def mmu(u,a,n,_):                           # SwapMMUMode loads the MMU: leave it off, both address maps are there
            if bytes(u.mem_read(a,2))==b"\x4e\x7b" and u.mem_read(a+2,2)[1] in (3,4,5,6,7) or u.mem_read(a,2)[0]==0x4e and u.mem_read(a+1,1)[0]==0x7b and u.mem_read(a+2,2)[0]&15==8:
                u.reg_write(UC_M68K_REG_PC,a+4)
        u.hook_add(UC_HOOK_CODE,mmu,begin=0x40803E00,end=0x40804100)
        u.hook_add(UC_HOOK_MEM_UNMAPPED,un); u.hook_add(UC_HOOK_INTR,intr)
        s.a5=struct.unpack('>I',s.ram0[0x904:0x908])[0]
    def vec(s,w):
        a=0xE00+4*(w&0x3FF) if w&0x800 else 0x400+4*(w&0xFF)
        return struct.unpack('>I',s.u.mem_read(a,4))[0]
    limit=2000000; held=None
    def call(s,w,stack=b'',arena=b'',d0=0,d1=0,a0=0,a1=0,ret=0,fpstate=None,low=()):
        u=s.u; s.bad=None
        u.mem_write(ARENA,arena.ljust(0x400,b'\0'))
        for a,b in low: u.mem_write(a,b)
        sp=STACK-len(stack)-ret; u.mem_write(sp,stack+b'\x5a'*ret); sp-=4; u.mem_write(sp,struct.pack('>I',STOP))
        for r,v in ((UC_M68K_REG_SR,0x2000),(UC_M68K_REG_A7,sp),(UC_M68K_REG_A5,s.a5),(UC_M68K_REG_D0,d0),(UC_M68K_REG_D1,w if not w&0x800 else d1),(UC_M68K_REG_A0,a0),(UC_M68K_REG_A1,a1)): u.reg_write(r,v&0xFFFFFFFF)
        for i in range(2,8): u.reg_write(UC_M68K_REG_D0+i,0xD0D0D000+i)
        try: u.emu_start(s.vec(w),STOP,count=s.limit)
        except UcError as e: s.bad=s.bad or str(e)
        if s.bad or u.reg_read(UC_M68K_REG_PC)!=STOP: return None
        e=u.reg_read(UC_M68K_REG_A7)
        sr=u.reg_read(UC_M68K_REG_SR)
        return dict(sp=e-(STACK-len(stack)-ret),out=bytes(u.mem_read(e,max(0,STACK-e))) if e<=STACK else b'',arena=bytes(u.mem_read(ARENA,0x400)),d0=u.reg_read(UC_M68K_REG_D0)&0xFFFFFFFF,a0=u.reg_read(UC_M68K_REG_A0)&0xFFFFFFFF,ccr=sr&31)

def add_pack(mac, system, number=12, word=0xA82E, at=0xC40000):
    """Puts a package, colours or lists, in memory and calls it there."""
    import macresources
    pack = next(bytes(r.data) for r in macresources.parse_file(open(system, "rb").read()) if bytes(r.type) == b"PACK" and r.id == number)
    mac.u.mem_write(at, pack)

    def skip(u, a, n, _):     # it finds and locks its own handle, but it is in no heap here
        if at <= a < at + len(pack) and int.from_bytes(u.mem_read(a, 2), "big") in (0xA128, 0xA029, 0xA02A):
            u.reg_write(UC_M68K_REG_PC, a + 2)
    mac.u.hook_add(UC_HOOK_CODE, skip, begin=at, end=at + len(pack))
    others = mac.vec
    mac.vec = lambda w: at if w == word else others(w)


class Fonts:
    """Font resources in the ROM's heap, given to it in place of its Resource Manager's."""
    def __init__(self, mac, folder, wanted):
        import glob
        import macresources
        self.have = {}
        for path in sorted(glob.glob(os.path.join(folder, "*.rsrc"))):
            all_ = {(bytes(q.type), q.id): bytes(q.data) for q in macresources.parse_file(open(path, "rb").read())}
            for (kind, fam), fond in [q for q in all_.items() if q[0][0] == b"FOND"]:
                keep, n = [], struct.unpack(">h", fond[52:54])[0] + 1
                for i in range(n):
                    size, _, rid = struct.unpack(">3h", fond[54 + 6 * i:60 + 6 * i])
                    if (fam, size) in wanted and (b"NFNT", rid) in all_:
                        keep.append((b"NFNT", rid))
                if not keep: continue
                for k in [(kind, fam)] + keep: self.have[k] = self.load(mac, all_[k])
        at = {mac.vec(w): w for w in (0xA9A0, 0xA9A2, 0xA9A4, 0xA9A6, 0xA9A7)}

        def hook(u, a, n, _):
            w = at.get(a)
            if not w: return
            sp = u.reg_read(UC_M68K_REG_A7)
            back, args = struct.unpack(">I", u.mem_read(sp, 4))[0], sp + 4
            if w == 0xA9A0:
                rid, kind = struct.unpack(">h4s", u.mem_read(args, 6))
                if kind not in (b"FOND", b"NFNT", b"FONT", b"sfnt"): return
                h, args = self.have.get((kind, rid), 0), args + 6
                u.mem_write(args, P(">I", h)); u.mem_write(0xA60, P(">h", 0 if h else -192))
            else:
                h = struct.unpack(">I", u.mem_read(args + (2 if w == 0xA9A7 else 0), 4))[0]
                if h not in self.have.values(): return
                args += 6 if w == 0xA9A7 else 4
                if w in (0xA9A4, 0xA9A6): u.mem_write(args, bytes(2))
                u.mem_write(0xA60, bytes(2))
            u.reg_write(UC_M68K_REG_A7, args); u.reg_write(UC_M68K_REG_PC, back)
        self.hook = lambda mac: [mac.u.hook_add(UC_HOOK_CODE, hook, begin=a, end=a) for a in at]
        self.hook(mac)
        mac.call(0xA854, d0=12, ret=2)                      # FlushFonts: forget those of the running Mac

    def load(self, mac, data):
        h = mac.call(0xA122, d0=len(data))["a0"]
        mac.u.mem_write(struct.unpack(">I", mac.u.mem_read(h, 4))[0] & 0xFFFFFF, data)
        return h


class Resources:
    """Resources of the System file in the ROM's heap, given in place of its Resource Manager's."""
    def __init__(self, mac, system, wanted):
        import macresources
        self.data = {(bytes(q.type), q.id): bytes(q.data) for q in macresources.parse_file(open(system, "rb").read())}
        self.have, asked = {}, getattr(mac, "asked", set())
        self.asked = mac.asked = asked
        shared = mac.shared = getattr(mac, "shared", {})
        for k, v in self.data.items():
            if wanted(*k) and k in shared: self.have[k] = shared[k]         # another set has it already
            elif wanted(*k):
                h = mac.call(0xA122, d0=len(v))["a0"]
                mac.u.mem_write(struct.unpack(">I", mac.u.mem_read(h, 4))[0] & 0xFFFFFF, v)
                self.have[k] = h
                if k[0] in (b"WDEF", b"CDEF", b"LDEF"): mac.call(0xA029, a0=h)         # as the system's are

        def hook(u, a, n, _):
            sp = u.reg_read(UC_M68K_REG_A7)
            rid, kind = struct.unpack(">h4s", u.mem_read(sp + 4, 6))
            asked.add((kind, rid))
            if (kind, rid) not in shared: return
            back = struct.unpack(">I", u.mem_read(sp, 4))[0]
            u.mem_write(sp + 10, P(">I", shared[kind, rid])); u.mem_write(0xA60, bytes(2))
            u.reg_write(UC_M68K_REG_A7, sp + 10); u.reg_write(UC_M68K_REG_PC, back)

        def release(u, a, n, _):        # they stay
            sp = u.reg_read(UC_M68K_REG_A7)
            back, h = struct.unpack(">II", u.mem_read(sp, 8))
            if h in shared.values(): u.reg_write(UC_M68K_REG_A7, sp + 8); u.reg_write(UC_M68K_REG_PC, back)

        def dispose(u, a, n, _):        # GetCTable would have given a copy
            if u.reg_read(UC_M68K_REG_A0) & 0xFFFFFFFF not in shared.values(): return
            sp = u.reg_read(UC_M68K_REG_A7)
            u.reg_write(UC_M68K_REG_D0, 0); u.reg_write(UC_M68K_REG_A7, sp + 4); u.reg_write(UC_M68K_REG_PC, struct.unpack(">I", u.mem_read(sp, 4))[0])
        entries = [(mac.vec(w), f) for w, f in ((0xA9A0, hook), (0xA9A3, release), (0xA023, dispose))]
        self.hook = lambda mac: [mac.u.hook_add(UC_HOOK_CODE, f, begin=a, end=a) for a, f in entries]
        if not shared: self.hook(mac)           # one set of hooks is for all
        shared.update(self.have)
        mac.u.ctl_flush_tb()

    def add(self, mac, kind, rid, h): self.have[kind, rid] = mac.shared[kind, rid] = h


class State(ctypes.Structure):
    _fields_ = [("d", ctypes.c_uint32 * 8), ("a", ctypes.c_uint32 * 8), ("pc", ctypes.c_uint32), ("x", ctypes.c_int),
                ("n", ctypes.c_int), ("z", ctypes.c_int), ("v", ctypes.c_int), ("c", ctypes.c_int),
                ("mem", ctypes.c_void_p), ("memsize", ctypes.c_uint32)]


# The Memory Manager and the rest of the Toolbox that our routines call.
HOST = r"""
/* With `other` set, what is not ours is done by the ROM in the same memory. */
#include <setjmp.h>
int gave_up; static jmp_buf out;
static void (*other)(uint16_t), (*other_call)(uint32_t);
void set_other(void (*a)(uint16_t), void (*b)(uint32_t)) { other = a; other_call = b; }
static uint32_t ask(uint16_t w, uint32_t d0, uint32_t a0, int reg) { const M68K s = M; M.d[0] = d0; M.a[0] = a0; other(w); if (gave_up) longjmp(out, 1); const uint32_t r = reg ? M.a[0] : M.d[0]; M = s; return r; }
static int busy[64], last; static uint32_t big, big_size;
static uint32_t block(void) { for (int i = 1; i <= 64; i++) { int k = (last + i) % 64; if (!busy[k]) { busy[last = k] = 1; return k; } } last = (last + 1) % 64; return last; }
void handles_reset(void) { for (int i = 0; i < 64; i++) busy[i] = 0; }
uint32_t mr_handle_new(uint32_t n) { if (other) return ask(0xA122, n, 0, 1); uint32_t k = block(), h = 0xD00000 + 4 * k; m68k_w32(h, 0xD01000 + 0x8000 * k); return h; }
int mr_handle_resize(uint32_t h, uint32_t n)
{
    if (other) return h && !ask(0xA024, n, h, 0);
    if (h && (h & 0xFFFFFF) < 0xD00000) {
        uint32_t to = 0xD01000 + 0x8000 * block(), at = m68k_r32(h);
        for (uint32_t i = 0; i < n; i += 2) m68k_w16(to + i, m68k_r16(at + i));
        m68k_w32(h, to);
    }
    return h && n <= 0x8000;
}
void mr_handle_dispose(uint32_t h) { if (other) ask(0xA023, 0, h, 0); else if (h >= 0xD00000 && h < 0xD00100) busy[(h - 0xD00000) / 4] = 0; }
void set_size(uint32_t h, uint32_t n) { big = h; big_size = n; }
uint32_t mr_handle_size(uint32_t h) { return other ? h ? ask(0xA025, 0, h, 0) : 0 : h == big ? big_size : 8; }
uint32_t mr_pointer_new(uint32_t n) { return other ? ask(0xA11E, n, 0, 1) : 0xF80000; }
void mr_pointer_dispose(uint32_t p) { if (other) ask(0xA01F, 0, p, 0); }
int mr_window_style(uint32_t d) { (void)d; return 0; } int mr_menu_is_standard(uint32_t d) { (void)d; return 1; }
uint32_t scroll_bars; int mr_control_style(uint32_t d) { return (d & 0xFFFFFF) == scroll_bars; }
int own_palettes; void pm_front_changed(void), pm_window_closed(uint32_t);
void mr_front_changed(void) { if (own_palettes) pm_front_changed(); } void mr_window_closed(uint32_t w) { if (own_palettes) pm_window_closed(w); } void mr_call(uint32_t p) { if (other) { other_call(p); if (gave_up) longjmp(out, 1); } }
int tu_trap(uint16_t), rg_trap(uint16_t), dr_trap(uint16_t), cl_trap(uint16_t), tx_trap(uint16_t), wm_trap(uint16_t), mm_trap(uint16_t), cm_trap(uint16_t), dm_trap(uint16_t), lm_trap(uint16_t), te_trap(uint16_t), pm_trap(uint16_t), pt_trap(uint16_t);
int toolbox_missing, mouse_points[64][2], mouse_moves, mouse_at, mouse_seen; unsigned char mouse_screen[1024 * 480];
static void open_port(int colour)
{
    const uint32_t p = m68k_r32(SP), map = m68k_r32(m68k_r32(m68k_r32(m68k_r32(0x8A4)) + 22)); SP += 4;
    for (uint32_t i = 0; i < 108; i += 2) m68k_w16(p + i, 0);
    for (uint32_t i = 0; i < 8; i += 2) m68k_w16(p + 16 + i, m68k_r16(map + 6 + i));
    for (uint32_t k = 24; k < 32; k += 4) {
        const uint32_t h = mr_handle_new(10), at = m68k_r32(h); m68k_w32(p + k, h); m68k_w16(at, 10);
        for (uint32_t i = 0; i < 8; i += 2) m68k_w16(at + 2 + i, k == 24 ? m68k_r16(map + 6 + i) : i < 4 ? 0x8001 : 0x7FFF);
    }
    m68k_w32(p + 52, 0x00010001); m68k_w16(p + 56, 8); m68k_w16(p + 72, 1);
    if (colour) {
        const uint32_t h = mr_handle_new(50); for (uint32_t i = 0; i < 50; i += 2) m68k_w16(m68k_r32(h) + i, m68k_r16(map + i));
        m68k_w32(p + 2, h); m68k_w16(p + 6, 0xC000); m68k_w16(p + 14, 0x8000); m68k_w32(p + 80, 255);
        for (uint32_t i = 0; i < 6; i += 2) m68k_w16(p + 42 + i, 0xFFFF);
        const uint32_t from = m68k_r32(0xD2C);          /* patterns as in the Window Manager's port */
        for (int k = 0; k < 3; k++) m68k_w32(p + (uint32_t[]){ 32, 58, 62 }[k], m68k_r32(from + (uint32_t[]){ 32, 58, 62 }[k]));
    }
    else {
        m68k_w32(p + 2, m68k_r32(map)); m68k_w16(p + 6, m68k_r16(map + 4) & 0x3FFF); for (uint32_t i = 0; i < 8; i += 2) m68k_w16(p + 8 + i, m68k_r16(map + 6 + i));
        for (uint32_t i = 0; i < 8; i++) { m68k_w8(p + 40 + i, 255); m68k_w8(p + 58 + i, 255); }
        m68k_w32(p + 80, 33); m68k_w32(p + 84, 30);
    }
    m68k_w32(m68k_r32(M.a[5]), p);
}
void mr_toolbox(uint16_t w)
{
    if (tu_trap(w) || rg_trap(w) || dr_trap(w) || cl_trap(w) || tx_trap(w) || wm_trap(w) || mm_trap(w) || cm_trap(w) || dm_trap(w) || lm_trap(w) || te_trap(w) || pm_trap(w) || pt_trap(w)) return;
    if (other) { other(w); if (gave_up) longjmp(out, 1); return; }
    switch (w) {
    case 0xA86F: open_port(0); return;
    case 0xAA00: open_port(1); return;
    case 0xA87D: case 0xA8F5: SP += 4; return;
    case 0xA972: { const uint32_t at = m68k_r32(SP), p = m68k_r32(m68k_r32(M.a[5])), b = m68k_r16(p + 6) & 0x8000 ? m68k_r32(m68k_r32(p + 2)) + 6 : p + 8; SP += 4;
        m68k_w16(at, mouse_points[mouse_at][0] + m68k_r16(b)); m68k_w16(at + 2, mouse_points[mouse_at][1] + m68k_r16(b + 2)); return; }
    case 0xA973: case 0xA977: if (mouse_at + 1 == mouse_moves && !mouse_seen) { mouse_seen = 1; memcpy(mouse_screen, M.mem + 0xC81000, sizeof mouse_screen); } m68k_w8(SP, mouse_at + 1 < mouse_moves); if (mouse_at + 1 < mouse_moves) mouse_at++; return;
    case 0xA03B: M.d[0] = m68k_r32(0x16A); return;
    case 0xAA92: SP += 2; m68k_w32(SP, 0); return;
    default: if (!toolbox_missing) toolbox_missing = w; 
    }
}
int tried(int w) { gave_up = 0; if (setjmp(out)) return 0; return tu_trap(w) || rg_trap(w) || dr_trap(w) || cl_trap(w) || tx_trap(w) || wm_trap(w) || mm_trap(w) || cm_trap(w) || dm_trap(w) || lm_trap(w) || te_trap(w) || pm_trap(w) || pt_trap(w); }
"""


class Ours:
    def __init__(self, tmp, mac):
        src, lib = os.path.join(tmp, "x.c"), os.path.join(tmp, "x.so")
        host = os.path.join(tmp, "host.h")
        with open(host, "w") as f:      # 24-bit addresses: the byte above holds a master pointer's flags
            f.write("typedef void (*m68k_fn)(void);\n"
                    "static inline uint32_t m68k_at(uint32_t a){ return a>>24==0xFC ? 0xC00000 | (a & 0xFFFFF) : a>>24==0xF9 ? 0xC80000 + (a & 0x7FFFF) : a & 0xFFFFFF; }\n"     # slot C again
                    "static inline uint32_t m68k_r8(uint32_t a){ return M.mem[m68k_at(a)]; }\n"
                    "static inline uint32_t m68k_r16(uint32_t a){ return m68k_r8(a)<<8 | m68k_r8(a+1); }\n"
                    "static inline uint32_t m68k_r32(uint32_t a){ return m68k_r16(a)<<16 | m68k_r16(a+2); }\n"
                    "static inline void m68k_w8(uint32_t a,uint32_t v){ M.mem[m68k_at(a)]=(uint8_t)v; }\n"
                    "static inline void m68k_w16(uint32_t a,uint32_t v){ m68k_w8(a,v>>8); m68k_w8(a+1,v); }\n"
                    "static inline void m68k_w32(uint32_t a,uint32_t v){ m68k_w16(a,v>>16); m68k_w16(a+2,v); }\n")
        with open(src, "w") as f:
            f.write('#include "macrecomp/m68k.h"\nM68K M; uint32_t g_watch_addr=MR_WATCH_OFF;\n'
                    "void mr_watch_hit(uint32_t a,uint32_t v){(void)a;(void)v;} void *state(void){ return &M; }\n"
                    # handles for region.c: 64 slots of 32 KB
                    "#include <string.h>\nstatic uint32_t fonts[256][3]; void add_font(int i,uint32_t t,int id,uint32_t h){ fonts[i][0]=t; fonts[i][1]=(uint32_t)id; fonts[i][2]=h; }\n"
                    "uint32_t mr_resource(uint32_t t,int id){ for (int i=0;i<256;i++) if (fonts[i][0]==t && fonts[i][1]==(uint32_t)id) return fonts[i][2]; return 0; }\n"
                    "static uint32_t palette; static int slots[256], changed; void set_palette(uint32_t p,int *s,int n){ palette=p; for(int i=0;i<n;i++) slots[i]=s[i]; }\n"
                    "extern int own_palettes; uint32_t pm_palette(uint32_t); int pm_index(uint32_t,int); uint32_t mr_palette(uint32_t w){ return own_palettes ? pm_palette(w) : palette; } int mr_palette_index(uint32_t p,int i){ return own_palettes ? pm_index(p,i) : p==palette ? slots[i] : -1; } void mr_device_changed(void){ changed++; }\n"
                    + HOST)
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-shared", "-fPIC", f'-DMACRECOMP_HOST="{host}"', "-I" + ROOT + "/include", src,
                        ROOT + "/runtime/toolutil.c", ROOT + "/runtime/sane.c", ROOT + "/runtime/region.c", ROOT + "/runtime/draw.c", ROOT + "/runtime/colour.c", ROOT + "/runtime/text.c", ROOT + "/runtime/window.c", ROOT + "/runtime/menu.c", ROOT + "/runtime/control.c", ROOT + "/runtime/dialogs.c", ROOT + "/runtime/lists.c", ROOT + "/runtime/tedit.c", ROOT + "/runtime/palette.c", ROOT + "/runtime/port.c", "-lm", "-o", lib], check=True)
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
        if not self.lib.tried(w): return None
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


class Regions:
    """The same regions on both sides, behind handles of each side's own."""
    def __init__(self, mac, ours, count=3):
        self.mac, self.ours = mac, ours
        self.h = [[struct.unpack(">I", m.call(0xA8D8, ret=4)["out"])[0] for _ in range(count)] for m in (mac, ours)]

    def bytes_of(self, side, i):
        peek = self.ours.peek if side else lambda a, n: bytes(self.mac.u.mem_read(a, n))
        at = struct.unpack(">I", peek(self.h[side][i], 4))[0] & 0xFFFFFF
        return peek(at, min(struct.unpack(">H", peek(at, 2))[0], 0x8000))

    def mirror(self, i):
        b = self.bytes_of(0, i)
        self.ours.poke(struct.unpack(">I", self.ours.peek(self.h[1][i], 4))[0], b)

    def random(self, r, i, span=40):
        """A few rectangles joined or cut out, made by the ROM."""
        a, b = r.sample([k for k in range(len(self.h[0])) if k != i], 2)
        rect = lambda k: self.mac.call(0xA8DE, P(">hhhhI", *box(r, span), self.h[0][k]))
        rect(i)
        for _ in range(r.choice((0, 0, 1, 2, 4, 7))):
            rect(a)
            self.mac.call(r.choice((0xA8E5, 0xA8E5, 0xA8E6, 0xA8E7)), P(">III", self.h[0][i], self.h[0][a], self.h[0][i]))


def box(r, span):
    """bottom, right, top, left"""
    t, l = r.randrange(-span, span), r.randrange(-span, span)
    return t + r.randrange(-1, span), l + r.randrange(-1, span), t, l


def regions(mac, ours, r, n, only):
    g = Regions(mac, ours)
    small = lambda: r.randrange(-6, 7)

    def rect(): b, q, t, l = box(r, 30); return P(">hhhh", t, l, b, q)
    A, B, C = range(3)
    calls = {     # name: trap, arguments (top of stack first; a letter is a region), space for a result
        "SectRgn": (0xA8E4, lambda: (C, B, A), 0), "UnionRgn": (0xA8E5, lambda: (C, B, A), 0), "DiffRgn": (0xA8E6, lambda: (C, B, A), 0),
        "XorRgn": (0xA8E7, lambda: (C, B, A), 0), "CopyRgn": (0xA8DC, lambda: (C, A), 0), "InsetRgn": (0xA8E1, lambda: (P(">hh", small(), small()), A), 0),
        "OffsetRgn": (0xA8E0, lambda: (P(">hh", small(), small()), A), 0), "EmptyRgn": (0xA8E2, lambda: (A,), 2), "EqualRgn": (0xA8E3, lambda: (A, r.choice((A, B))), 2),
        "PtInRgn": (0xA8E8, lambda: (A, P(">hh", r.randrange(-40, 60), r.randrange(-40, 60))), 2), "RectInRgn": (0xA8E9, lambda: (A, P(">I", ARENA)), 2),
        "SetRectRgn": (0xA8DE, lambda: (P(">hhhh", *box(r, 30)), A), 0), "RectRgn": (0xA8DF, lambda: (P(">I", ARENA), A), 0), "SetEmptyRgn": (0xA8DD, lambda: (A,), 0),
        "SectRect": (0xA8AA, lambda: (P(">III", ARENA + 16, ARENA + 8, ARENA),), 2), "UnionRect": (0xA8AB, lambda: (P(">III", ARENA + 16, ARENA + 8, ARENA),), 0),
        "InsetRect": (0xA8A9, lambda: (P(">hhI", small(), small(), ARENA),), 0), "OffsetRect": (0xA8A8, lambda: (P(">hhI", small(), small(), ARENA),), 0),
        "PtInRect": (0xA8AD, lambda: (P(">Ihh", ARENA, r.randrange(-30, 60), r.randrange(-30, 60)),), 2), "EmptyRect": (0xA8AE, lambda: (P(">I", ARENA),), 2),
        "EqualRect": (0xA8A6, lambda: (P(">II", ARENA, r.choice((ARENA, ARENA + 8))),), 2), "Pt2Rect": (0xA8AC, lambda: (P(">Ihhhh", ARENA + 16, small(), small(), small(), small()),), 0),
        "SetRect": (0xA8A7, lambda: (P(">hhhhI", small(), small(), small(), small(), ARENA),), 0), "AddPt": (0xA87E, lambda: (P(">Ihh", ARENA, small(), small()),), 0),
        "SubPt": (0xA87F, lambda: (P(">Ihh", ARENA, small(), small()),), 0), "EqualPt": (0xA881, lambda: (P(">hhhh", *[r.randrange(2) for _ in range(4)]),), 2),
    }
    failed = 0
    for name, (w, args, ret) in calls.items():
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        uses = "Rgn" in name
        for _ in range(n if not uses else max(1, n // 4)):
            if uses:
                for i in (A, B, C): g.random(r, i)
                for i in (A, B, C): g.mirror(i)
                before = [g.bytes_of(0, i).hex() for i in (A, B)]
            a = args()
            arena = rect() + rect()
            x, y = [m.call(w, b"".join(P(">I", g.h[side][k]) if isinstance(k, int) else k for k in a), arena, ret=ret)
                    for side, m in enumerate((mac, ours))]
            if x is None: first = first or f"ROM: {mac.bad}"; continue
            ran += 1
            see = lambda q, side: (q["sp"], q["out"][:1] if ret else b"", q["arena"][:32]) + (tuple(g.bytes_of(side, i) for i in (A, B, C)) if uses else ())
            if y is None or see(x, 0) != see(y, 1):
                bad += 1
                first = first or (f"args {[k.hex() if isinstance(k, bytes) else 'ABC'[k] for k in a]} arena {arena.hex()} " +
                                  (f"A {before[0]} B {before[1]} " if uses else "") +
                                  f"ROM {[v.hex() if isinstance(v, bytes) else v for v in see(x, 0)[:3] + see(x, 0)[3:][::2 if 'C' in 'ABC' and C in a else 1][-1 if C in a else 0:][:1]]} "
                                  f"ours {'not done' if y is None else [v.hex() if isinstance(v, bytes) else v for v in see(y, 1)[:3] + see(y, 1)[3:][-1 if C in a else 0:][:1]]}")
        failed += bool(bad or not ran)
        print(f"{name:14} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""))
    return failed


class Drawing:
    """A colour and an old port in the ROM's memory, which is copied to our side before a call."""
    COLOUR, OLD, BITS, SIDE = 0xC50000, 0xC50100, 0xC60000, 128

    def __init__(self, mac, ours):
        self.mac, self.ours = mac, ours
        mac.u.mem_write(self.COLOUR, bytes(0x200))
        mac.call(0xA86F, P(">I", self.OLD))
        mac.call(0xAA00, P(">I", self.COLOUR))
        self.a, self.b = [struct.unpack(">I", mac.call(0xA8D8, ret=4)["out"])[0] for _ in range(2)]
        self.map = self.long(self.long(self.COLOUR + 2) & 0xFFFFFF) & 0xFFFFFF
        self.poly = mac.call(0xA122, d0=4000)["a0"]
        self.table = mac.call(0xA122, d0=8 + 8 * 256)["a0"]
        device = self.at(self.long(0xCC8))
        self.device_table = self.at(self.long(self.at(self.long(device + 22)) + 42))
        self.fresh = bytes(mac.mem[:0x1000000])

    def long(self, a): return struct.unpack(">I", self.mac.u.mem_read(a, 4))[0]
    def at(self, handle): return self.long(handle) & 0xFFFFFF

    def ragged(self, r, h, span):
        """A few rectangles joined or cut out, as region h."""
        rect = lambda k, a: self.mac.call(0xA8DE, P(">hhhhI", *a, k))
        rect(h, (span + 9, span + 9, -9, -9) if r.random() < .5 else box(r, span))
        for _ in range(r.choice((0, 0, 1, 3))):
            rect(self.a, box(r, span))
            self.mac.call(r.choice((0xA8E5, 0xA8E6, 0xA8E7)), P(">III", h, self.a, h))

    def setup(self, r):
        u, side = self.mac.u, self.SIDE
        ctypes.memmove(self.mac.mem, self.fresh, len(self.fresh))      # every case from the same state
        self.mac.u.ctl_flush_tb()                       # QuickDraw makes code as it goes
        self.port = port = r.choice((self.COLOUR, self.COLOUR, self.OLD))
        self.depth = depth = r.choice((8, 8, 8, 1, 2, 4, 16, 32)) if port == self.COLOUR else 1
        self.row = row = side * depth // 8
        x, y = r.choice(((0, 0), (0, 0), (r.randrange(-40, 40), r.randrange(-40, 40))))
        bounds = P(">hhhh", y, x, y + side, x + side)
        self.origin = y, x
        u.mem_write(self.BITS, bytes(row * side) if r.random() < .3 else r.randbytes(row) * side)
        if port == self.COLOUR:
            u.mem_write(self.map, P(">IH", self.BITS, 0x8000 | row) + bounds)
            u.mem_write(self.map + 30, P(">hhhh", 0 if depth < 16 else 16, depth, 1 if depth < 16 else 3, depth if depth < 16 else 5 if depth == 16 else 8))
            u.mem_write(port + 14, P(">H", r.choice((0x8000, 0x8000, r.randrange(65536)))))
            u.mem_write(port + 80, P(">II", *[r.getrandbits(depth if depth < 16 else 15 if depth == 16 else 24) for _ in range(2)]))
            if depth <= 2 and u.mem_read(port + 80, 4) == u.mem_read(port + 84, 4):         # the ROM gets the last pixel of 32 bits wrong
                u.mem_write(port + 84, P(">I", (1 << depth) - 1 - self.long(port + 80)))
            u.mem_write(port + 36, b"".join(r.choice((bytes(6), b"\xff" * 6, b"\x80\0" * 3)) for _ in range(2)))
        else:
            u.mem_write(port + 2, P(">IH", self.BITS, row) + bounds)
            u.mem_write(port + 80, P(">II", *r.choice(((33, 30), (33, 30), (30, 33), (33, 33)))))
        u.mem_write(port + 16, bounds)
        self.mac.call(0xA873, P(">I", port))
        self.ragged(r, self.long(port + 24), side // 2)
        self.ragged(r, self.long(port + 28), side // 2)
        for k in (24, 28):
            self.mac.call(0xA8E0, P(">hhI", y + side // 4, x + side // 4, self.long(port + k)))
        pat = lambda: r.choice((b"\xff" * 8, b"\xaa\x55" * 4, bytes(8), r.randbytes(8)))
        for trap in (0xA87C, 0xA89D): self.mac.call(trap, P(">I", ARENA), pat())           # BackPat, PenPat
        size = r.choice(((1, 1), (1, 1), (2, 2), (r.randrange(0, 7), r.randrange(0, 7))))
        u.mem_write(port + 48, P(">hh", y + r.randrange(-10, side + 10), x + r.randrange(-10, side + 10)) + P(">hhh", *size, r.choice((8, 8, 8, 10, r.randrange(8, 16)))))
        u.mem_write(port + 66, P(">h", r.choice((0, 0, 0, 0, 0, 0, -1))))

    def polygon(self, r):
        y, x = self.origin
        n, big = r.choice((3, 3, 4, 5, 8)), r.choice((8, 40, self.SIDE))
        pts = [(y + r.randrange(big), x + r.randrange(big)) for _ in range(n)]
        if r.random() < .8: pts.append(pts[0])
        self.mac.u.mem_write(self.at(self.poly), P(">Hhhhh", 10 + 4 * len(pts), min(a for a, _ in pts), min(b for _, b in pts), max(a for a, _ in pts), max(b for _, b in pts)) +
                             b"".join(P(">hh", *q) for q in pts))

    def both(self, w, stack, arena, fills=False, ret=0):
        self.ours.poke(0, self.mac.mem[:0x1000000])
        x, y = self.mac.call(w, stack, arena, ret=ret), self.ours.call(w, stack, arena, ret=ret)
        if x is None or y is None: return x, y
        size = self.row * self.SIDE
        out = []
        for q, peek in ((x, lambda a, n: bytes(self.mac.u.mem_read(a, n))), (y, self.ours.peek)):
            follow = lambda a: struct.unpack(">I", peek(a, 4))[0] & 0xFFFFFF
            fill = b"" if self.port == self.OLD or not fills else peek(follow(follow(follow(self.port + 62)) + 6), 8)
            bits = bytearray(peek(self.BITS - 256, size + 512))
            if self.depth == 16: bits[256:256 + size:2] = bytes(v & 0x7F for v in bits[256:256 + size:2])        # the top bit has no meaning
            region = lambda h: peek(follow(h), struct.unpack(">H", peek(follow(h), 2))[0])
            def pat(k):
                if self.port == self.OLD: return peek(self.port + k, 8)
                data = follow(self.port + k)
                for step in (0, 6, 0): data = follow(data + step) if data else 0
                return peek(data, 8) if data else b""       # purged
            state = q["arena"][:64] + q["out"][:ret], peek(follow(self.mac.a5), 4), peek(follow(follow(self.COLOUR + 2)), 42), pat(32), pat(58), *[region(struct.unpack(">I", peek(h, 4))[0]) for h in (self.port + 24, self.port + 28)], region(self.b)
            out.append((q["sp"], peek(self.port, 108), fill, bytes(bits), state))
        return out

    def differ(self, x, y):
        if x[:3] != y[:3]: return "state " + (f"sp {x[0]}/{y[0]} fill pattern {x[2].hex()}/{y[2].hex()} port " + " ".join(f"{i}:{a:02x}/{b:02x}" for i, (a, b) in enumerate(zip(x[1], y[1])) if a != b))
        if x[4] != y[4]: return "state " + " ".join(f"{n}: {a.hex()}/{b.hex()}" for n, a, b in zip(("arena", "thePort", "map", "bkPat", "pnPat", "vis", "clip", "region"), x[4], y[4]) if a != b)
        at = [i - 256 for i, (a, b) in enumerate(zip(x[3], y[3])) if a != b]
        i = at[0]
        return f"{len(at)} bytes, first at row {i // self.row} byte {i % self.row}: ROM {x[3][i + 256]:02x} ours {y[3][i + 256]:02x}"


def drawing(mac, ours, r, n, only):
    names = {}
    for kind, base in (("Rect", 0xA8A1), ("RoundRect", 0xA8B0), ("Oval", 0xA8B7), ("Poly", 0xA8C6), ("Rgn", 0xA8D2)):
        for i, verb in enumerate(("Frame", "Paint", "Erase", "Invert", "Fill")): names[verb + kind] = base + i, kind, i
    names["LineTo"], names["Line"] = (0xA891, "Line", 1), (0xA892, "Line", 1)
    if only and not set(only) & set(names): return 0
    d, failed = Drawing(mac, ours), 0
    for name, (w, kind, verb) in names.items():
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            d.setup(r)
            y, x = d.origin
            big = r.choice((6, 40, d.SIDE))
            t, l = y + r.randrange(-5, d.SIDE - 5), x + r.randrange(-5, d.SIDE - 5)
            arena = P(">hhhh", t, l, t + r.randrange(-1, big), l + r.randrange(-1, big)) + r.choice((b"\xff" * 8, r.randbytes(8)))
            what = P(">I", ARENA)
            if kind == "Poly": d.polygon(r); what = P(">I", d.poly)
            if kind == "Rgn":
                d.ragged(r, d.b, d.SIDE // 2); mac.call(0xA8E0, P(">hhI", y + 20, x + 20, d.b)); what = P(">I", d.b)
            if kind == "RoundRect": what = P(">hh", r.randrange(0, 40), r.randrange(0, 40)) + what
            if verb == 4: what = P(">I", ARENA + 8) + what
            if kind == "Line": what = P(">hh", *((t, l) if w == 0xA891 else (r.randrange(-40, 40), r.randrange(-40, 40))))
            pen = bytes(mac.u.mem_read(d.port + 48, 10))
            a, b = d.both(w, what, arena, verb == 4)
            if a is None: first = first or f"ROM: {mac.bad}"; continue
            ran += 1
            if b is None or a != b:
                bad += 1
                if not first or len(first) > 260:
                    first = (f"depth {d.depth} {'old' if d.port == d.OLD else 'colour'} origin {d.origin} pen {struct.unpack('>5h', pen)} args {what.hex()} arena {arena.hex()}: " +
                             ("not done" if b is None else d.differ(a, b)))
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:600]}" if bad or not ran else ""))
    return failed


def port_state(mac, ours, r, n, only):
    arena, word = (lambda: P(">I", ARENA)), lambda: P(">h", r.randrange(-200, 200))
    names = {       # trap, the arguments, what is where they point
        "SetPort": (0xA873, lambda d: P(">I", r.choice((d.OLD, d.COLOUR)))), "GetPort": (0xA874, lambda d: arena()), "LocalToGlobal": (0xA870, lambda d: arena()),
        "GlobalToLocal": (0xA871, lambda d: arena()), "PortSize": (0xA876, lambda d: word() + word()), "MovePortTo": (0xA877, lambda d: word() + word()),
        "SetOrigin": (0xA878, lambda d: word() + word()), "SetClip": (0xA879, lambda d: P(">I", d.b)), "GetClip": (0xA87A, lambda d: P(">I", d.b)), "ClipRect": (0xA87B, lambda d: arena()),
        "MoveTo": (0xA893, lambda d: word() + word()), "Move": (0xA894, lambda d: word() + word()), "HidePen": (0xA896, lambda d: b""), "ShowPen": (0xA897, lambda d: b""),
        "GetPen": (0xA89A, lambda d: arena()), "PenSize": (0xA89B, lambda d: word() + word()), "PenMode": (0xA89C, lambda d: word()), "GetPenState": (0xA898, lambda d: arena()),
        "SetPenState": (0xA899, lambda d: arena()), "PenPat": (0xA89D, lambda d: arena()), "BackPat": (0xA87C, lambda d: arena()), "PenNormal": (0xA89E, lambda d: b""),
        "TextFont": (0xA887, lambda d: word()), "TextFace": (0xA888, lambda d: r.randbytes(2)), "TextMode": (0xA889, lambda d: word()), "TextSize": (0xA88A, lambda d: word()),
        "SpaceExtra": (0xA88E, lambda d: word() + word()),
    }
    if only and not set(only) & set(names): return 0
    d, failed = Drawing(mac, ours), 0
    for name, (w, args) in names.items():
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            d.setup(r)
            d.ragged(r, d.b, 60)
            b, q, t, l = box(r, 60)
            what = args(d)
            points = P(">hhhh", t, l, b, q) + r.randbytes(20)
            if name == "SetPenState": points = r.randbytes(8) + P(">h", r.randrange(8, 16)) + r.randbytes(8)
            x, y = d.both(w, what, points)
            if x is None: first = first or f"ROM: {mac.bad}"; continue
            ran += 1
            if y is None or x != y:
                bad += 1
                first = first or f"{'old' if d.port == d.OLD else 'colour'} args {what.hex()}: " + ("not done" if y is None else d.differ(x, y))
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:600]}" if bad or not ran else ""))
    return failed


def colour(r, d):
    """Any, or one of the device's, or near it."""
    c = struct.unpack(">3H", d.mac.u.mem_read(d.device_table + 10 + 8 * r.randrange(256), 6))
    return r.choice((c, tuple(min(65535, max(0, v + r.randrange(-3000, 3000))) for v in c), tuple(r.randrange(65536) for _ in c), (r.randrange(65536),) * 3))


def device_colours(d, r):
    """Half of the time another table for the device, with some entries reserved."""
    if r.random() < .5: return
    u, t = d.mac.u, d.device_table
    for i in range(1, 255):
        c = tuple(r.randrange(65536) for _ in range(3)) if r.random() < .7 else tuple(v << 14 for v in (r.randrange(4), r.randrange(4), r.randrange(4)))
        u.mem_write(t + 8 + 8 * i, P(">4H", r.choice((0, 0, 0, 0x4000, 0x2000)), *c))
    u.mem_write(t, P(">I", 50000 + r.randrange(10000)))


def colours(mac, ours, r, n, only):
    names = {"RGBForeColor": (0xAA14, 0), "RGBBackColor": (0xAA15, 0), "GetForeColor": (0xAA19, 0), "GetBackColor": (0xAA1A, 0), "Color2Index": (0xAA33, 4), "ForeColor": (0xA862, 0), "BackColor": (0xA863, 0)}
    if only and not set(only) & set(names): return 0
    d, failed = Drawing(mac, ours), 0
    for name, (w, ret) in names.items():
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            d.setup(r)
            if d.port == d.OLD and "RGB" in name: continue
            device_colours(d, r)
            c = colour(r, d)
            if w < 0xAA00: c = (r.choice((33, 30, 205, 341, 409, 273, 137, 69)),)
            x, y = d.both(w, P(">I", c[0] if w < 0xAA00 else ARENA), P(">3H", *(c * 3)[:3]), ret=ret)
            if x is None: first = first or f"ROM: {mac.bad}"; continue
            ran += 1
            if y is None or x != y:
                bad += 1
                first = first or f"colour {c}: " + ("not done" if y is None else d.differ(x, y))
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:600]}" if bad or not ran else ""))
    return failed


def copying(mac, ours, r, n, only):
    if only and "CopyBits" not in only: return 0
    d, tally, first = Drawing(mac, ours), {}, {}
    u, SRC, BITS = mac.u, 0xC50200, 0xC70000
    for _ in range(n * 6):
        d.setup(r)
        if d.port == d.OLD or d.depth > 8: continue
        device_colours(d, r)
        u.mem_write(d.port + 36, bytes(6) + b"\xff" * 6)
        u.mem_write(d.port + 80, P(">II", (1 << d.depth) - 1, 0))
        depth, mode = r.choice((1, 2, 4, 8, 8, 8)), r.choice((0, 0, 0, 1, 2, 3, 4, 5, 6, 7))
        bitmap = depth == 1
        if mode == 4 and not bitmap: mode = 0
        row, (y, x) = 64 * depth // 8 + 2 * r.randrange(3), r.choice(((0, 0), (r.randrange(-50, 50), r.randrange(-50, 50))))
        base, bounds = BITS, P(">4h", y, x, y + 64, x + 64)
        overlap = depth == d.depth and not bitmap and r.random() < .3
        n_ = 1 << depth
        if overlap: base, row, (y, x) = d.BITS, d.row, d.origin; bounds = P(">4h", y, x, y + d.SIDE, x + d.SIDE)
        else: u.mem_write(BITS, r.randbytes(row * 64))
        same = r.random() < .3 or overlap       # the ROM garbles a copy onto itself that changes colours
        u.mem_write(d.at(d.table), P(">IHH", d.long(d.device_table) if same else 777, 0, n_ - 1) + b"".join(P(">4H", i, *colour(r, d)) for i in range(n_)))
        u.mem_write(SRC, P(">IH", base, (0 if bitmap else 0x8000) | row) + bounds + bytes(16) + P(">4h", 0, depth, 1, depth) + P(">III", 0, d.table, 0))
        h, w = r.randrange(0, 64), r.randrange(0, 64)
        sy, sx = y + r.randrange(0, 65 - h), x + r.randrange(0, 65 - w)
        ty, tx = d.origin[0] + r.randrange(-10, d.SIDE), d.origin[1] + r.randrange(-10, d.SIDE)
        mask = 0
        if r.random() < .4:
            d.ragged(r, d.b, 60); mask = d.b
            mac.call(0xA8E0, P(">hhI", ty + 20, tx + 20, mask))
        a, b = d.both(0xA8EC, P(">IHIIII", mask, mode, ARENA + 8, ARENA, d.port + 2, SRC), P(">8h", sy, sx, sy + h, sx + w, ty, tx, ty + h, tx + w))
        k = f"{depth} to {d.depth} bits" + (" same table" if same and depth == d.depth and not bitmap else "")
        t = tally.setdefault(k, [0, 0])
        if a is None: first.setdefault(k, f"ROM: {mac.bad}"); t[1] += 1; continue
        t[1] += 1
        if b is not None and a == b: t[0] += 1
        else: first.setdefault(k, f"mode {mode} {'mask ' if mask else ''}{'overlap ' if overlap else ''}src {sy, sx} {h}x{w} dst {ty, tx} origin {d.origin}: " + ("not done" if b is None else d.differ(a, b)))
    for k, (good, ran) in sorted(tally.items()):
        print(f"CopyBits {k:24} {good}/{ran}" + (f"  {first[k][:500]}" if good != ran else ""))
    return sum(good != ran for good, ran in tally.values())


def palettes(mac, ours, r, n, only):
    """With a colour window on the screen, whose palette the ROM has given entries of the device."""
    names = {"PmForeColor": 0xAA97, "PmBackColor": 0xAA98, "Entry2Index": 0xAAA2, "GetEntryColor": 0xAA9B, "AnimatePalette": 0xAA9A, "Index2Color": 0xAA34, "GetDeviceList": 0xAA29,
             "GetMainDevice": 0xAA2A, "GetGDevice": 0xAA32, "GetNextDevice": 0xAA2B, "TestDeviceAttribute": 0xAA2C}
    if only and not set(only) & set(names): return 0
    d, failed, u, WINDOW, COUNT = Drawing(mac, ours), 0, mac.u, 0xC51000, 40
    try: u.mem_map(0xF9000000, 0x1000000)               # the screen; nobody looks at it
    except UcError: pass
    x = mac.call(0xAA45, P(">IHIHHIII", 0, 0, 0xFFFFFFFF, 2, 0x100, ARENA + 16, ARENA, WINDOW), P(">4h", 60, 60, 300, 400) + bytes(8) + b"\x01w", ret=4)
    pal = struct.unpack(">I", mac.call(0xAA91, P(">hhIh", 0, 2, 0, COUNT), ret=4)["out"][:4])[0]
    mac.call(0xAA95, P(">HII", 0x100, pal, WINDOW))
    clean = bytes(mac.mem[:0x1000000])
    d.port, d.depth, d.row = WINDOW, 8, 128
    for name, w in names.items():
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for k in range(n):
            if k % 20 == 0:
                ctypes.memmove(mac.mem, clean, len(clean)); u.ctl_flush_tb()
                d.fresh = clean
                usages = [r.choice((0, 2, 4, 4, 8, 12)) for _ in range(COUNT)]
                u.mem_write(d.at(pal) + 16, b"".join(P(">3Hhhhi", *colour(r, d), v | r.choice((0, 0, 0x1500, 0x0F00, r.randrange(32) << 8)), r.choice((0, 0, 3000)), 0, 0) for v in usages))
                mac.call(0xAA94, P(">I", WINDOW)); mac.call(0xA873, P(">I", WINDOW))
                slots = []
                for i in range(COUNT):
                    slot = struct.unpack(">H", u.mem_read(d.at(pal) + 16 + 16 * i + 12, 2))[0]
                    slots.append(slot & 255 if slot & 0x8000 else -1)
                ours.lib.set_palette(pal, (ctypes.c_int * COUNT)(*slots), COUNT)
                ready = bytes(mac.mem[:0x1000000])
            ctypes.memmove(mac.mem, ready, len(ready))
            i, ret, arena, d0 = r.randrange(COUNT), 0, b"", 0
            if name.startswith("Pm"): args = P(">h", i)
            elif name == "Entry2Index": args, ret = P(">h", i), 4
            elif name == "GetEntryColor": args = P(">IhI", ARENA, i, pal)
            elif name == "Index2Color": args = P(">II", ARENA, r.randrange(256))
            elif name == "AnimatePalette":
                m = r.randrange(1, 30)
                u.mem_write(d.at(d.table), P(">IHH", 5, 0, m - 1) + b"".join(P(">4H", q, *colour(r, d)) for q in range(m)))
                args = P(">hhhII", r.randrange(0, 40), i, r.randrange(m), d.table, WINDOW)
            elif name == "GetNextDevice": args, ret = P(">I", d.long(0x8A4)), 4
            elif name == "TestDeviceAttribute": args, ret = P(">hI", r.randrange(16), d.long(0x8A4)), 2
            else: args, ret = b"", 4
            if name[:2] in ("Pm", "En") and usages[i] & 4 and slots[i] < 0: continue         # the device had none left: refused
            ours.poke(0, mac.mem[:0x1000000])
            x, y = mac.call(w, args, arena, ret=ret), ours.call(w, args, arena, ret=ret)
            if x is None: first = first or f"ROM: {mac.bad}"; continue
            ran += 1

            def see(q, peek):
                entries = peek(d.at(pal), 16 + 16 * COUNT)
                return (q["sp"], q["out"][:1 if ret == 2 else ret], q["arena"][:16], peek(WINDOW + 36, 12), peek(WINDOW + 80, 8), b"".join(entries[16 + 16 * j:26 + 16 * j] for j in range(COUNT)),
                        b"".join(peek(d.device_table + 10 + 8 * j, 6) for j in range(256)))
            p, q = see(x, lambda a, k: bytes(u.mem_read(a, k))), None if y is None else see(y, ours.peek)
            if p != q:
                bad += 1
                first = first or f"entry {i} usage {usages[i]} slot {slots[i]}: " + ("not done" if q is None else " ".join(f"{g}/{h}" if isinstance(g, int) else f"{len(g)}: {[(j, g[j:j + 2].hex(), h[j:j + 2].hex()) for j in range(0, len(g), 2) if g[j:j + 2] != h[j:j + 2]][:5]}" for g, h in zip(p, q) if g != h))
        failed += bool(bad or not ran)
        print(f"{name:20} {ran - bad}/{ran}" + (f"  {first[:500]}" if bad or not ran else ""))
    ctypes.memmove(mac.mem, clean, len(clean))
    return failed


def packed(row, wide):
    """A row as PackBits would have it, or another way to say the same."""
    out, i = b"", 0
    while i < len(row):
        n = 1
        while i + n < len(row) and n < 128 and row[i + n] == row[i]: n += 1
        if n > 2: out += bytes([257 - n, row[i]])
        else:
            n = 1
            while i + n < len(row) and n < 128 and row[i + n:i + n + 3] != row[i + n:i + n + 1] * 3: n += 1
            out += bytes([n - 1]) + row[i:i + n]
        i += n
    return P(">H" if wide else ">B", len(out)) + out


def pictures(mac, ours, r, n, only):
    if only and "DrawPicture" not in only: return 0
    d, tally, first = Drawing(mac, ours), {}, {}
    handle = mac.call(0xA122, d0=60000)["a0"]
    d.fresh = bytes(mac.mem[:0x1000000])
    for _ in range(n):
        d.setup(r)
        if d.port == d.OLD or d.depth > 8: continue
        device_colours(d, r)
        two, images = r.random() < .7, r.random() < .6
        H, W = r.randrange(10, 110), r.randrange(10, 110)
        y, x = r.choice(((0, 0), (r.randrange(-50, 50), r.randrange(-50, 50))))
        ops, drawn = [], set()

        def op(code, data=b""):
            b = (P(">H", code) if two else bytes([code])) + data
            ops.append(b + b"\0" * (two and len(b) & 1))

        def region():
            d.ragged(r, d.b, 60); mac.call(0xA8E0, P(">hhI", y + 20, x + 20, d.b))
            return bytes(mac.u.mem_read(d.at(d.b), struct.unpack(">H", mac.u.mem_read(d.at(d.b), 2))[0]))

        def rect():
            t, l = y + r.randrange(-5, H), x + r.randrange(-5, W)
            return P(">4h", t, l, t + r.randrange(-1, 50), l + r.randrange(-1, 50))
        pat = lambda: r.choice((b"\xff" * 8, b"\xaa\x55" * 4, r.randbytes(8)))
        what = "images" if images else "shapes"
        if r.random() < .9: op(1, r.choice((P(">H4h", 10, y, x, y + H, x + W), P(">H4h", 10, -32767, -32767, 32767, 32767), region())))
        for _ in range(r.randrange(1, 8)):
            if images and r.random() < .5:
                depth = r.choice((1, 1, 2, 4, 8, 8)) if two else 1
                h, w = r.randrange(1, 40), r.randrange(1, 40)
                row = (w * depth + 15) // 16 * 2 + 2 * r.randrange(2)
                data = b"".join(r.choice((bytes(row), r.randbytes(row), (r.randbytes(1) * (row // 2 + 1) + r.randbytes(row))[:row])) for _ in range(h))
                sy, sx = r.randrange(-9, 9), r.randrange(-9, 9)
                masked = r.random() < .2
                head = P(">H4h", row | (0x8000 if depth > 1 else 0), sy, sx, sy + h, sx + w)
                if depth > 1:
                    head += bytes(8) + P(">II", 0x480000, 0x480000) + P(">4h", 0, depth, 1, depth) + bytes(12)
                    k = 1 << depth
                    head += P(">IHH", r.choice((d.long(d.device_table), 999)) if depth == 8 else 999, 0, k - 1) + b"".join(P(">4H", i, *colour(r, d)) for i in range(k))
                t, l = y + r.randrange(-5, H), x + r.randrange(-5, W)
                h1, w1 = r.randrange(1, h + 1), r.randrange(1, w + 1)
                oy, ox = r.randrange(0, h - h1 + 1), r.randrange(0, w - w1 + 1)
                mode = r.choice((0, 0, 1, 2, 3, 5, 6, 7))
                head += P(">4h4hH", sy + oy, sx + ox, sy + oy + h1, sx + ox + w1, t, l, t + h1, l + w1, mode) + (region() if masked else b"")
                raw = row < 8
                rows = [data[i:i + row] for i in range(0, len(data), row)]
                op((0x90 if raw else 0x98) + masked, head + b"".join(q if raw or row < 8 else packed(q, row > 250) for q in rows))
                continue
            k = r.randrange(12)
            if k == 0: op(9, pat())
            elif k == 1: op(2, pat())
            elif k == 2: op(0xA, pat())
            elif k == 3: op(7, P(">hh", r.randrange(0, 5), r.randrange(0, 5)))
            elif k == 4: op(8, P(">h", r.randrange(8, 16)))
            elif k == 5 and not images and two and d.depth == 8: op(r.choice((0x1A, 0x1B)), P(">3H", *colour(r, d)))
            elif k == 6: op(0xB, P(">hh", r.randrange(0, 20), r.randrange(0, 20)))
            elif k == 7: op(0xC, P(">hh", r.randrange(-5, 6), r.randrange(-5, 6)))
            elif k == 8: op(0xA1, P(">HH", 100, 5) + b"hello")
            elif k == 9:
                op(0x20, P(">4h", y + r.randrange(H), x + r.randrange(W), y + r.randrange(H), x + r.randrange(W)))
                if r.random() < .5: op(0x21, P(">2h", y + r.randrange(H), x + r.randrange(W)))
                if r.random() < .5: op(0x22, P(">2h2b", y + r.randrange(H), x + r.randrange(W), r.randrange(-20, 20), r.randrange(-20, 20)))
                if r.random() < .5: op(0x23, P(">2b", r.randrange(-20, 20), r.randrange(-20, 20)))
            else:
                kind = r.choice((0x30, 0x40, 0x50))
                same = kind in drawn and r.random() < .3        # the last one again
                if kind == 0x40 and not drawn & {0x40}: op(0xB, P(">hh", 9, 12))
                drawn.add(kind)
                op(kind + r.randrange(5) + 8 * same, b"" if same else rect())
        op(0xFF)
        data = P(">H4h", 0, y, x, y + H, x + W) + (P(">HHH", 0x11, 0x2FF, 0xC00) + P(">hh5I", -1, -1, 0, 0, 0, 0, 0) if two else b"\x11\x01") + b"".join(ops)
        mac.u.mem_write(d.at(handle), data)
        ours.lib.set_size(handle, len(data))
        t, l = d.origin[0] + r.randrange(-10, 60), d.origin[1] + r.randrange(-10, 60)
        a, b = d.both(0xA8F6, P(">II", ARENA, handle), P(">4h", t, l, t + H, l + W))
        k = f"{what}, version {2 if two else 1}" + (", shallow" if d.depth < 8 else "")      # less deep than its device
        q = tally.setdefault(k, [0, 0]); q[1] += 1
        if a is not None and b is not None and a == b: q[0] += 1
        elif k not in first or len(ops) < first[k][0]:
            first[k] = len(ops), f"depth {d.depth} dst {t, l} frame {y, x, H, W} origin {d.origin} ops {[o[:14].hex() for o in ops]}: " + (f"ROM: {mac.bad}" if a is None else "not done" if b is None else d.differ(a, b))
    for k, (good, ran) in sorted(tally.items()):
        print(f"DrawPicture {k:28} {good}/{ran}" + (f"  {first[k][1][:700]}" if good != ran else ""))
    return sum(good != ran for good, ran in tally.values())


TEXT_FONTS = [(0, 12), (3, 9), (3, 10), (3, 12), (3, 24), (4, 9), (20, 10), (20, 12), (20, 18), (20, 24), (21, 14), (22, 12), (23, 12)]


def texts(mac, ours, r, n, only, fonts):
    names = {"StringWidth": (0xA88C, 2), "CharWidth": (0xA88D, 2), "TextWidth": (0xA886, 2), "GetFontInfo": (0xA88B, 0), "DrawChar": (0xA883, 0), "DrawString": (0xA884, 0), "DrawText": (0xA885, 0)}
    if not fonts or (only and not set(only) & set(names)): return 0
    d, failed = Drawing(mac, ours), 0
    mac.call(0xA873, P(">I", d.COLOUR))
    for family in (20, 21, 20):         # until the last family used is one of ours
        mac.u.mem_write(d.COLOUR + 68, P(">4h", family, 0, 1, 12)); mac.call(0xA88D, bytes([0, 65]), ret=2)
    d.fresh = bytes(mac.mem[:0x1000000])
    for name, (w, ret) in names.items():
        if only and name not in only: continue
        tally, first = {}, {}
        for _ in range(n):
            d.setup(r)
            font, size = r.choice(TEXT_FONTS)
            face = r.choice((0, 0, 0, 1, 2, 4, 8, 16, 32, 64, r.randrange(128)))
            space = r.choice((0, 0, 0, r.randrange(-2 << 16, 6 << 16)))
            for a, b in ((68, P(">h", font)), (70, bytes([face])), (72, P(">h", r.choice((1, 1, 1, 0 if d.depth <= 8 else 1, 2, 3)))), (74, P(">h", size)), (76, P(">i", space))): mac.u.mem_write(d.port + a, b)
            mac.u.mem_write(d.port + 48, P(">hh", d.origin[0] + r.randrange(-5, d.SIDE + 10), d.origin[1] + r.randrange(-20, d.SIDE)))
            s = bytes(r.choice((r.randrange(32, 127), r.randrange(32, 127), r.randrange(128, 216), 32)) for _ in range(r.randrange(0, 14)))
            if "Char" in name: args, arena = bytes([0, r.randrange(32, 216)]), b""
            elif "String" in name: args, arena = P(">I", ARENA), bytes([len(s)]) + s
            elif "Text" in name: k = r.randrange(3); args, arena = P(">hhI", len(s), k, ARENA), bytes(k) + s
            else: args, arena = P(">I", ARENA), b""
            a, b = d.both(w, args, arena, ret=ret)
            k = "plain" if not face else {1: "bold", 2: "italic", 4: "underline", 8: "outline", 16: "shadow", 32: "condense", 64: "extend"}.get(face, "mixed")
            t = tally.setdefault(k, [0, 0]); t[1] += 1
            if a is not None and b is not None and a == b: t[0] += 1
            else: first.setdefault(k, f"font {font} {size} face {face} depth {d.depth} {'old' if d.port == d.OLD else 'colour'} space {space} mode {struct.unpack('>h', mac.u.mem_read(d.port + 72, 2))[0]} {s!r}: " +
                                   (f"ROM: {mac.bad}" if a is None else "not done" if b is None else d.differ(a, b)))
        for k, (good, ran) in sorted(tally.items()):
            failed += good != ran
            print(f"{name + ' ' + k:24} {good}/{ran}" + (f"  {first[k][:420]}" if good != ran else ""))
    return failed


def mouse_of(mac):
    """Gives a Mac a mouse that goes where mac.script says, and a clock that goes on when read."""
    mac.script = []
    ends = {mac.vec(w): w for w in (0xA972, 0xA973, 0xA974, 0xA977)}
    L = lambda a: struct.unpack(">I", mac.u.mem_read(a & 0xFFFFFF, 4))[0]
    at = lambda h: L(h) & 0xFFFFFF

    def mouse(u, a, n, _):
        w, sp = ends.get(a), u.reg_read(UC_M68K_REG_A7)
        if not w: return
        args = sp + 4
        if w == 0xA972:
            port = at(at(mac.a5))
            b = at(L(port + 2)) + 6 if u.mem_read(port + 6, 1)[0] & 0x80 else port + 8
            top, left = struct.unpack(">hh", u.mem_read(b, 4))
            v, h = mac.script[0] if mac.script else (0, 0)
            u.mem_write(L(args) & 0xFFFFFF, P(">hh", v + top, h + left)); args += 4
        else:
            down = len(mac.script) > 1
            if not down and mac.held is None: mac.held = bytes(u.mem_read(Windows.SCREEN, Windows.ROW * Windows.H))      # just before it is let go
            if down: mac.script.pop(0)
            u.mem_write(args, bytes([down, 0]))
        back = L(sp)
        u.reg_write(UC_M68K_REG_A7, args); u.reg_write(UC_M68K_REG_PC, back)
    for a in ends: mac.u.hook_add(UC_HOOK_CODE, mouse, begin=a, end=a)
    mac.ticks = 0x10000

    def tick(u, acc, a, n, v, _):           # dragging waits for the next
        mac.ticks += 1; u.mem_write(0x16A, P(">I", mac.ticks))
    mac.u.hook_add(UC_HOOK_MEM_READ, tick, begin=0x16A, end=0x16D)


class Windows:
    """Windows of the standard kinds on a screen that is in the memory both sides have."""
    SCREEN, ROW, H, W, AT = 0xC81000, 1024, 480, 640, 0xC51000        # the screen is at F9001000
    KINDS = (0, 0, 1, 2, 3, 4, 5, 8, 8, 12)

    def __init__(self, mac, ours):
        self.mac, self.ours, u = mac, ours, mac.u
        L, at = self.long, self.at
        for size in (0x1000000, 0x7A000):
            try: u.mem_unmap(0xF9000000, size)
            except UcError: pass
        u.mem_map_ptr(0xF9000000, 0x7A000, UC_PROT_ALL, ctypes.addressof(mac.mem) + self.SCREEN - 0x1000)
        u.mem_write(0x9D6, bytes(4)); u.mem_write(0xBAA, P(">h", 20)); u.mem_write(0xA64, bytes(8)); u.mem_write(0xA6C, bytes(4)); u.mem_write(0xA84, bytes(4))
        u.mem_write(0x9F6, bytes(4)); u.mem_write(0x20B, bytes([u.mem_read(0x20B, 1)[0] & 0x7F]))     # DragHook; the desktop is DeskPattern
        mac.call(0xA8DE, P(">4hI", self.H, self.W, 20, 0, L(0x9EE)))
        for p in (L(0x9DE), L(0xD2C)):
            for k in (24, 28): mac.call(0xA8DE, P(">4hI", self.H, self.W, 0, 0, L(p + k)))
        u.mem_write(self.SCREEN, bytes(self.ROW * self.H))
        mac.call(0xA873, P(">I", L(0xD2C)))
        if not hasattr(mac, "script"): mouse_of(mac)        # the hooks are made once
        self.script = mac.script
        # The system adds how far the mouse was when somebody last dragged something: forget it.
        h = struct.unpack(">I", mac.call(0xA8D8, ret=4)["out"][:4])[0]
        for _ in range(2):
            self.script[:] = [(100, 100)]
            mac.call(0xA8DE, P(">4hI", 120, 120, 90, 90, h))
            x = mac.call(0xA905, P(">IhIIhhI", 0, 0, ARENA, ARENA, 100, 100, h), P(">4h", 0, 0, 480, 640), ret=4)
            off = x["out"][:4]
            if off == bytes(4): break
            at_ = bytes(mac.mem[:0x800000]).find(off)
            while at_ >= 0:
                if at_ & 1 == 0 and not STACK - 0x8000 < at_ < STACK: u.mem_write(at_, bytes(4))
                at_ = bytes(mac.mem[:0x800000]).find(off, at_ + 2)
        u.mem_write(self.SCREEN, bytes(self.ROW * self.H))
        self.clean = bytes(mac.mem[:0x1000000])
        # The insides of boxes and arrows are copied from small pictures, and CopyBits picks
        # another entry for AAAA AAAA AAAA and 9999 9999 CCCC than RGBForeColor does.
        self.grey = {(0xA9, 0xB9), (0x20, 0x99)}

    def other_layer(self, i, rom, ours):
        """Where the Finder's windows are, the system does not paint the desktop."""
        y, x = divmod(i, self.ROW)
        return y < 236 and x >= 7 and ours in (0, 255) and (y, x) not in self.covered

    def long(self, a): return struct.unpack(">I", self.mac.u.mem_read(a & 0xFFFFFF, 4))[0]
    def at(self, h): return self.long(h) & 0xFFFFFF

    def new(self, k, kind, box, title, show=1, go_away=1, colour=1, behind=0xFFFFFFFF):
        t, l, b, r = box
        return P(">IHIHHIII", 0x1234 + k, go_away << 8, behind, kind, show << 8, ARENA + 16, ARENA, self.AT + 0x200 * k), P(">4h", t, l, b, r) + bytes(8) + bytes([len(title)]) + title, 0xAA45 if colour else 0xA913

    def box(self, r):
        t, l = r.randrange(30, 380), r.randrange(-60, 560)
        return t, l, t + r.randrange(40, 220), l + r.randrange(60, 380)

    def title(self, r): return r.choice((b"Untitled", b"A", b"", b"Maze Wars", b"Read Me First"))

    def setup(self, r, n):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        self.n = n
        for k in range(n):
            stack, arena, w = self.new(k, r.choice(self.KINDS), self.box(r), self.title(r), r.random() < .8, r.random() < .7, r.random() < .7)
            if self.mac.call(w, stack, arena, ret=4) is None: return False
        return True

    def see(self, peek):
        long_ = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0] & 0xFFFFFF
        word = lambda a: struct.unpack(">h", peek(a & 0xFFFFFF, 2))[0]
        region = lambda h: (lambda a: struct.unpack(f">{max(5, word(a) // 2)}h", peek(a, max(10, word(a) & 0x1FFE)))[1:])(long_(h))
        out, w = {}, long_(0x9D6)
        out["order"] = order = []
        while w and len(order) < 12:
            k = (w - self.AT) / 512
            order.append(k)
            b = long_(long_(w + 2)) + 6 if peek(w + 6, 1)[0] & 0x80 else w + 8
            title = long_(long_(w + 134))
            out[k] = dict(kind=word(w + 108), flags=[bool(c) for c in peek(w + 110, 4)], title=peek(title + 1, peek(title, 1)[0]), width=word(w + 138), refcon=long_(w + 152), bounds=struct.unpack(">4h", peek(b, 8)),
                          rect=struct.unpack(">4h", peek(w + 16, 8)), structure=region(long_(w + 114)), content=region(long_(w + 118)), update=region(long_(w + 122)), vis=region(long_(w + 24)), clip=region(long_(w + 28)))
            w = long_(w + 144)
        out["activate"], out["deactivate"] = [(long_(a) - self.AT) / 512 for a in (0xA64, 0xA68)]
        out["port"] = long_(long_(self.mac.a5))
        return out

    def both(self, w, stack, arena, ret=0, script=()):
        mac, ours = self.mac, self.ours
        ours.poke(0, mac.mem[:0x1000000]); ours.lib.handles_reset()
        ctypes.c_int.in_dll(ours.lib, "toolbox_missing").value = 0
        ctypes.c_int.in_dll(ours.lib, "mouse_at").value = 0; ctypes.c_int.in_dll(ours.lib, "mouse_moves").value = len(script)
        points = (ctypes.c_int * 128).in_dll(ours.lib, "mouse_points")
        for i, (v, h) in enumerate(script): points[2 * i], points[2 * i + 1] = v, h
        self.script[:] = script
        mac.held = None; ctypes.c_int.in_dll(ours.lib, "mouse_seen").value = 0
        self.before = bytes(mac.u.mem_read(self.SCREEN, self.ROW * self.H))
        x, y = mac.call(w, stack, arena, ret=ret), ours.call(w, stack, arena, ret=ret)
        lost = ctypes.c_int.in_dll(ours.lib, "toolbox_missing").value
        return f"ROM: {mac.bad}" if x is None else "not done" if y is None else f"calls {lost:04x}" if lost else (x, y)

    def compare(self, w, stack, arena, ret=0, script=()):
        """What differs after a call, None if nothing does."""
        got = self.both(w, stack, arena, ret, script)
        if isinstance(got, str): return got
        (x, y), mac, ours = got, self.mac, self.ours
        a, b = self.see(lambda q, n: bytes(mac.u.mem_read(q, n))), self.see(ours.peek)
        if w == 0xA905 and x["out"][:4] == b"\x80\0" * 2:        # dragged away: the region may be anywhere
            for q in (a, b):
                for v in q.values():
                    if isinstance(v, dict): v["structure"] = ()
        if w == 0xA92D:         # the ROM leaves a closed window in CurDeactive
            for q in (a, b): q["deactivate"] = -1 if q["deactivate"] not in q["order"] else q["deactivate"]
        if x["sp"] != y["sp"]: return f"sp {x['sp']}/{y['sp']}"
        if x["out"][:ret] != y["out"][:ret] and ret != 2 or ret == 2 and x["out"][:self.half] != y["out"][:self.half]: return f"result {x['out'][:ret].hex()}/{y['out'][:ret].hex()}"
        if x["arena"][:8] != y["arena"][:8]: return f"out {x['arena'][:8].hex()}/{y['arena'][:8].hex()}"
        for k in a:
            if a[k] != b.get(k):
                if isinstance(a[k], dict) and k in b: return f"window {k:g} " + "; ".join(f"{q}: {a[k][q]}/{b[k][q]}"[:400] for q in a[k] if a[k][q] != b[k][q])
                return f"{k}: {a[k]}/{b.get(k)}"
        for p, q, when in ((mac.held, bytes((ctypes.c_ubyte * (1024 * 480)).in_dll(ours.lib, "mouse_screen")), " while held"), (bytes(mac.u.mem_read(self.SCREEN, self.ROW * self.H)), ours.peek(self.SCREEN, self.ROW * self.H), "")):
            if p is None or p == q: continue
            self.covered = set()
            for v in a.values():
                if isinstance(v, dict) and v["flags"][0] and v["structure"]: self.covered |= pixels(v["structure"], self.H, self.W)
            d = [i for i, (c, e) in enumerate(zip(p, q)) if c != e and (c, e) not in self.grey and not self.other_layer(i, c, e)]
            if not d: continue
            rows, cols = [i // self.ROW for i in d], [i % self.ROW for i in d]
            self.shots = p, q
            return f"{len(d)} pixels in {min(rows), min(cols), max(rows) + 1, max(cols) + 1}, first {rows[0], cols[0]}: {p[d[0]]:02x}/{q[d[0]]:02x}" + when
        return None


def pixels(region, height, width):
    """The pixels of a region, without its size word."""
    t, l, b, q = region[:4]
    if len(region) < 6: return {(y, x) for y in range(max(t, 0), min(b, height)) for x in range(max(l, 0), min(q, width))}
    out, on, i, last = set(), set(), 4, t
    while region[i] != 32767:
        y = region[i]; i += 1
        for v in range(max(last, 0), min(y, height)):
            cols = sorted(on)
            for c, e in zip(cols[::2], cols[1::2]): out |= {(v, x) for x in range(max(c, 0), min(e, width))}
        while region[i] != 32767: on ^= {region[i]}; i += 1
        i += 1; last = y
    return out


def windows(mac, ours, r, n, only, ready, system):
    names = ("NewWindow", "ShowHide", "ShowWindow", "HideWindow", "SelectWindow", "BringToFront", "SendBehind", "HiliteWindow", "MoveWindow", "SizeWindow", "ZoomWindow", "CloseWindow",
             "DrawGrowIcon", "SetWTitle", "InvalRect", "ValidRect", "BeginUpdate", "EndUpdate", "CheckUpdate", "FindWindow", "FrontWindow", "PaintOne", "PaintBehind", "CalcVis", "CalcVisBehind",
             "ClipAbove", "GetWVariant", "TrackGoAway", "TrackBox", "DragGrayRgn", "DragWindow", "GrowWindow")
    if not system or not ready or (only and not set(only) & set(names)): return 0
    mac.limit = 60000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"wctb", b"itl2", b"itl0", b"itl1") or (kind in (b"pmap", b"pixs") and rid < -14000))
    before = bytes(mac.mem[:0x1000000])
    d, failed = Windows(mac, ours), 0
    for i, ((kind, rid), h) in enumerate(given.have.items()):
        if kind in (b"WDEF", b"wctb"): ours.lib.add_font(200 + i, struct.unpack(">I", kind)[0], rid, h)
    for name in names:
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            if not d.setup(r, r.randrange(1, 5)): first = first or f"ROM: {mac.bad}"; continue
            k = r.randrange(d.n); w = d.AT + 512 * k
            on, ret, arena, script, d.half = r.random() < .5, 0, b"", (), 1
            pt = r.randrange(0, 480), r.randrange(0, 640)
            box = struct.unpack(">4h", mac.u.mem_read(d.at(d.long(w + 114)) + 2, 8)) if d.long(w + 114) else (0, 0, 0, 0)
            near = r.randrange(box[0] - 3, max(box[0] + 30, 1)), r.randrange(box[1] - 3, box[3] + 3)
            if r.random() < .6: pt = near
            one = P(">I", w)
            mac.call(0xA873, r.choice((one, P(">I", d.long(0xD2C)), P(">I", d.long(0x9DE)))))
            trap = {"ShowWindow": 0xA915, "HideWindow": 0xA916, "SelectWindow": 0xA91F, "BringToFront": 0xA920, "CloseWindow": 0xA92D, "DrawGrowIcon": 0xA904, "BeginUpdate": 0xA922, "EndUpdate": 0xA923,
                    "CalcVis": 0xA909, "ClipAbove": 0xA90B}.get(name)
            if name == "EndUpdate": mac.call(0xA922, one)
            if trap: call = trap, one
            elif name == "NewWindow":
                stack, arena, t = d.new(d.n, r.choice(d.KINDS), d.box(r), d.title(r), r.random() < .8, r.random() < .7, r.random() < .7, r.choice((0xFFFFFFFF, 0xFFFFFFFF, 0, w)))
                call, ret = (t, stack), 4
            elif name == "ShowHide": call = 0xA908, P(">HI", on << 8, w)
            elif name == "HiliteWindow": call = 0xA91C, P(">HI", on << 8, w)
            elif name == "SendBehind": call = 0xA921, P(">I", r.choice([0, 0] + [d.AT + 512 * i for i in range(k)])) + one
            elif name == "MoveWindow": call = 0xA91B, P(">HhhI", on << 8, r.randrange(30, 420), r.randrange(-60, 600), w)
            elif name == "SizeWindow": call = 0xA91D, P(">HhhI", on << 8, r.randrange(40, 300), r.randrange(60, 400), w)
            elif name == "ZoomWindow":
                if not mac.u.mem_read(mac.call(0xA80A, one, ret=2) and w + 113, 1)[0]: continue
                mac.call(0xA91F, one); mac.call(0xA873, one)    # the ROM needs it to be in front, and the port
                call = 0xA83A, P(">HhI", on << 8, r.choice((7, 8)), w)
            elif name == "SetWTitle": arena = bytes(16) + (lambda t: bytes([len(t)]) + t)(d.title(r)); call = 0xA91A, P(">I", ARENA + 16) + one
            elif name in ("InvalRect", "ValidRect"):
                mac.call(0xA873, one)
                arena = P(">4h", *box_of(r)); call = 0xA928 if name == "InvalRect" else 0xA92A, P(">I", ARENA)
            elif name == "CheckUpdate": call, ret = (0xA911, P(">I", ARENA)), 2
            elif name == "FindWindow": call, ret, d.half = (0xA92C, P(">Ihh", ARENA, *pt)), 2, 2
            elif name == "FrontWindow": call, ret = (0xA924, b""), 4
            elif name in ("PaintOne", "PaintBehind", "CalcVisBehind"):
                g = d.long(0x9EE) if r.random() < .3 else d.long(w + 114)
                call = {"PaintOne": 0xA90C, "PaintBehind": 0xA90D, "CalcVisBehind": 0xA90A}[name], P(">I", g) + P(">I", r.choice((w, w, 0)) if name == "PaintOne" else w)
            elif name == "GetWVariant": call, ret, d.half = (0xA80A, one), 2, 2
            elif name in ("TrackGoAway", "TrackBox"):
                mac.call(0xA91F, one)
                script = [(box[0] + r.randrange(3, 18), box[1] + r.randrange(5, 25) if name == "TrackGoAway" or on else box[3] - r.randrange(5, 25)) for _ in range(r.randrange(1, 6))]
                if box[1] < 0: continue
                t, l, b, q = box        # the button goes down in the box
                script[0] = t + 8, l + 12 if name == "TrackGoAway" or on else q - 15
                call, ret = (0xA91E if name == "TrackGoAway" else 0xA83B, (b"" if name == "TrackGoAway" else P(">h", r.choice((7, 8)))) + P(">hh", *script[0]) + one), 2
            else:
                v, h = pt = box[0] + r.randrange(0, 15), box[1] + r.randrange(5, 60)
                script = [(v, h)]
                for _ in range(r.randrange(1, 6)): script.append((script[-1][0] + r.randrange(-40, 60), script[-1][1] + r.randrange(-60, 60)))
                if r.random() < .5: script.append(script[-1])
                if name == "DragWindow": arena, call = P(">4h", 24, 4, 476, 636), (0xA925, P(">Ihh", ARENA, v, h) + one)
                elif name == "GrowWindow": arena, call, ret = P(">4h", r.randrange(40, 90), r.randrange(50, 90), r.randrange(200, 500), r.randrange(200, 600)), (0xA92B, P(">Ihh", ARENA, v, h) + one), 4
                else:
                    mac.call(0xA873, P(">I", d.long(0xD2C))); mac.call(0xA879, P(">I", d.long(0x9EE)))
                    arena = P(">8h", min(r.randrange(0, 100), v), min(r.randrange(0, 100), h), max(r.randrange(200, 480), v + 1), max(r.randrange(200, 640), h + 1), min(r.randrange(0, 50), v), min(r.randrange(0, 50), h), max(r.randrange(300, 480), v + 1), max(r.randrange(300, 640), h + 1))
                    call, ret = (0xA905, P(">IhIIhhI", 0, r.choice((0, 0, 1, 2)), ARENA + 8, ARENA, v, h, d.long(w + 114))), 4
            was = d.see(lambda q, n: bytes(mac.u.mem_read(q, n)))
            said = d.compare(*call, arena, ret=ret, script=script)
            ran += 1
            if said:
                bad += 1
                if not first or len(said) < len(first) - 60:
                    first = f"{said}  [window {k} {call[1].hex()} arena {arena[:32].hex()} {script or ''}; before " + " ".join(
                        f"{i:g}: kind {mac.u.mem_read(d.AT + int(512 * i) + 126, 1)[0]} visible, active, close {[int(v) for v in was[i]['flags'][:3]]} {was[i]['structure'][:4]}" for i in was["order"]) + "]"
                    d.keep = d.before, getattr(d, "shots", None)
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""))
        if bad and os.environ.get("SHOTS") and d.keep[1]:
            open(os.environ["SHOTS"] + "/" + name + ".raw", "wb").write(d.keep[0] + b"".join(d.keep[1]))
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return failed


class Menus(Windows):
    """A menu bar of a few menus, without those that the system adds at its end."""
    def __init__(self, mac, ours):
        super().__init__(mac, ours)
        for p in (0x9DE, 0xD2C): mac.u.mem_write((self.long(p) & 0xFFFFFF) + 68, P(">4h", 0, 0, 1, 0))
        mac.call(0xA930); mac.call(0xA934)
        self.clean = bytes(mac.mem[:0x1000000])

    def items(self, r, n=None):
        out = []
        for _ in range(r.randrange(1, 7) if n is None else n):
            t = r.choice((b"Open", b"Quit", b"End Game", b"Net Play", b"W", b"Save As\xc9", b"(-", b"Item"))
            if t != b"(-":
                if r.random() < .3: t += b"/" + bytes([r.choice(b"ABCQXZabc1")])
                if r.random() < .15: t += b"<" + bytes([r.choice(b"BIUOS")])
                if r.random() < .15: t += b"!\x12"
                if r.random() < .1: t += b"^1"
                if r.random() < .2: t = b"(" + t
            out.append(t)
        return b";".join(out)

    def menu(self, r, mid, title, n=None):
        h = struct.unpack(">I", self.mac.call(0xA931, P(">Ih", ARENA, mid), bytes([len(title)]) + title, ret=4)["out"][:4])[0]
        t = self.items(r, n)
        self.mac.call(0xA933, P(">II", ARENA, h), bytes([len(t)]) + t)
        return h

    def setup(self, r, n):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        names = r.sample((b"View", b"File", b"Edit", b"Options", b"Font", b"Super Maze Wars"), n)
        self.have = [self.menu(r, i + 1, t) for i, t in enumerate(names)]
        for h in self.have: self.mac.call(0xA935, P(">hI", 0, h))
        for h in self.have:
            if r.random() < .15: self.mac.call(0xA93A, P(">hI", 0, h))
        self.mac.call(0xA937)
        return self.mac.bad is None

    def see(self, peek, extra=()):
        long_ = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0] & 0xFFFFFF
        word = lambda a: struct.unpack(">h", peek(a & 0xFFFFFF, 2))[0]

        def read(h):
            a = long_(h)
            title = peek(a + 15, peek(a + 14, 1)[0])
            at, items = a + 15 + len(title), []
            while peek(at, 1)[0] and len(items) < 40:
                k = peek(at, 1)[0]
                items.append((peek(at + 1, k), peek(at + 1 + k, 4).hex())); at += k + 5
            return dict(id=word(a), size=(word(a + 2), word(a + 4)), flags=f"{long_(a + 10) | peek(a + 10, 1)[0] << 24:08x}", title=title, items=items)
        a, out = long_(long_(0xA1C) and 0xA1C), {}
        a = long_(a)
        n = word(a) // 6
        bar = [(long_(a + 6 + 6 * i), word(a + 10 + 6 * i)) for i in range(n)]
        bar = [(h, x) for h, x in bar if word(long_(h)) > -16000]
        out["bar"] = [(word(long_(h)), x) for h, x in bar], word(a + 2)
        out["hierarchical"] = [word(long_(long_(a + 12 + 6 * n + 6 * i))) for i in range(word(a + 6 + 6 * n) // 6)]
        out["hierarchical"] = [i for i in out["hierarchical"] if i < 200]        # the system has its own
        out["lit"] = word(0xA26)
        for h in [h for h, _ in bar] + list(extra): out[f"menu {word(long_(h))}"] = read(h)
        out["port"] = long_(long_(self.mac.a5))
        return out

    def compare(self, w, stack, arena, ret=0, script=(), extra=(), handle=False):
        got = self.both(w, stack, arena, ret, script)
        if isinstance(got, str): return got
        (x, y), mac, ours = got, self.mac, self.ours
        new = [struct.unpack(">I", q["out"][:4])[0] for q in got] if handle else (0, 0)
        a, b = self.see(lambda q, n: bytes(mac.u.mem_read(q, n)), list(extra) + [h for h in new[:1] if h]), self.see(ours.peek, list(extra) + [h for h in new[1:] if h])
        if x["sp"] != y["sp"]: return f"sp {x['sp']}/{y['sp']}"
        if ret and not handle and x["out"][:ret] != y["out"][:ret]: return f"result {x['out'][:ret].hex()}/{y['out'][:ret].hex()}"
        if x["arena"][128:160] != y["arena"][128:160]: return f"out {x['arena'][128:160].hex()}/{y['arena'][128:160].hex()}"
        if w == 0xA93D:                         # ours measures them all to see whether one has to scroll
            for k in b:
                if isinstance(b[k], dict) and a[k]["size"] == (-1, -1): b[k]["size"] = (-1, -1)
        if w == 0xA80B:                         # the ROM does not note the size
            for v in (*a.values(), *b.values()):
                if isinstance(v, dict): v["size"] = None
        for k in a:
            if a[k] != b.get(k): return f"{k}: " + (f"{a[k]}/{b.get(k)}" if not isinstance(a[k], dict) or k not in b else "; ".join(f"{q} {a[k][q]}/{b[k][q]}" for q in a[k] if a[k][q] != b[k][q]))
        for p, q, when in ((mac.held, bytes((ctypes.c_ubyte * (1024 * 480)).in_dll(ours.lib, "mouse_screen")), " while open"), (bytes(mac.u.mem_read(self.SCREEN, self.ROW * self.H)), ours.peek(self.SCREEN, self.ROW * self.H), "")):
            if p is None: continue
            said = self.pixels_differ(p, q)
            if said: return said + when
        return None

    def pixels_differ(self, p, q):
        d = [i for i, (c, e) in enumerate(zip(p, q)) if c != e and i % self.ROW < 565]
        if d:
            rows, cols = [i // self.ROW for i in d], [i % self.ROW for i in d]
            self.shots = p, q
            return f"{len(d)} pixels in {min(rows), min(cols), max(rows) + 1, max(cols) + 1}, first {rows[0], cols[0]}: {p[d[0]]:02x}/{q[d[0]]:02x}"
        return None


def menus(mac, ours, r, n, only, ready, system):
    names = ("NewMenu", "AppendMenu", "InsMenuItem", "DelMenuItem", "SetItem", "GetItem", "CheckItem", "SetItmMark", "SetItmIcon", "SetItmStyle", "GetItmMark", "GetItmIcon", "GetItmStyle", "EnableItem", "DisableItem",
             "CountMItems", "CalcMenuSize", "GetMHandle", "InsertMenu", "DeleteMenu", "ClearMenuBar", "SetMenuBar", "MenuKey", "DrawMenuBar", "HiliteMenu", "FlashMenuBar", "MenuSelect", "PopUpMenuSelect")
    if not system or not ready or (only and not set(only) & set(names)): return 0
    mac.limit = 60000000
    Resources(mac, system, lambda kind, rid: kind in (b"MDEF", b"MBDF", b"mctb", b"STR ", b"itl2", b"itl0", b"itl1", b"SICN", b"ICON"))
    before = bytes(mac.mem[:0x1000000])
    d, failed = Menus(mac, ours), 0
    ours.lib.add_font(199, struct.unpack(">I", b"MDEF")[0], 0, 0x1000)
    for name in names:
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            if not d.setup(r, r.randrange(1, 5)): first = first or f"ROM: {mac.bad}"; continue
            k = r.randrange(len(d.have)); h = d.have[k]
            items = mac.call(0xA950, P(">I", h), ret=2)["out"][:2]
            i = r.randrange(1, struct.unpack(">h", items)[0] + 2)
            one, ret, arena, script, more = P(">I", h), 0, b"", (), {}
            text = lambda t: bytes([len(t)]) + t
            get = {"GetItem": 0xA946, "GetItmMark": 0xA943, "GetItmIcon": 0xA93F, "GetItmStyle": 0xA941}.get(name)
            if name == "NewMenu": call, ret, more, arena = (0xA931, P(">Ih", ARENA, 77)), 4, dict(handle=True), text(b"Another")
            elif name == "AppendMenu": arena, call = text(d.items(r)), (0xA933, P(">II", ARENA, h))
            elif name == "InsMenuItem": arena, call = text(d.items(r, r.choice((1, 1, 2, 3)))), (0xA826, P(">hII", r.randrange(0, i + 1), ARENA, h))
            elif name == "DelMenuItem": call = 0xA952, P(">hI", i, h)
            elif name == "SetItem": arena, call = text(r.choice((b"X", b"A longer one", b"/;("))), (0xA947, P(">IhI", ARENA, i, h))
            elif get: call = get, P(">IhI", ARENA + 128, i, h)
            elif name == "CheckItem": call = 0xA945, P(">HhI", r.choice((0, 256)), i, h)
            elif name == "SetItmMark": call = 0xA944, P(">HhI", r.choice((0, 0x12, 65)), i, h)
            elif name == "SetItmIcon": call = 0xA940, P(">HhI", r.choice((0, 1, 3)), i, h)
            elif name == "SetItmStyle": call = 0xA942, P(">HhI", r.randrange(32), i, h)
            elif name in ("EnableItem", "DisableItem"): call = 0xA939 if name[0] == "E" else 0xA93A, P(">hI", r.choice((0, i)), h)
            elif name == "CountMItems": call, ret = (0xA950, one), 2
            elif name == "CalcMenuSize": call = 0xA948, one
            elif name == "GetMHandle": call, ret = (0xA949, P(">h", r.randrange(1, 7))), 4
            elif name == "InsertMenu": h = d.menu(r, r.choice((9, 9, 9, 2)), b"Extra"); call, more = (0xA935, P(">hI", r.choice((0, 0, -1, 1, 2)), h)), dict(extra=[h])
            elif name == "DeleteMenu":
                if r.random() < .3: mac.call(0xA935, P(">hI", -1, d.menu(r, 9, b"Extra")))
                call = 0xA936, P(">h", r.choice((1, 2, 3, 9)))
            elif name == "ClearMenuBar": call = 0xA934, b""
            elif name == "SetMenuBar":
                old = mac.call(0xA93B, ret=4)["out"][:4]; mac.call(0xA936, P(">h", 1)); call = 0xA93C, old
            elif name == "MenuKey": call, ret = (0xA93E, P(">H", r.choice(b"ABCQXZabcqz1-"))), 4
            elif name == "DrawMenuBar": call = 0xA937, b""
            elif name == "HiliteMenu":
                if r.random() < .5: mac.call(0xA938, P(">h", r.randrange(1, 5)))
                call = 0xA938, P(">h", r.randrange(0, 6))
            elif name == "FlashMenuBar": call = 0xA94C, P(">h", r.choice((0, r.randrange(1, 5))))
            else:
                mac.u.mem_write(0xA24, P(">h", r.choice((0, 3))))
                if name == "MenuSelect":
                    left = d.see(lambda q, c: bytes(mac.u.mem_read(q, c)))["bar"][0]
                    x = r.choice(left)[1] + r.randrange(0, 20)
                    script = [(r.randrange(1, 18), x)]
                    if r.random() < .3: script.append((r.randrange(1, 18), r.choice(left)[1] + 9))
                    for _ in range(r.randrange(1, 4)): script.append((r.randrange(20, 140), script[-1][1] + r.randrange(-10, 40)))
                    if r.random() < .1: script.append((300, 400))
                    call, ret = (0xA93D, P(">hh", *script[0])), 4
                else:
                    h = d.menu(r, 9, b"Extra"); mac.call(0xA935, P(">hI", -1, h))       # or the ROM does nothing
                    i = r.randrange(1, struct.unpack(">h", mac.call(0xA950, P(">I", h), ret=2)["out"][:2])[0] + 1)
                    top, x = r.randrange(160, 330), r.randrange(5, 420)      # where it fits: the ROM scrolls others
                    script = [(top + 8, x + 20)]
                    for _ in range(r.randrange(1, 4)): script.append((top + r.randrange(-60, 80), x + r.randrange(-5, 80)))
                    call, ret = (0xA80B, P(">hhhI", i, x, top, h)), 4
            if script: script = [q for q in script for _ in (0, 1)]
            said = d.compare(*call, arena, ret=ret, script=script, **more)
            ran += 1
            if said:
                bad += 1
                if not first or len(said) < len(first) - 60:
                    was = d.see(lambda q, c: bytes(mac.u.mem_read(q, c)))
                    first = f"{said}  [{call[1].hex()} arena {arena[:40]} {script or ''}; item {i} of {k + 1}]"
                    d.keep = d.before, getattr(d, "shots", None)
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""))
        if bad and os.environ.get("SHOTS") and d.keep[1]:
            open(os.environ["SHOTS"] + "/" + name + ".raw", "wb").write(d.keep[0] + b"".join(d.keep[1]))
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return failed


class Controls(Windows):
    """A window with a few controls of the standard kinds."""
    def __init__(self, mac, ours):
        super().__init__(mac, ours)
        stack, arena, w = self.new(0, 2, (40, 20, 460, 620), b"")
        mac.call(w, stack, arena, ret=4); mac.call(0xA873, P(">I", self.AT))
        self.clean = bytes(mac.mem[:0x1000000])

    def control(self, r, kind=None):
        """The arguments of NewControl."""
        kind = r.choice((0, 0, 1, 2, 16, 16)) if kind is None else kind
        t, l = r.randrange(0, 380), r.randrange(0, 480)
        h, w = ((16, r.randrange(60, 200)) if r.random() < .5 else (r.randrange(60, 200), 16)) if kind == 16 else (r.choice((16, 18, 20, 20, 24)), r.randrange(100 if kind == 0 else 40, 130))        # a button's title has room
        low = r.choice((0, 0, 0, 3, -5)); high = low + r.choice((0, 1, 10, 100, 300)) if kind == 16 else 1
        value = r.randrange(low, high + 1) if kind == 16 else r.randrange(2)
        title = b"" if kind == 16 else r.choice((b"OK", b"Cancel", b"Check me", b"A"))
        return (P(">IhhhhHIII", 7, kind, high, 0 if kind < 16 else low, value, (r.random() < .85) << 8, ARENA + 16, ARENA, self.AT),
                P(">4h", t, l, t + h, l + w) + bytes(8) + bytes([len(title)]) + title)

    def setup(self, r, n):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        self.have = []
        for _ in range(n):
            x = self.mac.call(0xA954, *self.control(r), ret=4)
            if x is None: return False
            self.have.append(struct.unpack(">I", x["out"][:4])[0])
            if r.random() < .15: self.mac.call(0xA95D, P(">hI", 255, self.have[-1]))
        return True

    def see(self, peek):
        long_ = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0] & 0xFFFFFF
        out, c, aux = {"port": long_(long_(self.mac.a5))}, long_(self.AT + 140), {}
        at = lambda h: long_(h)
        while c and len(out) < 12:
            q = at(c)
            rect, flags = struct.unpack(">4h", peek(q + 8, 8)), peek(q + 16, 2)
            out[f"control {len(out) - 1}"] = dict(rect=rect, flags=(bool(flags[0]), flags[1]), values=struct.unpack(">3h", peek(q + 18, 6)), refcon=long_(q + 36), title=peek(q + 41, peek(q + 40, 1)[0]))
            c = long_(q)
        p = self.AT
        out["text"] = peek(p + 68, 8), peek(p + 48, 10), peek(p + 36, 12), peek(p + 80, 8)
        u = long_(long_(p + 122))
        out["update"] = struct.unpack(f">{struct.unpack('>H', peek(u, 2))[0] // 2}h", peek(u, struct.unpack(">H", peek(u, 2))[0]))
        return out

    def compare(self, w, stack, arena, ret=0, script=(), handle=False):
        got = self.both(w, stack, arena, ret, script)
        if isinstance(got, str): return got
        (x, y), mac, ours = got, self.mac, self.ours
        a, b = self.see(lambda q, n: bytes(mac.u.mem_read(q, n))), self.see(ours.peek)
        if x["sp"] != y["sp"]: return f"sp {x['sp']}/{y['sp']}"
        if ret and not handle and x["out"][:ret] != y["out"][:ret]: return f"result {x['out'][:ret].hex()}/{y['out'][:ret].hex()}"
        if x["arena"][128:160] != y["arena"][128:160]: return f"out {x['arena'][128:160].hex()}/{y['arena'][128:160].hex()}"
        for k in a:
            if a[k] != b.get(k): return f"{k}: " + (f"{a[k]}/{b.get(k)}" if not isinstance(a[k], dict) or k not in b else "; ".join(f"{q} {a[k][q]}/{b[k][q]}" for q in a[k] if a[k][q] != b[k][q]))
        for p, q, when in ((mac.held, bytes((ctypes.c_ubyte * (1024 * 480)).in_dll(ours.lib, "mouse_screen")), " while held"), (bytes(mac.u.mem_read(self.SCREEN, self.ROW * self.H)), ours.peek(self.SCREEN, self.ROW * self.H), "")):
            if p is None: continue
            d = [i for i, (c, e) in enumerate(zip(p, q)) if c != e and (c, e) not in self.grey]
            if d:
                rows, cols = [i // self.ROW for i in d], [i % self.ROW for i in d]
                self.shots = p, q
                return f"{len(d)} pixels in {min(rows), min(cols), max(rows) + 1, max(cols) + 1}, first {rows[0], cols[0]}: {p[d[0]]:02x}/{q[d[0]]:02x}" + when
        return None


def controls(mac, ours, r, n, only, ready, system):
    names = ("NewControl", "DisposeControl", "KillControls", "ShowControl", "HideControl", "MoveControl", "SizeControl", "HiliteControl", "GetCTitle", "SetCTitle", "GetCtlValue", "SetCtlValue", "SetMinCtl", "SetMaxCtl",
             "TestControl", "FindControl", "DrawControls", "Draw1Control", "TrackControl", "DragControl", "GetCVariant", "SetCRefCon", "GetCRefCon")
    if not system or not ready or (only and not set(only) & set(names)): return 0
    mac.limit = 60000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"CDEF", b"wctb", b"cctb", b"PAT ", b"itl2") or (kind in (b"pmap", b"pixs", b"clut") and rid < 0))
    before = bytes(mac.mem[:0x1000000])
    d, failed = Controls(mac, ours), 0
    for i, ((kind, rid), h) in enumerate([q for q in given.have.items() if q[0][0] in (b"WDEF", b"CDEF", b"cctb")]): ours.lib.add_font(160 + i, struct.unpack(">I", kind)[0], rid, h)
    ctypes.c_uint32.in_dll(ours.lib, "scroll_bars").value = given.have[b"CDEF", 1]
    for name in names:
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            if not d.setup(r, r.randrange(1, 5)): first = first or f"ROM: {mac.bad}"; continue
            k = r.randrange(len(d.have)); h = d.have[k]; at = d.at(h)
            t, l, b, q = rect = struct.unpack(">4h", mac.u.mem_read(at + 8, 8))
            low, high = struct.unpack(">2h", mac.u.mem_read(at + 20, 4))
            one, ret, arena, script, more = P(">I", h), 0, b"", (), {}
            inside = (r.randrange(t - 2, b + 2), r.randrange(l - 2, q + 2)) if r.random() < .9 else (r.randrange(400), r.randrange(600))
            text = lambda t: bytes([len(t)]) + t
            plain = {"DisposeControl": 0xA955, "ShowControl": 0xA957, "HideControl": 0xA958, "Draw1Control": 0xA96D}.get(name)
            if plain: call = plain, one
            elif name == "NewControl": (stack, arena), ret, more = d.control(r), 4, dict(handle=True); call = 0xA954, stack
            elif name in ("KillControls", "DrawControls"): call = 0xA956 if name[0] == "K" else 0xA969, P(">I", d.AT)
            elif name == "MoveControl": call = 0xA959, P(">hhI", r.randrange(0, 380), r.randrange(0, 480), h)
            elif name == "SizeControl": call = 0xA95C, P(">hhI", *((b - t, r.randrange(60, 200)) if q - l > 16 else (r.randrange(60, 200), 16)), h)
            elif name == "HiliteControl": call = 0xA95D, P(">hI", r.choice((0, 255, 255, 254, 10, 11)), h)
            elif name == "GetCTitle": call = 0xA95E, P(">I", ARENA + 128) + one
            elif name == "SetCTitle": call, arena = (0xA95F, P(">I", ARENA) + one), text(r.choice((b"New", b"Another title", b"")))
            elif name == "GetCtlValue": call, ret = (r.choice((0xA960, 0xA961, 0xA962)), one), 2
            elif name in ("SetCtlValue", "SetMinCtl", "SetMaxCtl"): call = {"C": 0xA963, "i": 0xA964, "a": 0xA965}[name[3] if name[3] == "C" else name[4]], P(">hI", r.choice((low, high, r.randrange(low - 3, high + 4))), h)
            elif name == "TestControl": call, ret = (0xA966, P(">hh", *inside) + one), 2
            elif name == "FindControl": call, ret, more = (0xA96C, P(">IIhh", ARENA + 128, d.AT, *inside)), 2, {}
            elif name == "GetCVariant": call, ret = (0xA809, one), 2
            elif name == "SetCRefCon": call = 0xA95B, P(">I", r.getrandbits(24)) + one
            elif name == "GetCRefCon": call, ret = (0xA95A, one), 4
            else:
                if mac.u.mem_read(at + 16, 2) != b"\xff\0": continue
                inside = r.randrange(t, b), r.randrange(l, q)
                script = [(inside[0] + 40, inside[1] + 20)]             # on the screen
                for _ in range(r.randrange(0, 4)): script.append((script[-1][0] + r.randrange(-12, 13), script[-1][1] + r.randrange(-12, 13)))
                script = [q for q in script for _ in (0, 1)]
                if name == "TrackControl": call, ret = (0xA968, P(">Ihh", 0, *inside) + one), 2
                else: call, arena = (0xA967, P(">hIIhhI", 0, ARENA + 8, ARENA, *inside, h)), P(">8h", 0, 0, 400, 590, 0, 0, 400, 590)
            said = d.compare(*call, arena, ret=ret, script=script, **more)
            ran += 1
            if said:
                bad += 1
                if not first or len(said) < len(first) - 60:
                    kind = struct.unpack(">h", mac.call(0xA809, one, ret=2)["out"][:2])[0] if name not in ("DisposeControl", "KillControls") else "?"
                    first = f"{said}  [{call[1].hex()} arena {arena[:32]} {script or ''}; kind {kind} {rect} {low}-{high}, {k} of {len(d.have)}]"
                    d.keep = d.before, getattr(d, "shots", None)
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""))
        if bad and os.environ.get("SHOTS") and d.keep[1]:
            open(os.environ["SHOTS"] + "/" + name + ".raw", "wb").write(d.keep[0] + b"".join(d.keep[1]))
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return failed


class Dialogs(Windows):
    """A dialog with a few items. What is not ours, TextEdit above all, is done by the same ROM
    on our side: in a second Mac whose memory is ours."""
    DIALOG = 2

    def __init__(self, mac, ours, fonts, given, files):
        super().__init__(mac, ours)
        self.other = Mac(*files, mem=ours.mem)
        try: self.other.u.mem_unmap(0xF9000000, 0x1000000)
        except UcError: pass
        self.other.u.mem_map_ptr(0xF9000000, 0x7A000, UC_PROT_ALL, ctypes.addressof(ours.mem) + self.SCREEN - 0x1000)
        for m in (fonts, given): m.hook(self.other)
        mouse_of(self.other); self.other.limit = mac.limit
        for m in (mac, self.other): self.events_of(m)
        u = mac.u
        u.mem_write(0x2F4, P(">I", 0x7FFFFFFF))                 # CaretTime: it does not blink
        u.mem_write(0xA9C, bytes(4)); u.mem_write(0xA98, bytes(4)); u.mem_write(0xAA0, bytes(16)); u.mem_write(0xAFA, bytes(2))
        # A user item: inverts its box.  pop the return, item, dialog; box of the item by GetDItem
        self.USER, self.FILTER = 0xC50800, 0xC50900
        u.mem_write(self.USER, bytes.fromhex("4e56fff0 2f2e000a 3f2e0008 486efff4 486efff8 486efff0 a98d"
                                             "2f2e000a a873 486efff0 a8a4 4e5e 205f 5c8f 4ed0".replace(" ", "")))
        self.clean = bytes(mac.mem[:0x1000000])
        self.calls = ctypes.CFUNCTYPE(None, ctypes.c_uint16)(self.trap), ctypes.CFUNCTYPE(None, ctypes.c_uint32)(self.jump)
        self.lost = None

    def events_of(self, mac):
        """GetNextEvent and the like give what mac.events has."""
        mac.events, mac.sounds = [], 0
        entries = {mac.vec(w): w for w in (0xA970, 0xA971, 0xA860, 0xA9B4, 0xA9C8, 0xA01F)}

        def event(u, a, n, _):
            w, sp = entries.get(a), u.reg_read(UC_M68K_REG_A7)
            if not w: return
            back = struct.unpack(">I", u.mem_read(sp, 4))[0]; args = sp + 4
            if w == 0xA01F:             # the dialog is in no heap
                if u.reg_read(UC_M68K_REG_A0) & 0xFFFFFF != self.AT: return
                mac.sounds += 100; u.reg_write(UC_M68K_REG_D0, 0)
            if w in (0xA970, 0xA971, 0xA860):
                if w == 0xA860: args += 8
                at, mask = struct.unpack(">IH", u.mem_read(args, 6)); args += 6
                e = mac.events.pop(0) if mac.events else None
                mac.shown.append(bytes(u.mem_read(self.SCREEN, self.ROW * self.H)))
                if e is None: mac.bad = mac.bad or "no more events"; u.emu_stop(); return
                mac.script[:] = e[1]
                mac.regions.append(self.update(lambda a, n: bytes(u.mem_read(a, n))))
                if len(e) > 2: u.mem_write(self.SCREEN + e[2] * self.ROW, b"\x33" * (200 * self.ROW))       # something was in front
                e = e[0] if e[0][2:6] != b"fron" else e[0][:2] + bytes(u.mem_read(0x9D6, 4)) + e[0][6:], e[1]        # an event of the front window
                u.mem_write(at & 0xFFFFFF, e[0]); u.mem_write(args, bytes([e[0][1] != 0, 0]))
            elif w == 0xA9C8: args += 2; mac.sounds += 1
            u.reg_write(UC_M68K_REG_A7, args); u.reg_write(UC_M68K_REG_PC, back)
        for a in entries: mac.u.hook_add(UC_HOOK_CODE, event, begin=a, end=a)

    def in_front(self): return self.long(0x9D6) & 0xFFFFFF == self.AT and self.mac.u.mem_read(self.AT + 110, 1)[0]     # any other window would be taken for a dialog

    def update(self, peek):
        """The update region of the front window."""
        L = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0]
        w = L(0x9D6)
        if not w: return b""
        q = L(L(w + 122)) & 0xFFFFFF
        return peek(q, struct.unpack(">H", peek(q, 2))[0] & 0x1FFE)

    def go(self, at, w=0):
        u, s, m = self.other.u, self.ours.s, self.other
        sp = s.a[7] - 4
        m.bad = None
        u.mem_write(sp & 0xFFFFFF if sp >> 24 == 0 else sp, P(">I", STOP))
        u.reg_write(UC_M68K_REG_SR, 0x2000)
        for i in range(8): u.reg_write(UC_M68K_REG_D0 + i, s.d[i]); u.reg_write(UC_M68K_REG_A0 + i, s.a[i])
        u.reg_write(UC_M68K_REG_A5, m.a5); u.reg_write(UC_M68K_REG_A7, sp)
        if w and not w & 0x800: u.reg_write(UC_M68K_REG_D1, w)
        try: u.emu_start(at, STOP, count=m.limit)
        except UcError as e: m.bad = m.bad or str(e)
        if m.bad or u.reg_read(UC_M68K_REG_PC) != STOP: self.lost = f"{w:04x}: {m.bad or 'does not end'}"; ctypes.c_int.in_dll(self.ours.lib, "gave_up").value = 1; return
        for i in range(8): s.d[i] = u.reg_read(UC_M68K_REG_D0 + i) & 0xFFFFFFFF; s.a[i] = u.reg_read(UC_M68K_REG_A0 + i) & 0xFFFFFFFF

    def trap(self, w): self.seen.append(w); self.go(self.other.vec(w), w)
    def jump(self, p): self.go(p)

    def items(self, r, width, height, n=None, edit=True):
        """An item list, as in a 'DITL'."""
        n = r.randrange(1, 7) if n is None else n
        out, y = P(">h", n - 1), 8
        for i in range(n):
            kind = r.choice((4, 4, 4, 5, 6, 8, 8, 16, 16, 32, 64, 0) if edit else (4, 5, 8, 8, 32))
            h, w = {4: (20, 70), 5: (16, 90), 6: (16, 90), 8: (r.choice((16, 32, 48)), r.randrange(40, 180)), 16: (r.choice((16, 32)), r.randrange(50, 150)), 32: (32, 32), 64: (30, 50), 0: (20, 40)}[kind]
            left = r.randrange(6, max(7, width - w - 6))
            t, l = (y, left) if r.random() < .9 else (r.randrange(0, height), left)
            y = t + h + r.choice((8, 10, 13)) if t == y else y
            if r.random() < .1: l += 16384
            text = {4: (b"OK", b"Cancel", b"Quit"), 5: (b"Check", b"On"), 6: (b"One", b"Two"), 8: (b"Save the changes?", b"Hello ^0 and ^1.", b"One\rTwo", b"A rather long line that has to be broken somewhere", b"", b"^2 gone ^", b"trailing   "),
                    16: (b"", b"Name", b"Some words that are long"), 32: (P(">h", 300),), 64: (P(">h", 300),), 0: (b"",)}[kind]
            text = r.choice(text)
            out += P(">I4hBB", 0, t, l, t + h, l + w, kind | (128 if r.random() < (.2 if kind < 8 and kind else .6) else 0), len(text)) + text + bytes(len(text) & 1)
        return out

    def new_dialog(self, r, k=0, n=None):
        t, l, h, w = r.randrange(40, 200), r.randrange(10, 250), r.randrange(80, 230), r.randrange(160, 340)
        data, kind = self.items(r, w, h, n), r.choice((1, 1, 2, 3, 0))
        x = self.mac.call(0xA122, d0=len(data)); m = self.mac.u
        m.mem_write(self.at(x["a0"]), data)
        title = self.title(r)
        return (P(">IIHIHHIII", x["a0"], 0x77, r.choice((0, 256)), r.choice((0xFFFFFFFF, 0xFFFFFFFF, 0)), kind, (r.random() < .9) << 8, ARENA + 16, ARENA, self.AT + 0x200 * k),
                P(">4h", t, l, t + h, l + w) + bytes(8) + bytes([len(title)]) + title)

    def setup(self, r, n=None):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        self.n, call = 3, self.mac.call
        texts = [r.choice((b"Bob", b"", b"a second one", b"X")) for _ in range(4)]
        if r.random() < .7: call(0xA98B, b"".join(P(">I", ARENA + 32 * k) for k in (3, 2, 1, 0)), b"".join((bytes([len(t)]) + t).ljust(32, b"\0") for t in texts))
        if r.random() < .4: call(*(lambda s, a, w: (w, s, a))(*self.new(1, 0, self.box(r), b"Behind")), ret=4)
        if call(r.choice((0xA97D, 0xAA4B)), *self.new_dialog(r, n=n), ret=4) is None: return False
        if r.random() < .15: call(*(lambda s, a, w: (w, s, a))(*self.new(2, 0, self.box(r), b"Before")), ret=4)
        self.list = self.at(self.long(self.AT + 156))
        self.count = struct.unpack(">h", self.mac.u.mem_read(self.list, 2))[0] + 1
        self.item, q = [], self.list + 2
        for _ in range(self.count):
            h, t, l, b, e, kind, size = struct.unpack(">I4hBB", self.mac.u.mem_read(q, 14))
            self.item.append((kind, (t, l, b, e), h))
            if not kind & 127 and r.random() < .7: self.mac.u.mem_write(q, P(">I", self.USER))
            q += 14 + (size + 1 & ~1)
        if r.random() < .7: call(0xA981, P(">I", self.AT)); call(0xA873, P(">I", self.AT)); call(0xA92A, P(">I", ARENA), P(">4h", -20, -20, 500, 600))
        call(0xA873, P(">I", r.choice((self.AT, self.long(0x9DE)))))
        return not self.mac.bad

    def see(self, peek):
        long_ = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0] & 0xFFFFFF
        out = super().see(peek)
        for k in out["order"]:
            p = int(self.AT + 512 * k); v = out[k]
            v["text"] = peek(p + 68, 8), peek(p + 52, 6), peek(p + 36, 12), peek(p + 80, 8)
            c, v["controls"] = long_(p + 140), []
            while c and len(v["controls"]) < 12:
                q = long_(c)
                v["controls"].append((struct.unpack(">4h", peek(q + 8, 8)), bool(peek(q + 16, 1)[0]), *struct.unpack(">B3h", peek(q + 17, 7)), long_(q + 36), peek(q + 41, peek(q + 40, 1)[0])))
                c = long_(q)
            if v["kind"] != self.DIALOG: continue
            q = long_(long_(p + 156)) if long_(p + 156) else 0
            v["fields"], v["items"] = struct.unpack(">2x2h", peek(p + 162, 6))[1:] + struct.unpack(">h", peek(p + 168, 2)), []
            for _ in range(struct.unpack(">h", peek(q, 2))[0] + 1 if q else 0):
                h, t, l, b, e, kind, size = struct.unpack(">I4hBB", peek(q + 2, 14))
                n = self.size(peek, h) if kind & 24 and h else 0
                v["items"].append((kind, (t, l, b, e), peek(long_(h), n) if kind & 24 and h else bool(h), peek(q + 16, size)))
                q += 14 + (size + 1 & ~1)
            te = long_(p + 160)
            if te:
                q = long_(te); n = struct.unpack(">h", peek(q + 60, 2))[0]
                v["edit"] = dict(dest=struct.unpack(">4h", peek(q, 8)), view=struct.unpack(">4h", peek(q + 8, 8)), height=struct.unpack(">2h", peek(q + 24, 4)), sel=struct.unpack(">2h", peek(q + 32, 4)), active=peek(q + 36, 2), just=peek(q + 58, 2), length=n,
                                 look=peek(q + 74, 8), port=long_(q + 82), lines=struct.unpack(">h", peek(q + 94, 2))[0])
            else: v["edit"] = None
        out["strings"] = [peek(long_(long_(0xAA0 + 4 * k)) + 1, peek(long_(long_(0xAA0 + 4 * k)), 1)[0]) if long_(0xAA0 + 4 * k) else None for k in range(4)]
        out["alert"] = peek(0xA98, 4)
        return out

    def size(self, peek, h):        # of a block in a 24-bit heap, from its header
        q = struct.unpack(">I", peek(h & 0xFFFFFF, 4))[0] & 0xFFFFFF
        tag, size = struct.unpack(">BI", b"%c" % peek(q - 8, 1)[0] + b"\0" + peek(q - 7, 3))
        return max(0, min(400, size - 8 - (tag & 15)))

    def both(self, w, stack, arena, ret=0, script=(), events=()):
        self.lost, self.seen = None, []
        for m in (self.mac, self.other): m.events, m.sounds, m.shown, m.regions = list(events), 0, [], []
        self.other.u.ctl_flush_tb(); self.other.script[:] = script; self.other.held = None; self.other.ticks = self.mac.ticks
        self.ours.lib.set_other(*self.calls)
        got = super().both(w, stack, arena, ret, script)
        self.ours.lib.set_other(None, None)
        return f"calls {self.lost}" if self.lost else got

    def compare(self, w, stack, arena, ret=0, script=(), events=(), half=False, handle=False, outs=(128, 160)):
        got = self.both(w, stack, arena, ret=ret, script=script, events=events)
        if isinstance(got, str): return got
        (x, y), mac, ours = got, self.mac, self.ours
        a, b = self.see(lambda q, n: bytes(mac.u.mem_read(q, n))), self.see(ours.peek)
        for q in (a, b): q["deactivate"] = -1 if q["deactivate"] not in q["order"] else q["deactivate"]
        if x["sp"] != y["sp"]: return f"sp {x['sp']}/{y['sp']}"
        n = 1 if half else ret
        if half and not x["out"][0] and w == 0xA9E7: x["arena"] = y["arena"] = b""         # a cell it did not find
        if not handle and x["out"][:n] != y["out"][:n]: return f"result {x['out'][:n].hex()}/{y['out'][:n].hex()}"
        if x["arena"][outs[0]:outs[1]] != y["arena"][outs[0]:outs[1]]: return f"out {x['arena'][outs[0]:outs[1]].hex()}/{y['arena'][outs[0]:outs[1]].hex()}"
        for k in a:
            if a[k] != b.get(k): return f"window {k}: " + "; ".join(f"{q} {a[k][q]}/{b[k][q]}"[:500] for q in a[k] if a[k][q] != b[k].get(q)) if isinstance(a[k], dict) and k in b else f"{k}: {a[k]}/{b.get(k)}"
        if mac.sounds != self.other.sounds: return f"beeps {mac.sounds}/{self.other.sounds}"
        if len(mac.events) != len(self.other.events): return f"events left {len(mac.events)}/{len(self.other.events)}"
        for k, (p, q) in enumerate(zip(mac.regions, self.other.regions)):
            if p != q: return f"update at event {k}: {[struct.unpack(f'>{len(e) // 2}h', e) for e in (p, q)]}"
        self.covered = set()
        for v in a.values():
            if isinstance(v, dict) and v.get("flags", [0])[0] and v.get("structure"): self.covered |= pixels(v["structure"], self.H, self.W)
        last = bytes(mac.u.mem_read(self.SCREEN, self.ROW * self.H)), ours.peek(self.SCREEN, self.ROW * self.H)
        for k, (p, q) in enumerate([*zip(mac.shown, self.other.shown), last]):
            if p == q: continue
            open_ = self.alert if w in (0xA985, 0xA986, 0xA987, 0xA988) and k < len(mac.shown) else (0, 0, 0, 0)
            d = [i for i, (c, e) in enumerate(zip(p, q)) if c != e and (c, e) not in self.grey and
                 (open_[0] <= i // self.ROW < open_[2] and open_[1] <= i % self.ROW < open_[3] or not self.other_layer(i, c, e))]
            if not d: continue
            rows, cols = [i // self.ROW for i in d], [i % self.ROW for i in d]
            self.shots = p, q
            return f"{len(d)} pixels in {min(rows), min(cols), max(rows) + 1, max(cols) + 1}, first {rows[0], cols[0]}: {p[d[0]]:02x}/{q[d[0]]:02x}" + (f" at event {k}" if k < len(mac.shown) else "")
        return None


def dialogs(mac, ours, r, n, only, ready, system, files):
    names = ("TETextBox", "NewDialog", "GetNewDialog", "CloseDialog", "DisposDialog", "DrawDialog", "UpdtDialog", "FindDItem", "GetDItem", "SetDItem", "ParamText", "GetIText", "SetIText", "SelIText", "HideDItem", "ShowDItem",
             "IsDialogEvent", "DialogSelect", "ModalDialog", "StopAlert", "NoteAlert", "CautionAlert", "Alert")
    if not system or not ready or (only and not set(only) & set(names)): return 0
    mac.limit = 60000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"CDEF", b"wctb", b"cctb", b"PAT ", b"itl2") or (kind in (b"pmap", b"pixs", b"clut") and rid < 0) or (kind in (b"ICON", b"cicn") and rid in (0, 1, 2)))
    picture = P(">h4h", 0, 0, 0, 30, 50) + bytes.fromhex("1101 a000 82 01 000a 0000 0000 001e 0032".replace(" ", "")) + bytes([0x31]) + P(">4h", 3, 4, 20, 41) + bytes([0x38]) + b"\xff"
    own = {(b"PICT", 300): picture, (b"ICON", 300): bytes(random.Random(5).randrange(256) for _ in range(128))}
    for k, v in own.items():
        h = mac.call(0xA122, d0=len(v))["a0"]; mac.u.mem_write(struct.unpack(">I", mac.u.mem_read(h, 4))[0] & 0xFFFFFF, v); given.add(mac, *k, h)
    before = bytes(mac.mem[:0x1000000])
    d, failed = Dialogs(mac, ours, ready, given, files), 0
    ids = [k for k in given.have if k[0] in (b"WDEF", b"CDEF", b"cctb", b"ICON", b"cicn", b"PICT")]
    for i, k in enumerate(ids): ours.lib.add_font(160 + i, struct.unpack(">I", k[0])[0], k[1], given.have[k])
    ctypes.c_uint32.in_dll(ours.lib, "scroll_bars").value = given.have[b"CDEF", 1]
    def template(slot, kind, rid, data):       # made anew for each case, as setup() puts the memory back
        h = mac.call(0xA122, d0=len(data))["a0"]; mac.u.mem_write(d.at(h), data)
        given.add(mac, kind, rid, h); ours.lib.add_font(slot, struct.unpack(">I", kind)[0], rid, h)
    for name in names:
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            if not d.setup(r): first = first or f"ROM: {mac.bad}"; continue
            i = r.randrange(1, d.count + 1) if r.random() < .95 else r.choice((0, d.count + 1))
            kind, (t, l, b, q), h = d.item[max(0, min(i, d.count) - 1)]
            one, ret, arena, more = P(">I", d.AT), 0, b"", {}
            v0, h0 = struct.unpack(">2h", mac.u.mem_read(d.at(d.long(d.AT + 2)) + 6 if mac.u.mem_read(d.AT + 6, 1)[0] & 0x80 else d.AT + 8, 4))
            inside = (r.randrange(t, b), r.randrange(l, q)) if r.random() < .9 and l < 8192 else (r.randrange(-20, 250), r.randrange(-20, 350))
            text = lambda t: bytes([len(t)]) + t
            when = lambda what, message, at=(0, 0), flags=0, path=(): (P(">hIIhhh", what, message, 0x10000, *at, flags), [(at[0], at[1])] + list(path))
            click = lambda at, flags=0: when(1, 0, (at[0] - v0, at[1] - h0), flags, [(at[0] - v0, at[1] - h0)] * 2)
            if name == "TETextBox":
                words = r.choice((b"Hello there my friend", b"One\rTwo\r\rThree", b"Supercalifragilistic expialidocious", b"", b"  lead and trail  ", b"A B C D E F G H I J K L M", b"end\r"))
                call, arena = (0xA9CE, P(">hIII", r.choice((0, 1, -1)), ARENA, len(words), ARENA + 16)), P(">4h", 10, 10, 10 + r.randrange(10, 80), 10 + r.randrange(30, 200)) + bytes(8) + words
                mac.call(0xA873, one)
            elif name == "NewDialog":
                ctypes.memmove(mac.mem, d.clean, len(d.clean)); mac.u.ctl_flush_tb()
                stack, arena = d.new_dialog(r); call, ret, more = (r.choice((0xA97D, 0xAA4B)), stack), 4, {}
            elif name in ("CloseDialog", "DisposDialog", "DrawDialog"): call = {"C": 0xA982, "i": 0xA983, "r": 0xA981}[name[0] if name[0] == "C" else name[1]], one
            elif name == "GetNewDialog":
                ctypes.memmove(mac.mem, d.clean, len(d.clean)); mac.u.ctl_flush_tb()
                high, wide, title = r.randrange(90, 200), r.randrange(160, 340), d.title(r)
                template(200, b"DLOG", 400, P(">4hhHHIhB", 50, 60, 50 + high, 60 + wide, r.choice((0, 1, 2, 3)), r.choice((0, 256)), r.choice((0, 256)), 0x55, 401, len(title)) + title)
                template(201, b"DITL", 401, d.items(r, wide, high))
                call, ret = (0xA97C, P(">IIh", 0xFFFFFFFF, d.AT, 400)), 4
            elif name == "UpdtDialog": call = 0xA978, P(">I", d.long(d.AT + 24)) + one
            elif name == "FindDItem": call, ret = (0xA984, P(">hh", *inside) + one), 2
            elif name == "GetDItem": call = 0xA98D, P(">IIIh", ARENA + 128, ARENA + 136, ARENA + 140, i) + one
            elif name == "SetDItem": call, arena = (0xA98E, P(">IIhh", ARENA, 0, r.choice((0, 128)), i) + one), P(">4h", 1, 2, 30, 40)
            elif name == "ParamText": call, arena = (0xA98B, b"".join(P(">I", r.choice((ARENA + 32 * k, ARENA + 32 * k, 0))) for k in (3, 2, 1, 0))), b"".join(text(r.choice((b"abc", b"", b"longer than before"))).ljust(32, b"\0") for _ in range(4))
            elif name in ("GetIText", "SetIText", "SelIText"):
                at = [k for k, e in enumerate(d.item) if e[0] & 127 in ((16,) if name == "SelIText" else (8, 16))]
                if not at: continue
                i = r.choice(at); h = d.item[i][2]
                if name == "GetIText": call = 0xA990, P(">II", ARENA + 128, h)
                elif name == "SetIText": call, arena = (0xA98F, P(">II", ARENA, h)), text(r.choice((b"New text", b"", b"Something that is a good deal longer")))
                else: call = 0xA97E, P(">hhh", *r.choice(((32767, 0), (2, 0), (3, 3), (0, 0))), i + 1) + one
            elif name in ("HideDItem", "ShowDItem"):
                if name[0] == "S" and r.random() < .7: mac.call(0xA827, P(">h", i) + one)
                call = 0xA827 if name[0] == "H" else 0xA828, P(">h", i) + one
            elif name in ("IsDialogEvent", "DialogSelect"):
                w = r.choice((0x200, 0)) * (r.random() < .3 and name[0] == "I") + d.AT
                e = r.choice((click(inside), click(inside), when(3, ord(r.choice("aB \t\x08\r\x1c"))), when(6, w), when(8, w, flags=r.choice((0, 1))), when(2, 0), when(0, 0)))
                if name == "DialogSelect" and struct.unpack(">h", mac.u.mem_read(d.AT + 108, 2))[0] != 2: continue
                if name == "DialogSelect" and not d.in_front(): continue
                call = (0xA97F, P(">I", ARENA)) if name[0] == "I" else (0xA980, P(">III", ARENA + 128, ARENA + 132, ARENA))
                ret, arena, more = 2, e[0], dict(half=True, script=e[1])
            else:
                happens = [click(inside), when(3, ord(r.choice("xY\x08\t"))), click((r.randrange(-60, 300), r.randrange(-60, 300))), when(3, 13), when(0, 0)]
                happens = [r.choice(happens) for _ in range(r.randrange(0, 4))]
                if name == "ModalDialog":
                    if not d.in_front(): continue
                    good = [e for e in d.item if e[0] & 127 in (4, 5, 6) and not e[0] & 128 and e[1][1] < 8192 and e[1][2] < 80]
                    if not good: continue
                    e = r.choice(good)[1]
                    call, more = (0xA991, P(">II", ARENA + 128, 0)), dict(events=happens + [click((e[0] + 5, e[1] + 5)), when(3, 13)] + [when(0, 0)])
                else:
                    top, left, high, wide = r.randrange(40, 200), r.randrange(10, 200), r.randrange(90, 160), r.randrange(220, 340)
                    d.alert = top - 8, left - 8, top + high + 8, left + wide + 8
                    template(200, b"ALRT", 400, P(">4hhH", top, left, top + high, left + wide, 401, r.choice((0x5555, 0x4444, 0xCDEF, 0x7654, 0xF721))))
                    words = r.choice((b"Save the changes to ^0?", b"^1", b"That did not work, and here is why"))
                    template(201, b"DITL", 401, P(">h", 2) + P(">I4hBB", 0, high - 30, wide - 80, high - 10, wide - 10, 4, 2) + b"OK" + P(">I4hBB", 0, high - 30, wide - 160, high - 10, wide - 90, 4, 6) + b"Cancel" +
                             P(">I4hBB", 0, 10, 75, 60, wide - 10, 136, len(words)) + words + bytes(len(words) & 1))
                    if r.random() < .5: mac.u.mem_write(0xA98, P(">hh", 400, r.randrange(4)))
                    call, ret = ({"S": 0xA986, "N": 0xA987, "C": 0xA988, "A": 0xA985}[name[0]], P(">Ih", 0, 400)), 2
                    more = dict(events=[r.choice((when(6, 0x66726F6E), when(6, 0x66726F6E) + (r.randrange(40, 250),), when(8, 0x66726F6E, flags=1))) for _ in range(r.randrange(3))] + [when(3, ord("x")), when(0, 0), when(3, 13), when(3, 13)])
            said = d.compare(*call, arena, ret=ret, **more)
            if said and mac.bad == d.other.bad == "no more events": continue
            ran += 1
            if said:
                bad += 1
                if os.environ.get("SHOTS") and hasattr(d, "shots"): open(f"{os.environ['SHOTS']}/{name}{bad}.raw", "wb").write(d.before + b"".join(d.shots))
                if os.environ.get("EACH") and bad < 5: print("   ", said[:110], call[1].hex()[-16:], arena[:16].hex(), [(k & 255, e) for k, e, _ in d.item])
                if not first or len(said) < len(first) - 60:
                    first = f"{said}  [{call[1].hex()} item {i} of {[(k & 255, e) for k, e, _ in d.item]} arena {arena[:16].hex()} {more}]"
                    d.keep = d.before, getattr(d, "shots", None)
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""), flush=True)
        if bad and os.environ.get("SHOTS") and d.keep[1]:
            open(os.environ["SHOTS"] + "/" + name + ".raw", "wb").write(d.keep[0] + b"".join(d.keep[1]))
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return failed


class Lists(Dialogs):
    """A window with one list, by the package of the System file on one side. LDEF 0 is ours,
    or in some of the cases the system's."""
    def __init__(self, mac, *a):
        super().__init__(mac, *a)
        self.window(random.Random(1))
        for family in (20, 21, 20):         # until the last family used is one of ours
            mac.u.mem_write(self.AT + 68, P(">4h", family, 0, 1, 12)); mac.call(0xA88D, bytes([0, 65]), ret=2)
        ctypes.memmove(ctypes.addressof(mac.mem) + self.SCREEN, self.clean[self.SCREEN:self.SCREEN + self.ROW * self.H], self.ROW * self.H)
        for a, b in ((0x9D6, 4), (0xA64, 8)): mac.u.mem_write(a, self.clean[a:a + b])
        self.clean = bytes(mac.mem[:0x1000000])

    coloured = .6
    quiet, made_now = False, ()         # no list to look at; the lists a call has made

    def both(self, *a, **k):
        got = super().both(*a, **k)
        if k.get("ret") == 4 and not isinstance(got, str) and self.fresh: self.made_now = [struct.unpack(">I", q["out"][:4])[0] for q in got]
        return got

    def see(self, peek):
        long_ = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0] & 0xFFFFFF
        out = super().see(peek)
        for v in out.values():
            if isinstance(v, dict) and "text" in v: v["text"] = v["text"][0], v["text"][1], v["text"][3]
        if self.quiet: return out
        q = long_(self.list if not self.made_now else self.made_now.pop(0))
        cells = max(0, struct.unpack(">h", peek(q + 84, 2))[0] // 2)
        index = struct.unpack(f">{min(cells, 900) + 1}H", peek(q + 86, 2 * min(cells, 900) + 2))
        h4 = lambda a: struct.unpack(">4h", peek(q + a, 8))
        out["list"] = dict(view=h4(0), port=long_(q + 8), indent=struct.unpack(">2h", peek(q + 12, 4)), cell=struct.unpack(">2h", peek(q + 16, 4)), shown=h4(20), bars=(bool(long_(q + 28)), bool(long_(q + 32))), bits=peek(q + 36, 4)[:2] + peek(q + 39, 1),
                           at=peek(q + 44, 8), last=struct.unpack(">2h", peek(q + 56, 4)), data=h4(72), cells=cells, index=[c & 0x7FFF for c in index], selected=[i for i, c in enumerate(index[:-1]) if c >> 15], text=peek(long_(long_(q + 80)), min(4000, index[-1] & 0x7FFF)))
        return out

    def made(self, r):
        """The arguments of LNew."""
        wide, high = r.randrange(50, 300), r.randrange(32, 200)
        t, l = r.randrange(0, 200), r.randrange(0, 250)
        left = top = 0              # the real one goes astray with anything else
        across = r.choice((1, 1, 1, 2, 4))
        data = top, left, top + r.choice((0, 1, 3, 8, 15, 30)), left + across
        size = r.choice((0, 16, 16, 20, 13)), r.choice((0, 0, wide // across or 1, 60, 45))
        v, h = r.random() < .8, r.random() < .3
        return (P(">HHHHIhhhII", v << 8, h << 8, (r.random() < .2) << 8, (r.random() < .85) << 8, self.AT, 0, *size, ARENA + 8, ARENA), P(">8h", t, l, t + high, l + wide, *data)), data

    def pack(self, selector, args, arena=b"", ret=0):
        return self.mac.call(0xA9E7, P(">h", selector) + args, arena, ret=ret)

    def window(self, r):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        self.n, call = 2, self.mac.call
        stack, arena, w = self.new(0, 2, (40, 20, 460, 620), b"", colour=r.random() < self.coloured)
        call(w, stack, arena, ret=4); self.mac.u.mem_write(self.AT + 68, P(">4h", *r.choice(((0, 0, 1, 0), (0, 0, 1, 0), (3, 0, 1, 9), (3, 0, 1, 12)))))
        call(0xA873, P(">I", self.AT)); call(0xA92A, P(">I", ARENA), P(">4h", -20, -20, 500, 600))

    def setup(self, r, n=None):
        self.window(r)
        (stack, arena), d = self.made(r)
        x = self.pack(68, stack, arena, 4)
        if x is None: return False
        self.list, u = struct.unpack(">I", x["out"][:4])[0], self.mac.u
        self.data = d
        flags = r.choice((0, 0, 0, 128, 64, 32, 8, 16, 4, 6, 2, r.randrange(256) & 0xFE)); u.mem_write(self.at(self.list) + 36, bytes([flags]))
        for _ in range(r.randrange(0, 9)):
            if d[2] == d[0]: break
            c = r.randrange(d[0], d[2]), r.randrange(d[1], d[3]); t = self.text(r)
            self.pack(88, P(">I2hhI", self.list, *c, len(t), ARENA), t)
        for _ in range(r.choice((0, 0, 1, 1, 2, 5))):
            if d[2] > d[0]: self.pack(92, P(">I2hH", self.list, r.randrange(d[0], d[2]), r.randrange(d[1], d[3]), 256))
        if r.random() < .3: self.pack(80, P(">Ihh", self.list, r.randrange(0, 9), r.randrange(0, 3)))
        if r.random() < .1: self.pack(0, P(">IH", self.list, 0))
        call = self.mac.call
        if r.random() < .3: call(0xA873, P(">I", self.long(0x9DE)))
        return not self.mac.bad

    def text(self, r): return r.choice((b"Alice", b"Bob", b"", b"A long name that is wider than a cell", b"zz", b"bob"))


def lists(mac, ours, r, n, only, ready, system, files):
    names = ("LNew", "LDispose", "LActivate", "LAddColumn", "LAddRow", "LAddToCell", "LAutoScroll", "LCellSize", "LClick", "LClrCell", "LDelColumn", "LDelRow", "LDoDraw", "LDraw", "LFind", "LGetCell", "LGetSelect",
             "LLastClick", "LNextCell", "LRect", "LScroll", "LSearch", "LSetCell", "LSetSelect", "LSize", "LUpdate")
    if not system or not ready or (only and not set(only) & set(names)): return 0
    mac.limit = 100000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"CDEF", b"wctb", b"cctb", b"PAT ", b"itl2", b"itl4", b"itlb", b"itl0") or (kind in (b"pmap", b"pixs", b"clut") and rid < 0) or (kind, rid) == (b"LDEF", 0))
    before = bytes(mac.mem[:0x1000000])
    d, failed = Lists(mac, ours, ready, given, files), 0
    ids = [k for k in given.have if k[0] in (b"WDEF", b"CDEF", b"cctb")]
    for i, k in enumerate(ids): ours.lib.add_font(160 + i, struct.unpack(">I", k[0])[0], k[1], given.have[k])
    ctypes.c_uint32.in_dll(ours.lib, "scroll_bars").value = given.have[b"CDEF", 1]
    for name in names:
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            ours.lib.add_font(199, struct.unpack(">I", b"LDEF")[0], 0, given.have[b"LDEF", 0] if r.random() < .7 else 0)
            if not d.setup(r): first = first or f"ROM: {mac.bad}"; continue
            one, ret, arena, more = P(">I", d.list), 0, b"", {}
            top, left, bottom, right = d.data
            cell = (r.randrange(top, max(top + 1, bottom)), r.randrange(left, right)) if r.random() < .9 else (r.randrange(top - 2, bottom + 3), r.randrange(left - 1, right + 2))
            c, text, yes = P(">2h", *cell), d.text(r), P(">H", r.choice((0, 256)))
            sel = {"LNew": 68, "LDispose": 40, "LActivate": 0, "LAddColumn": 4, "LAddRow": 8, "LAddToCell": 12, "LAutoScroll": 16, "LCellSize": 20, "LClick": 24, "LClrCell": 28, "LDelColumn": 32, "LDelRow": 36, "LDoDraw": 44, "LDraw": 48, "LFind": 52, "LGetCell": 56,
                   "LGetSelect": 60, "LLastClick": 64, "LNextCell": 72, "LRect": 76, "LScroll": 80, "LSearch": 84, "LSetCell": 88, "LSetSelect": 92, "LSize": 96, "LUpdate": 100}[name]
            out = P(">I", ARENA + 128)
            if name == "LNew":
                d.window(r); (args, arena), _ = d.made(r); ret, more = 4, dict(handle=True)
            elif name in ("LDispose", "LAutoScroll"): args = one
            elif name in ("LActivate", "LDoDraw"): args = one + yes
            elif name in ("LAddColumn", "LAddRow"): args, ret = one + P(">hh", r.choice((left - 1, left, right, right + 5, r.randrange(left, right + 1))) if name == "LAddColumn" else r.choice((top, bottom, bottom + 9, r.randrange(top, bottom + 1), top - 3)), r.choice((0, 1, 1, 2, 3))), 2
            elif name in ("LDelColumn", "LDelRow"): args = one + P(">hh", r.randrange(left - 1, right + 1) if name == "LDelColumn" else r.randrange(top - 1, bottom + 1), r.choice((0, 1, 1, 2, 3)))
            elif name in ("LAddToCell", "LSetCell"): args, arena = one + c + P(">hI", len(text), ARENA), text
            elif name == "LCellSize": args = one + P(">hh", r.choice((12, 16, 25)), r.choice((30, 40, 100)))
            elif name in ("LClrCell", "LDraw"): args = one + c
            elif name == "LFind": args = one + c + P(">II", ARENA + 130, ARENA + 128)
            elif name == "LGetCell": args, arena = one + c + P(">II", ARENA + 128, ARENA + 132), bytes(128) + P(">h", r.choice((3, 20, 0)))
            elif name == "LGetSelect": args, arena, ret, more = one + out + yes, bytes(128) + c, 2, dict(half=True)
            elif name == "LLastClick": args, ret = one, 4
            elif name == "LNextCell": args, arena, ret, more = one + out + yes + P(">H", r.choice((0, 256))), bytes(128) + c, 2, dict(half=True)
            elif name == "LRect": args = one + P(">2h", r.randrange(0, 20), r.randrange(0, 4)) + out
            elif name == "LScroll": args = one + P(">hh", r.randrange(-8, 9), r.randrange(-3, 4))
            elif name == "LSearch": args, arena, ret, more = one + out + P(">IhI", 0, len(text), ARENA), text.ljust(128, b"\0") + c, 2, dict(half=True)
            elif name == "LSetSelect": args = one + c + yes
            elif name == "LSize": args = one + P(">hh", r.randrange(32, 220), r.randrange(40, 300))
            elif name == "LUpdate": args = one + P(">I", d.long(d.AT + 24))
            else:
                t, l, b, q = struct.unpack(">4h", mac.u.mem_read(d.at(d.list), 8))
                inside = (r.randrange(t, b), r.randrange(l, q)) if r.random() < .8 else (r.randrange(t - 3, b + 18), r.randrange(l - 3, q + 18))
                path = [inside] * 2
                for _ in range(r.choice((0, 0, 1, 3))): path += [(path[-1][0] + r.randrange(-40, 41), path[-1][1] + r.randrange(-60, 61))] * r.choice((1, 2))
                args, ret, more = one + P(">hhh", r.choice((0, 0, 0x200, 0x100, 0x300)), *inside), 2, dict(half=True, script=[(y + 40, x + 20) for y, x in path])
            d.quiet, d.fresh, d.made_now = name == "LDispose", name == "LNew", ()
            said = d.compare(0xA9E7, P(">h", sel) + args, arena, ret=ret, **more)
            ran += 1
            if said:
                bad += 1
                if os.environ.get("SHOTS") and hasattr(d, "shots"): open(f"{os.environ['SHOTS']}/{name}{bad}.raw", "wb").write(d.before + b"".join(d.shots))
                if os.environ.get("EACH") and bad < 5: print("   ", said[:300], "|", args[4:].hex(), "|", d.data)
                if not first or len(said) < len(first) - 60: first = f"{said}  [{args.hex()} data {d.data} arena {arena[:16].hex()} {more}]"
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""), flush=True)
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return failed


class Edits(Lists):
    """A window with one edit record, with or without styles, and the ROM's on the other side."""
    TEXTS = (b"", b"Hello there my friend", b"One\rTwo\r\rThree", b"A longer text with many words in it, that has to be broken into lines again and again.", b"word", b"ends with a return\r", b"  lead and trail  ", b"Averyverylongwordindeedthatdoesnotfitanywhere at all", b"a b c d e f g h i j k l m n o p q r s t u v w x y z")

    def see(self, peek):
        long_ = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0]
        word = lambda a, n=1: struct.unpack(f">{n}h", peek(a & 0xFFFFFF, 2 * n))
        out = Windows.see(self, peek)
        out["port"] = long_(long_(self.mac.a5))
        out["pen"] = peek(self.AT + 52, 6), peek(self.AT + 68, 8), peek(self.AT + 80, 8)
        out["scrap"] = (lambda n: (n, peek(long_(long_(0xAB4)), n)))(word(0xAB0)[0])
        if self.quiet: return out
        h = self.made_now.pop(0) if self.made_now else self.te
        q = long_(h)
        n, lines = word(q + 60)[0], word(q + 94)[0]
        out["edit"] = v = dict(dest=word(q, 4), view=word(q + 8, 4), lh=word(q + 24, 2), sel=word(q + 32, 2), active=peek(q + 36, 1)[0] != 0, just=word(q + 58), cr=word(q + 72), font=word(q + 74, 4) if word(q + 80)[0] >= 0 else word(q + 78, 2), text=peek(long_(long_(q + 62)), min(n, 3000)), lines=word(q + 96, lines + 1))
        if word(q + 80)[0] < 0:
            s = long_(long_(q + 74)); runs, styles = word(s, 2)
            table, null = long_(long_(s + 4)), long_(long_(s + 16))
            at = [word(s + 20 + 4 * i, 2) for i in range(min(runs, 60) + 1)]
            runs = [(a, None if b < 0 else peek(table + 18 * b + 2, 16)) for a, b in at]
            v["runs"] = [q for q, was in zip(runs, [(0, 0)] + runs) if q[1] != was[1]]          # the ROM may leave neighbours of one style
            v["heights"] = word(long_(long_(s + 8)), 2 * lines + 2)
            k = long_(long_(null + 4)); m = word(k)[0]
            v["next"] = peek(k + 10, 12) if m else None
        return out

    def call(self, w, args=b"", arena=b"", ret=0):
        x = self.mac.call(w, args, arena, ret=ret)
        if x is None: self.mac.failed = self.mac.bad or "?"
        return x

    def style(self, r):
        return P(">hBBh3H", 3, r.choice((0, 1, 2, 4, 0, 3)), 0, r.choice((9, 12, 12, 24)), *r.choice(((0, 0, 0), (0xFFFF, 0, 0), (0, 0, 0xFFFF))))

    def made(self, r):
        t, l, h, w = r.randrange(5, 150), r.randrange(5, 200), r.choice((16, 32, 48, 70, 120)), r.choice((60, 100, 140, 200, 250))
        view = t, l, t + h, l + w
        dest = view if r.random() < .6 else (t + r.randrange(-40, 10), l + r.randrange(-8, 9), t + h + r.randrange(0, 50), l + w + r.randrange(-20, 20))
        return P(">II", ARENA, ARENA + 8), P(">8h", *view, *dest)

    def setup(self, r, n=None):
        self.window(r); self.mac.failed = None; call = self.call
        self.styled = r.random() < .5
        if self.styled: self.mac.u.mem_write(self.AT + 68, P(">4h", 3, 0, 1, r.choice((9, 12))))         # of sizes that are there
        x = call(0xA83E if self.styled else 0xA9D2, *self.made(r), ret=4)
        if x is None: return False
        self.te = struct.unpack(">I", x["out"][:4])[0]; one = P(">I", self.te)
        self.mac.u.mem_write(0xC50A00, b"\x70\x01\x4e\x75"); self.mac.u.mem_write(self.at(self.te) + 42, P(">I", 0xC50A00))      # a clikLoop that does nothing
        if r.random() < .25: call(0xA9DF, one + P(">h", r.choice((1, -1, -2))))
        text = r.choice(self.TEXTS); self.len = len(text)
        call(0xA9CF, P(">III", self.te, len(text), ARENA), text)
        if self.styled:
            for _ in range(r.choice((0, 1, 2, 3))):
                call(0xA9D1, P(">III", self.te, *sorted((r.randrange(len(text) + 1), r.randrange(len(text) + 1)), reverse=True)))
                call(0xA83D, P(">hIHIh", 1, self.te, 256, ARENA, 15), self.style(r))
        if r.random() < .8: call(0xA9D8, one)
        a = r.randrange(len(text) + 1); b = a if r.random() < .5 else r.randrange(a, len(text) + 1)
        call(0xA9D1, P(">III", self.te, b, a))
        if r.random() < .3: call(0xA813, one + P(">H", 256))
        call(0xA8A3, P(">I", self.AT + 16)); call(0xA9D3, one + P(">I", self.AT + 16))
        if r.random() < .3: call(0xA9DA, one)
        if r.random() < .2: call(0xA873, P(">I", self.long(0x9DE)))
        return not self.mac.failed


def edits(mac, ours, r, n, only, ready, system, files):
    names = ("TENew", "TEStyleNew", "TEDispose", "TESetText", "TEGetText", "TECalText", "TESetSelect", "TEUpdate", "TEActivate", "TEDeactivate", "TEIdle", "TEClick", "TEKey", "TECopy", "TECut", "TEPaste", "TEDelete", "TEInsert", "TESetJust", "TEScroll", "TEPinScroll",
             "TESelView", "TEAutoView", "TEGetOffset", "TESetStyle", "TEGetStyle", "TEGetPoint", "TEGetHeight", "TEContinuousStyle", "TEStyleInsert", "TEStylePaste")
    if not system or not ready or (only and not set(only) & set(names)): return 0
    mac.limit = 100000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"CDEF", b"wctb", b"cctb", b"PAT ", b"itl2", b"itl4", b"itlb", b"itl0", b"KCHR") or (kind in (b"pmap", b"pixs", b"clut") and rid < 0))
    before = bytes(mac.mem[:0x1000000])
    d, failed = Edits(mac, ours, ready, given, files), 0
    h = mac.call(0xA122, d0=0)["a0"]; mac.u.mem_write(0x960, P(">IIhhI", 0, h, 1, 1, 0)); mac.u.mem_write(0xAB0, P(">II", 0, mac.call(0xA122, d0=0)["a0"])); d.clean = bytes(mac.mem[:0x1000000])       # an empty desk scrap, in memory
    for i, k in enumerate([k for k in given.have if k[0] in (b"WDEF", b"CDEF", b"cctb")]): ours.lib.add_font(160 + i, struct.unpack(">I", k[0])[0], k[1], given.have[k])
    for name in names:
        if only and name not in only: continue
        bad = ran = 0
        first = ""
        for _ in range(n):
            if not d.setup(r): first = first or f"ROM: {mac.failed}"; continue
            one, ret, arena, more, out = P(">I", d.te), 0, b"", {}, P(">I", ARENA + 128)
            view = struct.unpack(">4h", mac.u.mem_read(d.at(d.te) + 8, 8))
            a, b = sorted((r.randrange(d.len + 1), r.randrange(d.len + 1)))
            text = r.choice((b"x", b"some new words", b"two\rlines", b" ", b"\r", b""))
            styles = P(">h", 2) + P(">Ihh", 0, 12, 10) + P(">hBBh3H", 3, 1, 0, 9, 0, 0, 0) + P(">Ihh", 2, 29, 22) + P(">hBBh3H", 3, 0, 0, 24, 0xFFFF, 0, 0)
            inside = (r.randrange(view[0], view[2]), r.randrange(view[1], view[3])) if r.random() < .9 else (r.randrange(0, 300), r.randrange(0, 400))
            plain = {"TEDispose": 0xA9CD, "TECalText": 0xA9D0, "TEActivate": 0xA9D8, "TEDeactivate": 0xA9D9, "TEIdle": 0xA9DA, "TECopy": 0xA9D5, "TECut": 0xA9D6, "TEPaste": 0xA9DB, "TEDelete": 0xA9D7, "TESelView": 0xA811}.get(name)
            if name == "TEPaste": d.call(0xA9D5, one); d.call(0xA9D1, P(">III", d.te, b, a))
            if name in ("TEStylePaste",): d.call(0xA9D5, one); d.call(0xA9D1, P(">III", d.te, b, a))
            if plain: call = plain, one
            elif name in ("TENew", "TEStyleNew"): d.window(r); (args, arena), ret = d.made(r), 4; call, more = (0xA9D2 if name == "TENew" else 0xA83E, args), dict(handle=True)
            elif name == "TESetText": arena = r.choice(d.TEXTS); call = 0xA9CF, P(">III", d.te, len(arena), ARENA)
            elif name == "TEGetText": call, ret = (0xA9CB, one), 4
            elif name == "TESetSelect": call = 0xA9D1, P(">III", d.te, *r.choice(((b, a), (b, a), (32767, 0), (a, b), (a, a))))
            elif name == "TEUpdate": d.call(0xA8A3, P(">I", d.AT + 16)); call, arena = (0xA9D3, one + P(">I", ARENA)), P(">4h", *view)
            elif name == "TEClick":
                d.call(0xA9D8, one)
                path = [inside] * 2
                for _ in range(r.choice((0, 0, 1, 2))): path += [(path[-1][0] + r.randrange(-20, 21), path[-1][1] + r.randrange(-60, 61))] * r.choice((1, 2))
                if r.random() < .4: d.mac.script[:] = [(inside[0] + 40, inside[1] + 20)]; d.call(0xA9D4, one + P(">Hhh", 0, *inside))
                call, more = (0xA9D4, one + P(">Hhh", r.choice((0, 0, 0, 256)), *inside)), dict(script=[(y + 40, x + 20) for y, x in path])
            elif name == "TEKey": call = 0xA9DC, one + P(">H", r.choice((97, 97, 32, 13, 8, 8, 28, 29, 30, 31, 200) if mac.u.mem_read(d.at(d.te) + 36, 1)[0] else (97, 32, 13, 8)))
            elif name == "TEInsert": call, arena = (0xA9DE, P(">III", d.te, len(text), ARENA)), text
            elif name == "TESetJust": call = 0xA9DF, one + P(">h", r.choice((0, 1, -1, -2)))
            elif name in ("TEScroll", "TEPinScroll"): call = 0xA9DD if name == "TEScroll" else 0xA812, one + P(">hh", r.choice((0, 16, -16, -40, 50, -400, 7)), r.choice((0, 0, 0, 5, -12)))
            elif name == "TEAutoView": call = 0xA813, one + P(">H", r.choice((0, 256)))
            elif name == "TEGetOffset": call, ret = (0xA83C, one + P(">hh", *inside)), 2
            elif name == "TESetStyle": call, arena = (0xA83D, P(">hIHIh", 1, d.te, r.choice((0, 256, 256)), ARENA, r.choice((15, 1, 2, 4, 8, 32 + 2, 16, 3, 2)))), d.style(r)
            elif name == "TEGetStyle": call = 0xA83D, P(">hIIIIh", 3, d.te, ARENA + 128, ARENA + 130, ARENA + 132, r.randrange(d.len + 1))
            elif name == "TEGetPoint": call, ret = (0xA83D, P(">hIh", 8, d.te, r.randrange(d.len + 1))), 4
            elif name == "TEGetHeight": call, ret = (0xA83D, P(">hIII", 9, d.te, *r.choice(((0, 99), (1, 99), (1, 2), (2, 2), (1, 1), (0, 0), (2, 3), (32767, 0), (3, 1), (2, 0), (99, 2))))), 4
            elif name == "TEContinuousStyle": call, arena, ret, more = (0xA83D, P(">hIII", 10, d.te, ARENA + 132, ARENA + 128)), bytes(128) + P(">h", r.choice((15, 1, 2, 4, 8))), 2, dict(half=True)
            elif name == "TEStyleInsert": call, arena = (0xA83D, P(">hIIII", 7, d.te, r.choice((0, ARENA + 64)) if len(text) > 2 else 0, len(text), ARENA)), text
            elif name == "TEStylePaste": call = 0xA83D, P(">hI", 0, d.te)
            elif name == "TENumStyles": call, ret = (0xA83D, P(">hIII", 13, d.te, b, a)), 4
            if name == "TEStyleInsert" and len(text) > 2 and struct.unpack(">I", call[1][6:10])[0]:
                h = mac.call(0xA122, d0=len(styles))["a0"]; mac.u.mem_write(d.at(h), styles); call = 0xA83D, P(">hIIII", 7, d.te, h, len(text), ARENA)
            if not d.styled and name in ("TEGetStyle", "TEContinuousStyle", "TENumStyles", "TESetStyle"): continue
            d.quiet, d.fresh, d.made_now = name == "TEDispose", ret == 4 and "New" in name, ()
            said = d.compare(*call, arena, ret=ret, **more)
            ran += 1
            if said:
                bad += 1
                if os.environ.get("SHOTS") and hasattr(d, "shots"): open(f"{os.environ['SHOTS']}/{name}{bad}.raw", "wb").write(d.before + b"".join(d.shots))
                if os.environ.get("EACH") and bad < 5: print("   ", said[:700], "|", call[1].hex(), "styled" if d.styled else "")
                if not first or len(said) < len(first) - 60: first = f"{said}  [{call[1].hex()} {'styled' if d.styled else ''} arena {arena[:24]} {more}]"
        failed += bool(bad or not ran)
        print(f"{name:16} {ran - bad}/{ran}" + (f"  {first[:900]}" if bad or not ran else ""), flush=True)
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return failed


class Palettes(Lists):
    """Three colour windows that get palettes, one call after the other on both sides."""
    def __init__(self, mac, *a):
        super().__init__(mac, *a)
        self.sides = mac, self.ours
        mac.u.mem_map(0xF9800000, 0x100000)             # the video card

        def driver(u, a, n, _):                 # takes the colours at once; the real one waits for the beam
            pb, sp = u.reg_read(UC_M68K_REG_A0) & 0xFFFFFF, u.reg_read(UC_M68K_REG_A7)
            u.mem_write(pb + 16, bytes(2)); u.reg_write(UC_M68K_REG_D0, 0)
            u.reg_write(UC_M68K_REG_A7, sp + 4); u.reg_write(UC_M68K_REG_PC, struct.unpack(">I", u.mem_read(sp, 4))[0])
        mac.u.hook_add(UC_HOOK_CODE, driver, begin=mac.vec(0xA004), end=mac.vec(0xA004))

    def setup(self, r, n=None):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        if r.random() < .6:                     # a fresh screen: nobody has any of its entries
            q = self.table(self.peek_rom)[0]
            for i in range(1, 255): self.mac.u.mem_write(q + 8 + 8 * i, bytes(2))
        self.ours.poke(0, self.mac.mem[:0x1000000]); self.ours.lib.handles_reset(); self.ours.lib.pm_reset(); self.other.u.ctl_flush_tb()
        self.palettes, self.n = [], r.randrange(2, 4)
        for k in range(self.n):
            stack, arena, w = self.new(k, 2, self.box(r), b"", r.random() < .9)
            self.step(w, stack, arena, 4)
        self.settle()

    def peek_rom(self, a, n): return bytes(self.mac.u.mem_read(a & 0xFFFFFF, n))

    def step(self, w, args, arena=b"", ret=0, own=None, d0=0):
        """A call on either side; own: its other arguments there, for handles are not the same."""
        out = []
        self.ours.lib.set_other(*self.calls); ctypes.c_int.in_dll(self.ours.lib, "own_palettes").value = 1
        self.lost, self.seen = None, []
        for m, q in zip(self.sides, (args, own or args)):
            x = m.call(w, q, arena, d0=d0, ret=ret)
            out.append(None if x is None else x["out"][:ret] or True)
        self.ours.lib.set_other(None, None); ctypes.c_int.in_dll(self.ours.lib, "own_palettes").value = 0
        self.failed = self.mac.bad or self.lost or (None in out and f"not done {w:x} {sorted(k for k in self.mac.asked if k not in self.mac.shared and k[0].isalnum())} {self.mac.u.reg_read(UC_M68K_REG_PC):x}")
        return out

    def settle(self):
        for k in range(self.n): self.step(0xA873, P(">I", self.AT + 0x200 * k)); self.step(0xA92A, P(">I", ARENA), P(">4h", -900, -900, 900, 900))

    def table(self, peek):
        I = lambda a: struct.unpack(">I", peek(a & 0xFFFFFF, 4))[0]
        q = I(I(I(I(I(I(0x8A4)) + 22)) + 42)) & 0xFFFFFF
        return q, [struct.unpack(">4H", peek(q + 8 + 8 * i, 8)) for i in range(256)]

    def fate(self, peek, h):
        q = struct.unpack(">I", peek(h & 0xFFFFFF, 4))[0]
        e = [struct.unpack(">3Hhh2H", peek(q + 16 + 16 * i, 14)) for i in range(struct.unpack(">h", peek(q & 0xFFFFFF, 2))[0])]
        return [(c[:3], c[3], c[4], c[6] & 255 if c[3] & 4 and c[6] & 0x8000 else None) for c in e]

    def differ(self):
        if self.failed: return f"ROM: {self.mac.bad}" if self.mac.bad else f"ours: {self.failed}"
        peeks = self.peek_rom, self.ours.peek
        a, b = [self.table(q)[1] for q in peeks]
        d = [i for i in range(256) if a[i] != b[i]]
        if d: return f"{len(d)} entries, first {d[0]}: {[f'{v:x}' for v in a[d[0]]]}/{[f'{v:x}' for v in b[d[0]]]}"
        for k, (p, q) in enumerate(self.palettes):
            x, y = self.fate(peeks[0], p), self.fate(peeks[1], q)
            if x != y: i = next(i for i, (e, f) in enumerate(zip(x, y)) if e != f); return f"palette {k} entry {i}: {x[i]}/{y[i]}"
        a, b = [Windows.see(self, q) for q in peeks]
        for k in a["order"]:
            if a[k]["update"] != b[k]["update"]: return f"update of {k}: {a[k]['update']}/{b[k]['update']}"
        return None

    def made(self, r):
        """A palette on both sides."""
        kinds = r.choice(((2,), (2,), (4,), (2, 4), (2, 4, 0, 8, 10, 12), (2, 0x1502, 4), (2, 0x3F02)))
        n, tolerance = r.choice((1, 3, 8, 20, 32, 33, 60, 150, 256)), r.choice((0, 0, 0, 0x500, 0x3000))
        base = [q[1:] for q in self.table(self.peek_rom)[1]]
        entries = [(r.choice(base) if r.random() < .15 else tuple(r.randrange(65536) for _ in range(3)), r.choice(kinds)) for _ in range(n)]
        out = self.step(0xAA91, P(">hhIh", tolerance, 2, 0, n), ret=4)
        h = [struct.unpack(">I", q)[0] for q in out]
        for side, p in zip((self.mac.u.mem_write, self.ours.poke), h):
            q = struct.unpack(">I", (self.peek_rom if side == self.mac.u.mem_write else self.ours.peek)(p & 0xFFFFFF, 4))[0] & 0xFFFFFF
            for i, (c, usage) in enumerate(entries): side(q + 16 + 16 * i, P(">3Hh", *c, usage - 65536 if usage > 32767 else usage))
        self.palettes.append(tuple(h))
        return h


def screens(mac, ours, r, n, only, ready, system, files):
    names = ("SetPalette", "ActivatePalette", "DisposePalette", "SelectWindow with palettes", "CloseWindow with palettes")
    if not system or not ready or (only and not set(only) & {*names, "Palettes"}): return 0
    mac.limit = 4000000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"CDEF", b"wctb", b"cctb", b"PAT ", b"itl2", b"MBDF", b"mitq", b"ics#", b"ics4", b"ics8", b"SICN") or (kind in (b"pmap", b"pixs", b"clut") and rid < 0))
    before = bytes(mac.mem[:0x1000000])
    d = Palettes(mac, ours, ready, given, files)
    for i, k in enumerate([k for k in given.have if k[0] in (b"WDEF", b"CDEF", b"cctb")]): ours.lib.add_font(160 + i, struct.unpack(">I", k[0])[0], k[1], given.have[k])
    tally, first = {}, {}
    for case in range(n * 2):
        d.setup(r)
        for _ in range(r.randrange(1, 6)):
            k = r.randrange(d.n); w = P(">I", d.AT + 0x200 * k)
            what = r.choice((0, 0, 0, 1, 2, 3, 3, 4)) if d.palettes else 0
            name = names[what]
            d.settle()
            if what == 0:
                p = d.made(r) if r.random() < .7 or not d.palettes else r.choice(d.palettes)
                upd = P(">H", r.choice((0, 256, 0x8000, 0xA000, 0xC000, 0xE000)))
                d.step(0xAA95, upd + P(">I", p[0]) + w, own=upd + P(">I", p[1]) + w); note = "%d entries" % len(d.fate(d.peek_rom, p[0]))
            elif what == 1: d.step(0xAA94, w); note = ""
            elif what == 2: p = d.palettes.pop(r.randrange(len(d.palettes))); d.step(0xAA93, P(">I", p[0]), own=P(">I", p[1])); note = ""
            elif what == 3: d.step(0xA91F, w); note = ""
            else:
                if d.n < 2: break
                d.n -= 1; d.step(0xA92D, P(">I", d.AT + 0x200 * d.n)); note = ""
            said = d.differ()
            t = tally.setdefault(name, [0, 0]); t[1] += 1
            if said:
                if os.environ.get("EACH"): print("   ", name, note, said[:300])
                first.setdefault(name, f"{note} {said}"); break
            t[0] += 1
    for name in names:
        good, ran = tally.get(name, (0, 0))
        print(f"{name:26} {good}/{ran}" + (f"  {first[name][:500]}" if name in first else ""), flush=True)
    mac.u.mem_unmap(0xF9800000, 0x100000)
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return len(first)


class Worlds(Palettes):
    """Ports, pixel maps and off-screen worlds, one call after the other on both sides. Each
    thing is a pair of addresses, and what there is at them has to be the same."""
    AREA = 0xC52000

    def setup(self, r, n=None):
        ctypes.memmove(self.mac.mem, self.clean, len(self.clean)); self.mac.u.ctl_flush_tb()
        self.ours.poke(0, self.mac.mem[:0x1000000]); self.ours.lib.handles_reset(); self.ours.lib.pm_reset(); self.other.u.ctl_flush_tb()
        self.ports, self.worlds, self.maps, self.tables = [], [], [], []
        self.peeks = self.peek_rom, self.ours.peek

    def I(self, k, a): return struct.unpack(">I", self.peeks[k](a & 0xFFFFFF, 4))[0]
    def do(self, w, *args, arena=b"", ret=0, sel=None):
        """Arguments, the first one first, are bytes or a pair of addresses."""
        both = [b"".join(q if isinstance(q, bytes) else P(">I", q[k]) for q in reversed(args)) for k in (0, 1)]
        return self.step(w, both[0], arena, ret, own=both[1], d0=0 if sel is None else sel | len(both[0]) << 16)
    def step(self, w, args, arena=b"", ret=0, own=None, d0=0):
        out = super().step(w, args, arena, ret, own, d0)
        if w in (0xA8EC, 0xAA18) and out[1] is None and out[0]:         # left to the host: here the other Mac
            x = self.other.call(w, own, arena, ret=ret)
            out[1] = x and (x["out"][:ret] or True)
            self.failed = self.mac.bad or (out[1] is None and "the other Mac")
        return out
    def pair(self, out): return tuple(struct.unpack(">I", q)[0] if isinstance(q, bytes) and len(q) == 4 else 0 for q in out)
    def out(self, a): return self.I(0, a), self.I(1, a)

    def colours(self, k, h):
        if not h & 0xFFFFFF: return None
        q = self.I(k, h); head = self.peeks[k](q & 0xFFFFFF, 8); n = struct.unpack(">h", head[6:])[0]
        return head[4:], self.peeks[k]((q + 8) & 0xFFFFFF, min(8 * (n + 1), max(0, self.size(self.peeks[k], h) - 8)) if n >= 0 else 0)
    def pix(self, k, h, dots=True):
        q = self.I(k, h); b = self.peeks[k](q & 0xFFFFFF, 50); v, row = struct.unpack(">h", b[14:16])[0], struct.unpack(">H", b[4:6])[0] & 0x3FFF
        t, l, bo, ri = struct.unpack(">4h", b[6:14]); base = struct.unpack(">I", b[:4])[0]; rows = None
        if v in (1, 2) and dots:
            at = self.I(k, base) if v == 2 else base; wide = (ri - l) * struct.unpack(">h", b[32:34])[0]
            rows = [self.peeks[k]((at + row * y) & 0xFFFFFF, (wide + 7) // 8) for y in range(bo - t)]
            if wide & 7: rows = [q[:-1] + bytes([q[-1] & 0xFF00 >> (wide & 7) & 0xFF]) for q in rows]
        return dict(map=b[4:42], base=None if v else b[:4], rows=rows, table=self.colours(k, struct.unpack(">I", b[42:46])[0]), more=b[46:])
    def pattern(self, k, h):
        q = self.I(k, h); b = self.peeks[k](q & 0xFFFFFF, 28); I = lambda o: struct.unpack(">I", b[o:o + 4])[0]
        return b[:2], b[14:16], b[20:], self.pix(k, I(2)), self.peeks[k](self.I(k, I(6)) & 0xFFFFFF, 8)
    def region(self, k, h):
        q = self.I(k, h) & 0xFFFFFF; return self.peeks[k](q, struct.unpack(">H", self.peeks[k](q, 2))[0])
    def port(self, k, p):
        b = self.peeks[k](p & 0xFFFFFF, 108); I = lambda o: struct.unpack(">I", b[o:o + 4])[0]
        x = dict(version=b[6:8], rect=b[16:24], vis=self.region(k, I(24)), clip=self.region(k, I(28)), rest=b[48:58] + b[66:])
        if b[6] & 0xC0 == 0xC0:
            v = self.I(k, I(8)); vb = self.peeks[k](v & 0xFFFFFF, 46); dev = struct.unpack(">I", vb[26:30])[0]
            x.update(pen=b[12:16], colours=b[36:48], map=self.pix(k, I(2)), vars=vb[:26], back=self.pattern(k, I(32)), pens=self.pattern(k, I(58)), fill=self.pattern(k, I(62)))
            if dev and b[7] & 1: x["device"] = self.device(k, dev)
        else: x.update(bits=b[:2] + b[6:16], pats=b[32:48] + b[58:66])
        return x
    def device(self, k, h):
        q = self.I(k, h); b = self.peeks[k](q & 0xFFFFFF, 62); I = lambda o: struct.unpack(">I", b[o:o + 4])[0]
        n = self.size(self.peeks[k], I(6)) if I(6) else 0
        return dict(head=b[:6], inverse=self.peeks[k]((self.I(k, I(6)) + 4) & 0xFFFFFF, n - 4) if n > 4 else 0, middle=b[10:22], map=self.pix(k, I(22)), rest=b[26:30] + b[34:])

    def unlike(self, x, y, name=""):
        if isinstance(x, dict) and isinstance(y, dict):
            for q in {**x, **y}:
                w = self.unlike(x.get(q), y.get(q), name + "." + q)
                if w: return w
            return None
        if isinstance(x, (tuple, list)) and isinstance(y, (tuple, list)) and len(x) == len(y):
            for i, (p, q) in enumerate(zip(x, y)):
                w = self.unlike(p, q, f"{name}.{i}")
                if w: return w
            return None
        if x == y: return None
        if isinstance(x, bytes) and isinstance(y, bytes) and len(x) == len(y):
            i = next(i for i in range(len(x)) if x[i] != y[i]); return f"{name} +{i}: {x[i:i + 24].hex()}/{y[i:i + 24].hex()}"
        return f"{name}: {len(x) if isinstance(x, bytes) else str(x)[:80]}/{len(y) if isinstance(y, bytes) else str(y)[:80]}"

    def differ(self):
        if self.failed: return f"ROM: {self.mac.bad}" if self.mac.bad else f"ours: {self.failed}"
        for what, seen in ((self.ports + self.worlds, self.port), (self.maps, lambda k, h: self.pix(k, h, False))):
            for i, q in enumerate(what):
                w = self.unlike(seen(0, q[0]), seen(1, q[1]), f"{'map' if what is self.maps else 'port'} {i} of {len(what)}")
                if w: return w
        name = lambda k, v: next((f"{i}" for i, q in enumerate(self.ports + self.worlds) if q[k] == v), hex(v))
        now = [(name(k, self.I(k, self.I(k, self.mac.a5))), (lambda d: next((f"of {i}" for i, q in enumerate(self.worlds) if self.I(k, self.I(k, self.I(k, q[k] + 8)) + 26) == d), hex(d)))(self.I(k, 0xCC8))) for k in (0, 1)]
        return None if now[0] == now[1] else f"now {now[0]}/{now[1]}"

    def paint(self, r, world):
        """Something in a world, as programs do it."""
        m = [self.I(k, world[k] + 2) for k in (0, 1)]
        self.do(0xAB1D, m, ret=2, sel=1); self.do(0xAB1D, world, P(">I", 0), sel=6)
        for _ in range(3):
            self.do(0xA862, P(">I", r.choice((33, 205, 341, 30, 409)))); t, l = r.randrange(0, 40), r.randrange(0, 40)
            self.do(0xA8A2, P(">I", ARENA), arena=P(">4h", t, l, t + r.randrange(1, 40), l + r.randrange(1, 40)))
        self.do(0xA862, P(">I", 33))


def worlds(mac, ours, r, n, only, ready, system, files):
    names = ("OpenCPort", "OpenPort", "InitCPort", "InitPort", "CloseCPort", "NewPixMap", "CopyPixMap", "NewGWorld", "UpdateGWorld", "DisposeGWorld", "LockPixels", "UnlockPixels", "SetGWorld", "GetGWorld",
             "GetPixelsState", "SetPixelsState", "GetPixBaseAddr", "AllowPurgePixels", "NoPurgePixels", "GetGWorldDevice", "drawing in worlds", "CopyBits of worlds")
    if not system or not ready or (only and not set(only) & {*names, "Worlds"}): return 0
    mac.limit = 4000000000
    given = Resources(mac, system, lambda kind, rid: kind in (b"WDEF", b"CDEF", b"wctb", b"cctb", b"PAT ", b"itl2", b"clut", b"MBDF", b"mitq", b"ics#", b"ics4", b"ics8", b"SICN") or (kind in (b"pmap", b"pixs") and rid < 0))
    before = bytes(mac.mem[:0x1000000])
    d = Worlds(mac, ours, ready, given, files)
    for i, k in enumerate([k for k in given.have if k[0] in (b"WDEF", b"CDEF", b"cctb", b"clut")]): ours.lib.add_font(160 + i, struct.unpack(">I", k[0])[0], k[1], given.have[k])
    tally, first = {}, {}
    for case in range(n * 2):
        d.setup(r)
        for _ in range(r.randrange(2, 9)):
            d.failed, note, said = None, "", None
            have = [i for i, q in enumerate(names) if i in (0, 1, 5, 7) or (i in (2, 3, 4) and d.ports) or (i == 6 and len(d.maps) > 1) or (i == 20 and d.worlds) or (i == 21 and len(d.worlds) > 1) or (7 < i < 20 and d.worlds)]
            what = r.choice(have + [7] * 3 + ([8] * 4 if d.worlds else []) + ([20, 21] * 3 if 21 in have else []))
            world = r.choice(d.worlds) if d.worlds else None; m = world and [d.I(k, world[k] + 2) for k in (0, 1)]
            if what in (0, 1):
                a = next(d.AREA + 0x80 * i for i in range(99) if (d.AREA + 0x80 * i,) * 2 not in d.ports)
                d.do(0xAA00 if what == 0 else 0xA86F, P(">I", a)); d.ports.append((a, a))
            elif what in (2, 3, 4):
                p = r.choice([q for q in d.ports if what == 4 or (d.I(0, q[0] + 4) & 0xC000 == 0xC000) == (what == 2)] or [None])
                if not p: continue
                d.do((0xAA01, 0xA86D, 0xA87D)[what - 2], p)
                if what == 4: d.ports.remove(p)
            elif what == 5: d.maps.append(d.pair(d.do(0xAA03, ret=4)))
            elif what == 6: d.do(0xAA05, *r.sample(d.maps, 2))
            elif what in (7, 8):
                depth = r.choice((0, 0, 1, 2, 4, 8, 8, 8, 16, 32)); t, l = r.choice((0, 0, 7, -30)), r.choice((0, 0, 5, -12))
                box = (t, l, t + r.randrange(1, 90), l + r.randrange(1, 120)); flags = r.choice((0, 0, 0, 4, 1 << 28, 1 << 28, 1 << 29, 1 << 29, 3 << 28)) if what == 8 else 0
                table = P(">I", 0)
                if depth in (1, 2, 4, 8) and r.random() < .3:
                    table = d.pair(d.do(0xAA18, P(">h", depth), ret=4)); seed = P(">I", r.choice((0x1000, 0x1001)) + depth)      # other seeds are as GetCTable liked
                    for k, side in enumerate((d.mac.u.mem_write, d.ours.poke)): side(d.I(k, table[k]) & 0xFFFFFF, seed)
                if what == 8 and r.random() < .3: q = d.peeks[0](d.I(0, m[0]) & 0xFFFFFF, 34); depth, box = struct.unpack(">h", q[32:])[0], struct.unpack(">4h", q[6:14])
                note = f"depth {depth} {box} {'its table' if isinstance(table, tuple) else ''} flags {flags:x}"
                arena = P(">4h", *box).ljust(64, b"\0")
                if what == 8 or what == 9:                  # a ROM leaves TheGDevice at what is no more
                    for side in (d.mac.u.mem_write, d.ours.poke): side(0xCC8, P(">I", d.long(0x8A4)))
                if what == 8: # the world's address is not the same on the two sides
                    d.mac.u.mem_write(d.AREA - 8, P(">I", world[0])); d.ours.poke(d.AREA - 8, P(">I", world[1]))
                    t, l, b, q = struct.unpack(">4h", d.peeks[0](world[0] + 16, 8)); high, wide = b - t, q - l
                x = d.do(0xAB1D, P(">I", d.AREA - 8), P(">h", depth), P(">I", ARENA), table, P(">I", 0), P(">I", flags), arena=arena, ret=4 if what == 8 else 2, sel=3 if what == 8 else 0)
                if x[0] != x[1] and not d.failed: said = f"{x[0].hex()}/{x[1].hex()}"
                q = d.out(d.AREA - 8)
                if what == 7 and q[0]: d.worlds.append(q)
                elif what == 8 and q[0]: d.worlds[d.worlds.index(world)] = q
                grown = what == 8 and flags & 1 << 28 and (box[2] - box[0] > high or box[3] - box[1] > wide)
                kept = flags & 0x30000000 and not grown or (what == 8 and not x[0][1] & 0x10 or x[0][0] & 0x80)
                if all(q) and not said and not d.failed and not kept:            # a new one's pixels are any
                    for k, side in enumerate((d.mac.u.mem_write, d.ours.poke)):
                        h = d.I(k, d.I(k, q[k] + 2)); b = d.I(k, h); b = d.I(k, b) if d.peeks[k]((h + 14) & 0xFFFFFF, 2)[1] == 2 else b; side(b & 0xFFFFFF, bytes((d.I(k, h + 4) >> 16 & 0x3FFF) * (box[2] - box[0])))
                if what == 7 and bool(q[0]) != bool(q[1]): said = f"{q}"
            elif what == 9: d.do(0xAB1D, world, sel=4); d.worlds.remove(world)
            elif what in (10, 11, 17, 18): d.do(0xAB1D, m, ret=2 if what == 10 else 0, sel={10: 1, 11: 2, 17: 11, 18: 12}[what])
            elif what == 12: d.do(0xAB1D, r.choice(d.ports + d.worlds), r.choice((P(">I", 0), P(">I", d.long(0x8A4)))), sel=6)
            elif what == 13: d.do(0xAB1D, P(">I", ARENA + 72), P(">I", ARENA + 76), sel=5)
            elif what in (14, 16, 19):
                x = d.pair(d.do(0xAB1D, world if what == 19 else m, ret=4, sel={14: 13, 16: 15, 19: 18}[what])); note = f"{x[0]:x}/{x[1]:x}"
                if what == 14 and x[0] != x[1]: said = note
                if what == 19 and (x[0] == d.I(0, 0x8A4)) != (x[1] == d.I(1, 0x8A4)): said = note
                if what == 16:
                    own = [q if d.peeks[k]((d.I(k, m[k]) + 14) & 0xFFFFFF, 2)[1] != 2 else d.I(k, q) for k, q in enumerate(d.I(k, m[k]) and d.I(k, d.I(k, m[k])) for k in (0, 1))]
                    same = [(x[k] ^ own[k]) & 0xFFFFFF == 0 for k in (0, 1)]
                    if same[0] != same[1]: said = note
            elif what == 15: note = f"{(q := r.choice((0, 0x40, 0x80, 0xC0))):x}"; d.do(0xAB1D, m, P(">I", q), sel=14)
            elif what == 20: d.paint(r, world)
            else:
                u, v = r.sample(d.worlds, 2)
                for q in (u, v): d.do(0xAB1D, [d.I(k, q[k] + 2) for k in (0, 1)], ret=2, sel=1)
                d.do(0xAB1D, v, P(">I", 0), sel=6)
                d.do(0xA8EC, [q + 2 for q in u], [q + 2 for q in v], [q + 16 for q in u], [q + 16 for q in v], P(">h", 0), P(">I", 0))
            said = said or d.differ()
            t = tally.setdefault(names[what], [0, 0]); t[1] += 1
            if said:
                if os.environ.get("EACH"): print("   ", case, names[what], note, said[:300], flush=True)
                first.setdefault(names[what], f"{note} {said}"); break
            t[0] += 1
    for name in names:
        good, ran = tally.get(name, (0, 0))
        print(f"{name:20} {good}/{ran}" + (f"  {first[name][:500]}" if name in first else ""), flush=True)
    mac.u.mem_unmap(0xF9800000, 0x100000)
    ctypes.memmove(mac.mem, before, len(before)); mac.u.ctl_flush_tb()
    mac.limit = Mac.limit
    return len(first)


def box_of(r):
    t, l = r.randrange(-20, 200), r.randrange(-20, 300)
    return t, l, t + r.randrange(-1, 150), l + r.randrange(-1, 150)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("rom")
    ap.add_argument("ram")
    ap.add_argument("only", nargs="*")
    ap.add_argument("--system")
    ap.add_argument("--fonts")
    ap.add_argument("-n", type=int, default=2000)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    mac, failed = Mac(a.rom, a.ram), 0
    if a.system: add_pack(mac, a.system); add_pack(mac, a.system, 0, 0xA9E7, 0xC46000)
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
        fonts = Fonts(mac, a.fonts, set(TEXT_FONTS)) if a.fonts else None
        if fonts:
            for i, ((kind, rid), h) in enumerate(fonts.have.items()): ours.lib.add_font(i, struct.unpack(">I", kind)[0], rid, h)
        failed += windows(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system)
        failed += menus(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system)
        failed += controls(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system)
        failed += dialogs(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system, (a.rom, a.ram))
        failed += lists(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system, (a.rom, a.ram))
        failed += edits(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system, (a.rom, a.ram))
        failed += screens(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system, (a.rom, a.ram))
        failed += worlds(mac, ours, random.Random(a.seed), a.n // 50 or 1, a.only, fonts, a.system, (a.rom, a.ram))
        failed += regions(mac, ours, random.Random(a.seed), a.n, a.only)
        failed += port_state(mac, ours, random.Random(a.seed), a.n // 20 or 1, a.only)
        failed += colours(mac, ours, random.Random(a.seed), a.n // 20 or 1, a.only)
        failed += copying(mac, ours, random.Random(a.seed), a.n // 20 or 1, a.only)
        failed += palettes(mac, ours, random.Random(a.seed), a.n // 20 or 1, a.only)
        failed += pictures(mac, ours, random.Random(a.seed), a.n // 5 or 1, a.only)
        failed += texts(mac, ours, random.Random(a.seed), a.n // 10 or 1, a.only, fonts)
        failed += drawing(mac, ours, random.Random(a.seed), a.n // 10 or 1, a.only)
        if not a.only or "Elems" in a.only: elementary(mac, ours, random.Random(a.seed), a.n)
    return failed > 0


if __name__ == "__main__":
    sys.exit(main())
