"""arm_emu.py - runs functions of ARM32 Windows DLLs on the PC: the DLLs' own code, with everything they import played here.

    e = Emu()
    m = e.load('internetmail.dll', data)      # placed at another address than it is made for, as the phone does
    e.on('SHGetKnownFolderPath', lambda e, a: 0x80070002)
    e.start(m)                                # the DLL's entry point, as LoadLibrary calls it
    r0 = e.call(m.exports['GetAutoConfigManager'], out)

Imports of a DLL that is loaded here go to its exports; the rest go to handlers by name. A function without a handler stops
the run with its name, so nothing is skipped silently. Indirect calls go through the control flow guard's check as on the
phone: the target must be in the DLL's own table of such functions, or in a DLL built without the guard.
"""
import struct

import keystone
import unicorn
from unicorn import arm_const as A

HOOKS, HEAP, STACK, TEB = 0x70000000, 0x40000000, 0x60000000, 0x7FFD0000
E_FILE_NOT_FOUND = 0x80070002


class Stop(Exception):
    pass


class Module:
    pass


class Args:
    """a[0], a[1] ... : the call's arguments"""
    def __init__(self, e):
        self.e = e

    def __getitem__(self, i):
        if i < 4:
            return self.e.mu.reg_read((A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)[i])
        return self.e.u32(self.e.mu.reg_read(A.UC_ARM_REG_SP) + 4 * (i - 4))


class Emu:
    def __init__(self, trace=False):
        self.mu = mu = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_THUMB)
        self.trace, self.modules, self.names, self.slots, self.log = trace, {}, {}, {}, []
        self.handlers, self.events, self.handle, self.last_error, self.error = dict(HANDLERS), {}, 0x100, 0, None
        self.next_base, self.heap, self.once = 0x11540000, HEAP, {}
        mu.mem_map(HOOKS, 0x10000)
        mu.mem_write(HOOKS, b'\x70\x47\x00\xbf' * 0x4000)       # bx lr; nop
        mu.mem_map(HEAP, 0x400000)
        mu.mem_map(STACK, 0x100000)
        mu.mem_map(TEB, 0x10000)
        mu.reg_write(A.UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 2, 0xF << 20))                    # floating point on
        mu.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
        mu.reg_write(A.UC_ARM_REG_CP_REG, (15, 0, 0, 13, 0, 0, 2, TEB))
        self.end = self.slot('(end)')
        # _initterm calls into the DLL, so it is ARM code itself
        code = bytes(keystone.Ks(keystone.KS_ARCH_ARM, keystone.KS_MODE_THUMB).asm(
            'push {r4,r5,r6,lr}; mov r4,r0; mov r5,r1; b check; next: ldr r3,[r4]; adds r4,#4; cmp r3,#0; beq check; blx r3; '
            'check: cmp r4,r5; bne next; pop {r4,r5,r6,pc}')[0])
        self.initterm = self.alloc(len(code), code) | 1
        mu.mem_protect(HEAP, 0x400000, unicorn.UC_PROT_ALL)
        mu.hook_add(unicorn.UC_HOOK_CODE, self._hooked, begin=HOOKS, end=HOOKS + 0xFFFF)
        mu.hook_add(unicorn.UC_HOOK_MEM_INVALID, self._bad)

    # memory
    def alloc(self, n, data=b''):
        p = self.heap
        self.heap += (n + 15 & ~15) + 16
        assert self.heap < HEAP + 0x400000
        if data:
            self.mu.mem_write(p, bytes(data))
        return p

    def u32(self, a):
        return struct.unpack('<I', self.mu.mem_read(a, 4))[0]

    def put(self, a, v):
        self.mu.mem_write(a, struct.pack('<I', v & 0xFFFFFFFF))

    def read(self, a, n):
        return bytes(self.mu.mem_read(a, n))

    def wstr(self, a):
        s = b''
        while True:
            c = self.read(a, 2)
            if c == b'\0\0':
                return s.decode('utf-16le')
            s, a = s + c, a + 2

    def text(self, s):
        return self.alloc(2 * len(s) + 2, (s + '\0').encode('utf-16le'))

    # modules
    def slot(self, name):
        if name not in self.slots:
            p = HOOKS + 4 * (len(self.slots) + 1)
            self.slots[name], self.names[p] = p, name
        return self.slots[name] | 1

    def on(self, name, f):
        self.handlers[name] = f

    def load(self, name, data):
        u = lambda o: struct.unpack_from('<I', data, o)[0]  # noqa: E731
        pe = u(60)
        n, osz = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
        opt = pe + 24
        m = Module()
        m.name, m.base, m.size, m.made_for = name, self.next_base, u(opt + 56), u(opt + 28)
        m.entry = m.base + u(opt + 16)
        self.next_base += (m.size + 0x1FFFF) & ~0xFFFF
        img = bytearray((m.size + 0xFFF) & ~0xFFF)
        img[:0x1000] = data[:0x1000]
        for i in range(n):
            vs, va, rs, ro = struct.unpack_from('<4I', data, opt + osz + 40 * i + 8)
            img[va:va + min(rs, vs)] = data[ro:ro + min(rs, vs)]
        iu = lambda o: struct.unpack_from('<I', img, o)[0]  # noqa: E731
        d = lambda i: struct.unpack_from('<2I', img, opt + 96 + 8 * i)  # noqa: E731
        o, size = d(5)
        e = o + size
        while o < e:                                            # moved to the new address
            pg, sz = struct.unpack_from('<2I', img, o)
            for k in range((sz - 8) // 2):
                x = struct.unpack_from('<H', img, o + 8 + 2 * k)[0]
                a = pg + (x & 0xFFF)
                if x >> 12 == 3:
                    struct.pack_into('<I', img, a, iu(a) + m.base - m.made_for & 0xFFFFFFFF)
                elif x >> 12 == 7:                              # MOVW, MOVT pair
                    lo, hi = _movt(img, a), _movt(img, a + 4)
                    v = (hi << 16 | lo) + m.base - m.made_for & 0xFFFFFFFF
                    _movt(img, a, v & 0xFFFF)
                    _movt(img, a + 4, v >> 16)
                else:
                    assert x >> 12 == 0, x
            o += sz
        s = lambda o: bytes(img[o:img.index(b'\0', o)]).decode('latin1')  # noqa: E731
        m.exports = {}
        if d(0)[1]:
            o = d(0)[0]
            for i in range(iu(o + 24)):
                f = struct.unpack_from('<H', img, iu(o + 36) + 2 * i)[0]
                m.exports[s(iu(iu(o + 32) + 4 * i))] = m.base + iu(iu(o + 28) + 4 * f)
        m.imports = {}

        def bind(o, step, nt, it, nm):
            while iu(o + nm):
                dll, k = s(iu(o + nm)).lower().removesuffix('.dll'), 0
                while True:
                    v = iu((iu(o + nt) or iu(o + it)) + 4 * k)
                    if not v:
                        break
                    f = '%s#%d' % (dll, v & 0xFFFF) if v >> 31 else s(v + 2)
                    a = iu(o + it) + 4 * k
                    m.imports[f] = m.base + a
                    other = self.modules.get(dll)
                    p = other.exports[f] if other else self.initterm if f == '_initterm' else self.slot(f)
                    struct.pack_into('<I', img, a, p)
                    k += 1
                o += step
        if d(1)[1]:
            bind(d(1)[0], 20, 0, 16, 12)
        if d(13)[1]:
            bind(d(13)[0], 32, 16, 12, 4)                       # delay-loaded: bound at once
        m.guarded, m.guards = set(), bool(struct.unpack_from('<H', data, opt + 70)[0] & 0x4000)
        lc = d(10)[0]
        if lc and iu(lc + 0x3C):                                # the loader gives each DLL its own stack cookie
            struct.pack_into('<I', img, iu(lc + 0x3C) - m.base, 0x5EC0C00C)
        if lc and iu(lc) >= 0x5C and iu(lc + 0x48):
            tab, cnt, fl = (iu(lc + k) for k in (0x50, 0x54, 0x58))
            step = 4 + (fl >> 28)
            m.guarded = {m.base + iu(tab - m.base + step * i) & ~1 for i in range(cnt)}
            struct.pack_into('<I', img, iu(lc + 0x48) - m.base, self.slot('(guard)'))
        self.mu.mem_map(m.base, len(img))
        self.mu.mem_write(m.base, bytes(img))
        self.modules[name.lower().removesuffix('.dll')] = m
        return m

    # running
    def _bad(self, uc, access, a, size, value, _):
        self.error = 'memory %08x, from %s' % (a, self.where(uc.reg_read(A.UC_ARM_REG_PC)))
        return False

    def where(self, a):
        for m in self.modules.values():
            if m.base <= a < m.base + m.size:
                return '%s+%x' % (m.name, a - m.base)
        return self.names.get(a & ~3, hex(a))

    def _hooked(self, uc, a, _size, _):
        name = self.names.get(a)
        if name is None:
            return
        if name == '(end)':
            uc.emu_stop()
            return
        try:
            if name == '(guard)':
                t = uc.reg_read(A.UC_ARM_REG_R0)
                if not t & 1:
                    raise Stop('call to an ARM address %s' % self.where(t))
                if not HOOKS <= t < HOOKS + 0x10000 and not any(
                        t & ~1 in m.guarded or not m.guards and m.base <= t < m.base + m.size for m in self.modules.values()):
                    raise Stop('the control flow guard stops a call to %s' % self.where(t & ~1))
                return                                          # all registers but r12 stay
            f = self.handlers.get(name)
            if f is None:
                raise Stop('no handler for %s, called from %s' % (name, self.where(uc.reg_read(A.UC_ARM_REG_LR) & ~1)))
            r = f(self, Args(self)) if callable(f) else f
            if self.trace:
                print('  %-28s = %x   from %s' % (name, (r or 0) & 0xFFFFFFFF, self.where(uc.reg_read(A.UC_ARM_REG_LR) & ~1)))
            for x in (A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3, A.UC_ARM_REG_R12):     # nothing may count on these
                uc.reg_write(x, 0xDEAD0000 + x)
            uc.reg_write(A.UC_ARM_REG_R0, (r or 0) & 0xFFFFFFFF)
        except Exception as x:                                  # an exception must not cross the emulator
            self.error = x
            uc.emu_stop()

    def call(self, address, *args, limit=5000000):
        mu, sp = self.mu, STACK + 0xF0000
        for k in range(4, 12):
            mu.reg_write(getattr(A, 'UC_ARM_REG_R%d' % k), 0x1111 * k)
        for i, v in enumerate(args[4:]):
            self.put(sp + 4 * i, v)
        for i, v in enumerate(args[:4]):
            mu.reg_write((A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)[i], v & 0xFFFFFFFF)
        mu.reg_write(A.UC_ARM_REG_SP, sp)
        mu.reg_write(A.UC_ARM_REG_LR, self.end)
        self.error = None
        try:
            mu.emu_start(address | 1, 0, count=limit)
        except unicorn.UcError as x:
            raise Stop('%s: %s' % (x, self.error or self.where(mu.reg_read(A.UC_ARM_REG_PC)))) from None
        if self.error:
            raise self.error if isinstance(self.error, Exception) else Stop(self.error)
        if mu.reg_read(A.UC_ARM_REG_PC) & ~1 != self.end & ~1:
            raise Stop('did not come back: %s' % self.where(mu.reg_read(A.UC_ARM_REG_PC)))
        assert mu.reg_read(A.UC_ARM_REG_SP) == sp
        assert all(mu.reg_read(getattr(A, 'UC_ARM_REG_R%d' % k)) == 0x1111 * k for k in range(4, 12))
        return mu.reg_read(A.UC_ARM_REG_R0)

    def start(self, m):
        assert self.call(m.entry, m.base, 1, 0) == 1, 'the entry point of %s refused' % m.name


def _movt(img, a, v=None):
    """the 16-bit number in a Thumb MOVW/MOVT"""
    h1, h2 = struct.unpack_from('<2H', img, a)
    if v is None:
        return (h1 & 15) << 12 | (h1 >> 10 & 1) << 11 | (h2 >> 12 & 7) << 8 | h2 & 0xFF
    struct.pack_into('<2H', img, a, h1 & ~0x40F | v >> 12 | (v >> 11 & 1) << 10, h2 & ~0x70FF | (v >> 8 & 7) << 12 | v & 0xFF)


# what the DLLs ask of Windows
def _set(e, a):
    e.mu.mem_write(a[0], bytes([a[1] & 255]) * a[2]) if a[2] else None
    return a[0]


def _copy(e, a):
    if a[2]:
        e.mu.mem_write(a[0], e.read(a[1], a[2]))
    return a[0]


def _event(e, a):
    e.handle += 4
    e.events[e.handle] = [bool(a[2]), a[1]]                     # signalled, stays so
    return e.handle


def _wait(e, a):
    s = e.events[a[0]]
    if not s[0]:
        raise Stop('waits for something that nobody will do: %s' % e.where(e.mu.reg_read(A.UC_ARM_REG_LR) & ~1))
    s[0] = bool(s[1])
    return 0


def _signal(e, a):
    e.events[a[0]][0] = True
    return 1


def _chr(e, a):
    s = e.wstr(a[0])
    return a[0] + 2 * s.index(chr(a[1])) if chr(a[1]) in s else 0


def _icmp(e, a):
    x, y = e.wstr(a[0]).lower(), e.wstr(a[1]).lower()
    return (x > y) - (x < y)


def _guid(e, a):
    d = e.read(a[0], 16)
    s = '{%08X-%04X-%04X-%s-%s}' % (*struct.unpack_from('<IHH', d), d[8:10].hex().upper(), d[10:].hex().upper())
    e.mu.mem_write(a[1], (s + '\0').encode('utf-16le'))
    return len(s) + 1


def _time(e, a):
    e.mu.mem_write(a[0], struct.pack('<Q', 134000000000000000))


def _once_begin(e, a):
    done = e.once.get(a[0])
    if done is None and a[1] & 1:                               # only asks whether it is done
        e.last_error = 31
        return 0
    e.put(a[2], done is None)
    if done is not None and a[3]:
        e.put(a[3], done)
    return 1


def _once_complete(e, a):
    e.once[a[0]] = a[2]
    return 1


def _last_error(e, a):
    e.last_error = a[0]


HANDLERS = {
    'GetProcessHeap': 1, 'HeapAlloc': lambda e, a: e.alloc(a[2]), 'HeapFree': 1,
    'malloc': lambda e, a: e.alloc(a[0]), 'free': 0, 'LocalAlloc': lambda e, a: e.alloc(a[1]), 'LocalFree': 0, 'CoTaskMemFree': 0,
    'memset': _set, 'memcpy': _copy, 'memmove': _copy, 'memcmp': lambda e, a: int(e.read(a[0], a[2]) != e.read(a[1], a[2])) if a[2] else 0,
    'wcslen': lambda e, a: len(e.wstr(a[0])), 'wcschr': _chr, '_wcsicmp': _icmp,
    'EnableInProcTracingForProvider': 0, 'EventRegister': 0, 'EventUnregister': 0, 'EventSetInformation': 0, 'EventWrite': 0, 'EventWriteTransfer': 0, 'EventActivityIdControl': 0,
    'InitializeCriticalSection': 1, 'InitializeCriticalSectionEx': 1, 'EnterCriticalSection': 0, 'LeaveCriticalSection': 0, 'DeleteCriticalSection': 0,
    'InitializeSRWLock': 0, 'AcquireSRWLockExclusive': 0, 'ReleaseSRWLockExclusive': 0, 'AcquireSRWLockShared': 0, 'ReleaseSRWLockShared': 0,
    'CreateEventW': _event, 'SetEvent': _signal, 'WaitForSingleObject': _wait, 'CloseHandle': 1,
    'GetLastError': lambda e, a: e.last_error, 'SetLastError': _last_error,
    'GetSystemTimeAsFileTime': _time, 'GetTickCount': 1000, 'GetTickCount64': 1000, 'GetCurrentProcessId': 4, 'GetCurrentThreadId': 8, 'Sleep': 0,
    '_onexit': lambda e, a: a[0], '__dllonexit': lambda e, a: a[0], '_lock': 0, '_unlock': 0,
    'IsDebuggerPresent': 0, 'OutputDebugStringW': 0, 'StringFromGUID2': _guid, 'RegGetValueW': 2,
    'InitOnceBeginInitialize': _once_begin, 'InitOnceComplete': _once_complete, 'LoadLibraryExW': 0x7E000000, 'LoadLibraryW': 0x7E000000, 'FreeLibrary': 1,
}
