"""test_hxcomm.py [ORIGINAL]: checks patch_hxcomm.py's result on the PC. Needs capstone and unicorn.

1. Every byte that differs is one that was meant to; the new code disassembles to what its comments say.
2. The program's own account-making code (2e1bee6c for Google, 2e1bf1a0 for iCloud, POP and IMAP,
   2e1bf2a0 for Yahoo) runs in an emulator, before and after the change. The database, logging, the
   feature flags and the discovery object are stand-ins; strings, the answer object and everything that
   decides what is written into the account are the DLL's own code. The address is an invented one.
"""
import hashlib
import os
import struct
import sys

import capstone
from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB, Uc, UcError
from unicorn.arm_const import *

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import patch_hxcomm as p  # noqa: E402

BASE = p.BASE
HEAP, STACK, TRAP = 0x10000000, 0x20000000, 0x30000000
NOT_FOUND = 0x80070490
NAMES = {0x2e: 'address', 0x33: 'source', 0x619: 'display name', 0x61a: 'incoming server', 0x61b: 'incoming SSL',
         0x61c: 'incoming user', 0x61d: 'token text', 0x61e: 'login kind', 0x61f: 'domain', 0x620: 'outgoing server',
         0x621: 'outgoing SSL', 0x622: 'outgoing user', 0x623: 'log in to send', 0x625: 'state', 0x626: 'type',
         0x67a: 'error', 0xa82: 'feedback token'}


def sections(d):
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    opt = pe + 24
    t = opt + struct.unpack_from('<H', d, pe + 20)[0]
    return opt, [(d[t + 40 * i:t + 40 * i + 8].rstrip(b'\0').decode(),) + struct.unpack_from('<IIII', d, t + 40 * i + 8)
                 for i in range(struct.unpack_from('<H', d, pe + 6)[0])]


def image(d):
    """the file laid out as the loader does it, at its preferred base"""
    out = bytearray(0xa30000)
    out[:0x400] = d[:0x400]
    for _, vsize, va, raw, start in sections(d)[1]:
        n = min(vsize, raw)
        out[va:va + n] = d[start:start + n]
    return bytes(out)


def imports(m, d):
    u32 = lambda rva: struct.unpack_from('<I', m, rva)[0]
    at, found = u32(sections(d)[0] + 96 + 8), {}
    while u32(at + 12):
        names, slot = u32(at), u32(at + 16)
        while u32(names):
            v = u32(names)
            found[slot] = '#%d' % (v & 0xffff) if v >> 31 else m[v + 2:m.index(b'\0', v + 2)].decode()
            names, slot = names + 4, slot + 4
        at += 20
    return found


class Machine:
    def __init__(self, d, flag, answer):
        self.d, self.flag, self.answer = d, flag, answer
        self.log, self.heap, self.asked, self.live = [], HEAP, 0, set()
        u = self.u = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        m = image(d)
        u.mem_map(BASE, 0xa30000)
        u.mem_write(BASE, m)
        u.mem_map(HEAP, 0x100000)
        u.mem_map(STACK, 0x100000)
        u.mem_map(TRAP, 0x10000)
        self.traps = {}
        for slot, name in imports(m, d).items():
            self.w32(BASE + slot, self.trap('import ' + name, getattr(self, 'i_' + name.strip('_'), None)))
        self.w32(0x2e97b3c8, self.obj({0x20: ('new', self.new)}))          # the program's allocator
        for at, f in {0x2e08602c: self.empty_text, 0x2e04d128: self.nothing, 0x2e0c7fa0: self.flags,
                      0x2e5b1b88: self.discovery, 0x2e0c40b4: self.table, 0x2e0c4048: self.record,
                      0x2e110204: self.set_text, 0x2e0c4a00: self.set_number, 0x2e0c4818: self.set_number,
                      0x2e0c48dc: self.set_number, 0x2e0761c0: self.i_free, 0x2e089708: self.nothing,
                      0x2e455fb0: self.nothing, 0x2e0c6a4c: self.nothing, 0x2e0c64fc: self.nothing,
                      0x2e04c998: self.commit, 0x2e035564: self.nothing}.items():
            self.traps[at] = (hex(at), f)
        self.trace = set()
        u.hook_add(UC_HOOK_CODE, self.step)

    # memory
    def r32(self, a): return struct.unpack('<I', self.u.mem_read(a, 4))[0]
    def w32(self, a, v): self.u.mem_write(a, struct.pack('<I', v & 0xffffffff))
    def alloc(self, n):
        a = self.heap
        self.heap += n + 23 & ~7
        return a
    def wide(self, a):
        out = b''
        while a and self.u.mem_read(a, 2) != b'\0\0':
            out += self.u.mem_read(a, 2)
            a += 2
        return out.decode('utf-16-le')
    def put_text(self, a, s):
        b = s.encode('utf-16-le') + b'\0\0'
        if len(s) < 8:
            self.u.mem_write(a, b)
            self.w32(a + 0x14, 7)
        else:
            x = self.i_malloc(len(b))
            self.u.mem_write(x, b)
            self.w32(a, x)
            self.w32(a + 0x14, len(s))
        self.w32(a + 0x10, len(s))
    def trap(self, name, f):
        a = TRAP + 4 * len(self.traps)
        self.traps[a] = (name, f)
        return a | 1
    def obj(self, methods):
        o, v = self.alloc(64), self.alloc(0x100)
        self.w32(o, v)
        for off in range(0, 0x100, 4):
            name, f = methods.get(off, ('method +%#x' % off, None))
            self.w32(v + off, self.trap(name, f))
        return o

    # running
    def arg(self, i):
        if i < 4: return self.u.reg_read(UC_ARM_REG_R0 + i)
        return self.r32(self.u.reg_read(UC_ARM_REG_SP) + 4 * (i - 4))
    def step(self, u, address, size, _):
        self.trace.add(address)
        if address in self.traps:
            name, f = self.traps[address]
            if f is None: raise RuntimeError('not expected: %s from %08x' % (name, u.reg_read(UC_ARM_REG_LR)))
            r = f()
            u.reg_write(UC_ARM_REG_R0, (r or 0) & 0xffffffff)
            u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))

    # C library
    def i_malloc(self, n=None):
        a = self.alloc(self.arg(0) if n is None else n)
        self.live.add(a)
        return a
    def i_free(self):
        a = self.arg(0)
        assert not a or a in self.live, 'free of %#x' % a
        self.live.discard(a)
    def i_memcpy(self):
        self.u.mem_write(self.arg(0), bytes(self.u.mem_read(self.arg(1), self.arg(2))))
        return self.arg(0)
    i_memmove = i_memcpy
    def i_wcslen(self): return len(self.wide(self.arg(0)))
    def i_wcsncpy_s(self):
        s = self.wide(self.arg(2))
        s = s if self.arg(3) == 0xffffffff else s[:self.arg(3)]
        assert len(s) < self.arg(1)
        self.u.mem_write(self.arg(0), s.encode('utf-16-le') + b'\0\0')
        return 0
    def new(self): return self.i_malloc(self.arg(1))

    # the program's surroundings
    def nothing(self): return 0
    def empty_text(self):
        a = self.alloc(24)
        self.put_text(a, '')
        return a
    def flags(self):
        def value():
            assert self.arg(1) == 0x1fc
            return self.flag
        return self.obj({0x10: ('flags', lambda: self.obj({0x2c: ('flag', value)}))})
    def discovery(self):
        self.w32(self.arg(0), self.obj({4: ('release', self.nothing), 0xc: ('ask', self.ask)}))
        return self.arg(0)
    def ask(self):
        self.asked += 1
        if not self.answer: return NOT_FOUND
        o = self.r32(self.arg(5))
        self.put_text(o + 0x3c, self.answer[0])
        self.put_text(o + 0x78, self.answer[1])
        return 0
    def table(self): self.w32(self.arg(1), self.i_malloc(16))   # deleted by the caller too
    def record(self):
        a = self.i_malloc(16)                       # the caller deletes it
        self.w32(a, self.alloc(16))
        self.w32(self.arg(1), a)
        return self.arg(1)
    def set_text(self): self.log.append((self.arg(1), self.wide(self.arg(2))))
    def set_number(self): self.log.append((self.arg(1), self.arg(2)))
    def commit(self): self.log.append(('commit', 0))

    def create(self, kind, mode=2, address='someone.invented@gmail.com'):
        """as account creation (2e46b17c) calls it"""
        u = self.u
        request = self.alloc(0x200)
        for off, s in {0x18: '', 0x30: '', 0x48: '', 0x60: address, 0x7c: '', 0xd0: 'Some One', 0xf0: '', 0x108: '',
                       0x124: '', 0x164: ''}.items():
            self.put_text(request + off, s)
        for off, v in {0xc8: kind, 0xcc: 2, 0x144: mode, 0x148: 1}.items(): self.w32(request + off, v)
        service, session, result = self.alloc(0x900), self.alloc(16), self.alloc(16)
        self.w32(service + 0x3bc, self.obj({0x64: ('begin', self.nothing)}))
        self.w32(session, self.obj({0x48: ('id', self.nothing)}))
        saved = {}
        for i, r in enumerate(range(UC_ARM_REG_R4, UC_ARM_REG_R4 + 8)):
            u.reg_write(r, 0xa0a0a000 + i)
            saved[r] = 0xa0a0a000 + i
        sp = STACK + 0xf0000
        u.reg_write(UC_ARM_REG_SP, sp)
        end = self.trap('end', None) & ~1
        u.reg_write(UC_ARM_REG_LR, end | 1)
        for i, v in enumerate((service, result, session, request)): u.reg_write(UC_ARM_REG_R0 + i, v)
        entry = {4: 0x2e1bee6c, 10: 0x2e1bf2a0}.get(kind, 0x2e1bf1a0)
        before = len(self.live)
        u.emu_start(entry | 1, end, count=2000000)
        assert u.reg_read(UC_ARM_REG_PC) & ~1 == end
        assert u.reg_read(UC_ARM_REG_SP) == sp and all(u.reg_read(r) == v for r, v in saved.items())
        assert len(self.live) == before, 'memory left behind'
        assert self.r32(result) == 0 and self.u.mem_read(result + 4, 1) == b'\0'
        return self.log


def show(log):
    return '; '.join('%s = %s' % (NAMES.get(k, k), hex(v) if k == 0x67a else repr(v)) for k, v in log if k != 'commit')


def main():
    with open(sys.argv[1] if len(sys.argv) > 1 else p.ORIGINAL, 'rb') as f:
        old = f.read()
    new = p.patch(old)
    opt, secs = sections(new)
    pick, gmail = p.code()

    # 1. bytes
    ranges = []
    for i in range(len(new)):
        if old[i] != new[i]:
            if ranges and i - ranges[-1][1] <= 4: ranges[-1][1] = i + 1
            else: ranges.append([i, i + 1])
    text, pdata = [s for s in secs if s[0] == '.text'][0], [s for s in secs if s[0] == '.pdata'][0]
    size = struct.unpack_from('<I', new, opt + 96 + 28)[0]
    allowed = [(opt + 64, 4, 'checksum'), (opt + 96 + 28, 4, 'size of the unwind table'),
               (opt + 96 + 32, 8, 'signature'),
               (p.CALL - BASE - text[2] + text[4], 4, 'the call'),
               (p.PICK - BASE - text[2] + text[4], len(pick + gmail), 'pick and gmail'),
               (pdata[4] + size - 8, 8, 'unwind entry of gmail')]
    t = opt + struct.unpack_from('<H', new, opt - 4)[0]
    allowed.append((t + 8, 4, 'size of .text'))
    for a, b in ranges:
        what = [w for s, n, w in allowed if s <= a and b <= s + n]
        assert what, 'unexpected change at %#x' % a
        print('  file %06x-%06x  %s' % (a, b, what[0]))
    assert len(old) - len(new) == 0x46a8
    field = opt + 64
    assert p.checksum(old, field) + len(old) == struct.unpack_from('<I', old, field)[0], 'checksum: the method is wrong'
    assert p.checksum(new, field) + len(new) == struct.unpack_from('<I', new, field)[0]
    table = [struct.unpack_from('<II', new, pdata[4] + i) for i in range(0, size, 8)]
    assert all(a[0] < b[0] for a, b in zip(table, table[1:]))
    begin, unwind = table[-1]
    assert begin == p.GMAIL - BASE | 1 and (unwind >> 2 & 0x7ff) * 2 == len(gmail)
    like = next(a for a, w in table[:-1] if w & ~0x1ffc == p.UNWIND)
    m = image(new)
    assert m[like & ~1:(like & ~1) + 8] == gmail[:8], 'the unwind word describes another prologue'
    relocs, at = set(), secs[-1][4]
    end = at + struct.unpack_from('<I', new, opt + 96 + 44)[0]
    while at < end:
        page, n = struct.unpack_from('<II', new, at)
        relocs |= {page + (e & 0xfff) for e in struct.unpack_from('<%dH' % ((n - 8) // 2), new, at + 8) if e >> 12}
        at += n
    touched = [r for r in relocs if p.CALL - BASE - 3 <= r < p.CALL - BASE + 4 or p.PICK - BASE - 3 <= r < 0x623000]
    assert not touched
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
    for a, b in ((p.CALL - 6, p.CALL + 8), (p.PICK, p.GMAIL + len(gmail))):
        for q in md.disasm(m[a - BASE:b - BASE], a): print('    %08x  %-7s %s' % (q.address, q.mnemonic, q.op_str))
        print()

    # 2. behaviour
    good = ('imap.gmail.com', 'smtp.gmail.com')
    for flag in (0, 1):
        print('UseOutlookAutodetect = %d' % flag)
        was = Machine(old, flag, None)
        before = was.create(4)
        print('  Google before:', show(before))
        assert dict(before)[0x67a] == NOT_FOUND and was.asked == 1 and 0x61a not in dict(before)
        now = Machine(new, flag, None)
        after = now.create(4)
        print('  Google after: ', show(after))
        assert now.asked == 0 and p.GMAIL in now.trace
        wanted = Machine(old, flag, good)
        assert after == wanted.create(4) and wanted.asked == 1
        print('  the same, value for value, as the untouched DLL writes when the server answers with Gmail')
        a = dict(after)
        for at, value in ((p.IMAP, a[0x61a]), (p.SMTP, a[0x620])):
            assert m[at - BASE:].startswith(value.encode('utf-16-le') + b'\0\0')
        assert (a[0x61b], a[0x621], a[0x623], a[0x625], a[0x626]) == (1, 1, 1, 7, 4) and 0x67a not in a
        for kind, name in ((5, 'iCloud'), (6, 'POP or IMAP'), (8, 'POP'), (9, 'IMAP'), (10, 'Yahoo')):
            for answer in (None, ('imap.example.net', 'smtp.example.net')):
                x, y = Machine(old, flag, answer), Machine(new, flag, answer)
                assert x.create(kind, address='a@example.net') == y.create(kind, address='a@example.net')
                assert x.asked == y.asked == 1 and p.GMAIL not in y.trace
            print('  type %2d (%s): asks as before, same result with and without an answer' % (kind, name))
    print('sha256', hashlib.sha256(new).hexdigest(), len(new), 'bytes')
    print('all checks passed')


if __name__ == '__main__':
    main()
