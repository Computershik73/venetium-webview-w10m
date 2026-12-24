r"""make_internetmail.py - internetmail.dll of 15254.603 (ARM32) that knows Gmail's servers itself.

When a Google account is added in the phone's Settings, the system asks InternetMail.dll for the mail servers of
"@gmail.com" (whatever the account's own domain is: AccountsControlUI.dll puts it there for Google). InternetMail.dll has two
sources: a file on the phone, "C:\Program Files\mail-providers.xml", and https://ess.windowsphone.net/configure_email. The
server is gone, its name too; the first source is a stub in the shipped DLL: it looks whether the file is there and never
reads it. So the answer is 0x80070490 and the account is not made.

The stub's body gives the answer now: for gmail.com the names of the two servers; the rest of the result is already right when
it is made (IMAP, 993, SSL; SMTP, 465, SSL, with a password; the user's name is the whole address). For any other domain the
stub answers "not found" as without the file, and the lookup goes on to the server as before.

Before that the first source is made ready: it asks SHGetKnownFolderPath for "C:\Program Files". A phone has no such folder,
the call fails and the first source is not used at all. The
folder is not needed any more, so the preparation is done at once.

Changed: the middle of one function (its beginning, end and length stay, so the unwind data and the jump table entry fit), two
words of its literal pool, which are relocated as before, one string that only this source used, and four bytes after the
beginning of the preparation, which lead to its end.

  patch(data) -> data        test(data): runs the function in an emulator
  test/internetmail_chain.py: the whole way from the sync service's function on, with a phone's folders
"""
import hashlib
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, 'microsoft', 'InternetMail.dll')
SRC_SHA256 = 'f5b91a3d416c97e099e97de7275f03c77249758e121b017ba0c736a145723f07'
BASE = 0x10000000
START, FROM, TO, END = 0x200B0, 0x200C2, 0x2019A, 0x201D0      # the function, the part rewritten
NAME = 0x4AAC                                                  # L"\mail-providers.xml"
IMAP = 0xD50C                                                  # L"imap.gmail.com", used elsewhere too
WCSICMP, WCSCHR, GUARD = 0x823FC, 0x82414, 0x82500             # pointers: two imports, the control flow guard's check
SMTP = 'smtp.gmail.com'
READY, READY_END = 0x20018, 0x20092                            # the preparation: after its beginning; "mov r0, r4" and its end
# r1 the address, r2 who waits for the answer, r3 the result
CODE = '''
    mov   r4, r1
    mov   r5, r3
    mov   r7, r2
    ldr   r6, [pc, #{notfound}]
    cbz   r4, answer
    cbz   r5, answer
    ldr   r3, [pc, #{wcschr}]
    movs  r1, #0x40
    mov   r0, r4
    ldr   r3, [r3]
    blx   r3
    cbz   r0, answer
    adds  r4, r0, #2
    ldr   r3, [pc, #{wcsicmp}]
    ldr   r1, [pc, #{imap}]
    adds  r1, #10
    mov   r0, r4
    ldr   r3, [r3]
    blx   r3
    cbnz  r0, answer
    ldr   r3, [r5]
    ldr.w r8, [r3, #0x0c]
    ldr   r3, [pc, #{guard}]
    mov   r0, r8
    ldr   r3, [r3]
    blx   r3
    mov   r0, r5
    mov   r1, r4
    blx   r8
    ldr   r3, [r5]
    ldr.w r8, [r3, #0x14]
    ldr   r3, [pc, #{guard}]
    mov   r0, r8
    ldr   r3, [r3]
    blx   r3
    mov   r0, r5
    ldr   r1, [pc, #{imap}]
    blx   r8
    ldr   r3, [r5]
    ldr.w r8, [r3, #0x24]
    ldr   r3, [pc, #{guard}]
    mov   r0, r8
    ldr   r3, [r3]
    blx   r3
    mov   r0, r5
    ldr   r1, [pc, #{smtp}]
    blx   r8
    movs  r6, #0
answer:
    cbz   r7, done
    ldr   r3, [r7]
    ldr   r4, [r3, #0xc]
    ldr   r3, [pc, #{guard}]
    mov   r0, r4
    ldr   r3, [r3]
    blx   r3
    mov   r0, r7
    mov   r1, r6
    blx   r4
done:
'''
POOL = {'guard': 0x201AC, 'smtp': 0x201B0, 'notfound': 0x201B8, 'imap': 0x201BC, 'wcsicmp': 0x201C0, 'wcschr': 0x201CC}


def off(d, rva):
    pe = struct.unpack_from('<I', d, 60)[0]
    n, opt = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
    for i in range(n):
        s = pe + 24 + opt + 40 * i
        vs, va, rs, ro = struct.unpack_from('<4I', d, s + 8)
        if va <= rva < va + max(vs, rs):
            return rva - va + ro
    raise ValueError(hex(rva))


def assemble():
    """the code of the middle part; the literals' distances depend on where each instruction lands"""
    import keystone
    ks = keystone.Ks(keystone.KS_ARCH_ARM, keystone.KS_MODE_THUMB)
    lines, at, out, labels = [x.strip() for x in CODE.strip().splitlines()], FROM, [], {}
    for x in lines:                                             # sizes: all are 2 bytes but the .w ones
        if x.endswith(':'):
            labels[x[:-1]] = at
        else:
            at += 4 if '.w' in x else 2
    assert at <= TO, hex(at)
    at = FROM
    for x in lines:
        if x.endswith(':'):
            continue
        size = 4 if '.w' in x else 2
        for k, v in POOL.items():
            x = x.replace('{%s}' % k, str(v - ((at + 4) & ~3)))
        op = x.split()[0]
        if op in ('cbz', 'cbnz'):                               # by hand: T1, forward only
            r, t = int(x.split()[1][1:-1]), labels[x.split()[2]] - (at + 4)
            assert 0 <= t <= 126 and not t & 1, x
            b = struct.pack('<H', 0xB100 | (0x800 if op == 'cbnz' else 0) | (t >> 6) << 9 | (t >> 1 & 31) << 3 | r)
        else:
            b = bytes(ks.asm(x, at)[0])
        assert len(b) == size, (x, b.hex())
        out.append(b)
        at += size
    code = b''.join(out)
    return code + b'\x00\xbf' * ((TO - FROM - len(code)) // 2)  # nop up to the end that stays


def patch(data):
    assert hashlib.sha256(data).hexdigest() == SRC_SHA256
    d = bytearray(data)

    def w(rva, old, new):
        o = off(d, rva)
        assert len(old) == len(new) and d[o:o + len(old)] == old, hex(rva)
        d[o:o + len(new)] = new
    u = lambda v: struct.pack('<I', v)  # noqa: E731
    code = assemble()
    o = off(d, FROM)
    d[o:o + len(code)] = code
    # the preparation: mov r5, r0; ldr r0, =FOLDERID_ProgramFiles  ->  movs r4, #0; b to "mov r0, r4"
    w(READY, bytes.fromhex('05462448'), struct.pack('<2H', 0x2400, 0xE000 | (READY_END - (READY + 2 + 4)) >> 1))
    assert d[off(d, READY_END):off(d, READY_END) + 2] == b'\x20\x46'
    w(0x201B0, u(BASE + 0x4BA0), u(BASE + NAME))                # the source file's name in the trace
    w(0x201BC, u(BASE + 0x82264), u(BASE + IMAP))               # FindClose
    w(0x201C0, u(BASE + 0x82268), u(BASE + WCSICMP))            # FindFirstFileW
    old = '\\mail-providers.xml\0'.encode('utf-16le')
    w(NAME, old, (SMTP + '\0').encode('utf-16le').ljust(len(old), b'\0'))
    return bytes(d)


def test(data, delta=0x540000):
    """the function in an emulator, at another address than the file is made for, as the phone loads it"""
    import unicorn
    from unicorn import arm_const as A
    base = BASE + delta
    pe = struct.unpack_from('<I', data, 60)[0]
    size = struct.unpack_from('<I', data, pe + 24 + 56)[0]
    results = {}
    for mail in ('someone@gmail.com', '@gmail.com', 'A.B@GMail.Com', 'someone@gmail.co', 'someone@xgmail.com', 'someone@example.org', 'nobody', '', None):
        for sink in (True, False):
            mu = unicorn.Uc(unicorn.UC_ARCH_ARM, unicorn.UC_MODE_THUMB)
            mu.mem_map(base, (size + 0xFFF) & ~0xFFF)
            n, opt = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
            for i in range(n):
                va, rs, ro = struct.unpack_from('<3I', data, pe + 24 + opt + 40 * i + 12)
                mu.mem_write(base + va, bytes(data[ro:ro + rs]))
            ro, rs = struct.unpack_from('<2I', data, pe + 24 + 96 + 40)
            o = off(data, ro)
            e = o + rs
            while o < e:
                pg, sz = struct.unpack_from('<2I', data, o)
                for k in range((sz - 8) // 2):
                    x = struct.unpack_from('<H', data, o + 8 + 2 * k)[0]
                    if x >> 12 == 3:
                        a = base + pg + (x & 0xFFF)
                        mu.mem_write(a, struct.pack('<I', struct.unpack('<I', mu.mem_read(a, 4))[0] + delta & 0xFFFFFFFF))
                o += sz
            H, S = 0x70000000, 0x60000000                       # what it calls; data and the stack
            mu.mem_map(H, 0x1000)
            mu.mem_map(S, 0x20000)
            names = {0x10: 'wcschr', 0x20: '_wcsicmp', 0x30: 'guard', 0x40: 'cookie_push', 0x50: 'cookie_pop', 0x60: 'answer', 0xFF0: 'end'}
            for k in range(32):
                names[0x100 + 16 * k] = 'set_%x' % (4 * k)
                mu.mem_write(S + 0x100 + 4 * k, struct.pack('<I', H + 0x100 + 16 * k + 1))      # the result's table
                mu.mem_write(S + 0x200 + 4 * k, struct.pack('<I', H + 0x60 + 1 if k == 3 else 0))
            mu.mem_write(S + 0x10, struct.pack('<I', S + 0x100))
            mu.mem_write(S + 0x20, struct.pack('<I', S + 0x200))
            for p, h in ((WCSCHR, 0x10), (WCSICMP, 0x20), (GUARD, 0x30)):
                mu.mem_write(base + p, struct.pack('<I', H + h + 1))
            if mail is not None:
                mu.mem_write(S + 0x400, (mail + '\0').encode('utf-16le'))
            calls, checked = [], []

            def text(a):
                s = b''
                while True:
                    c = bytes(mu.mem_read(a, 2))
                    if c == b'\0\0':
                        return s.decode('utf-16le')
                    s, a = s + c, a + 2

            def hook(uc, a, _size, _):
                if base + 0x15050 == a:
                    uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
                    return
                if base + 0x15068 == a:
                    uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
                    return
                if not H <= a < H + 0x1000:
                    assert base + START <= a < base + END, hex(a - base)
                    return
                f = names[a - H]
                r = [uc.reg_read(x) for x in (A.UC_ARM_REG_R0, A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3)]
                if f == 'end':
                    uc.emu_stop()
                    return
                ret = r[0]
                if f == 'wcschr':
                    t = text(r[0])
                    ret = r[0] + 2 * t.index(chr(r[1])) if chr(r[1]) in t else 0
                elif f == '_wcsicmp':
                    ret = 0 if text(r[0]).lower() == text(r[1]).lower() else 1
                elif f == 'guard':
                    checked.append(r[0])
                elif f == 'answer':
                    assert r[0] == S + 0x20 and checked[-1] == a + 1
                    calls.append(('answer', hex(r[1])))
                else:
                    assert r[0] == S + 0x10 and checked[-1] == a + 1
                    calls.append((f, text(r[1])))
                for x in (A.UC_ARM_REG_R1, A.UC_ARM_REG_R2, A.UC_ARM_REG_R3, A.UC_ARM_REG_R12):     # nothing may count on these
                    uc.reg_write(x, 0xDEAD0000 + x)
                uc.reg_write(A.UC_ARM_REG_R0, ret)
                uc.reg_write(A.UC_ARM_REG_PC, uc.reg_read(A.UC_ARM_REG_LR))
            mu.hook_add(unicorn.UC_HOOK_CODE, hook)
            keep = {getattr(A, 'UC_ARM_REG_R%d' % k): 0x1111 * k for k in range(4, 12)}
            for k, v in keep.items():
                mu.reg_write(k, v)
            sp = S + 0x1F000
            for k, v in ((A.UC_ARM_REG_SP, sp), (A.UC_ARM_REG_LR, H + 0xFF1), (A.UC_ARM_REG_R0, S + 0x800),
                         (A.UC_ARM_REG_R1, S + 0x400 if mail is not None else 0), (A.UC_ARM_REG_R2, S + 0x20 if sink else 0), (A.UC_ARM_REG_R3, S + 0x10)):
                mu.reg_write(k, v)
            mu.emu_start(base + START | 1, 0, count=2000)
            assert mu.reg_read(A.UC_ARM_REG_PC) & ~1 == H + 0xFF0 and mu.reg_read(A.UC_ARM_REG_SP) == sp and mu.reg_read(A.UC_ARM_REG_R0) == 0
            assert all(mu.reg_read(k) == v for k, v in keep.items())
            found = bool(mail) and mail.lower().endswith('@gmail.com')
            want = [('set_c', mail.split('@')[1]), ('set_14', 'imap.gmail.com'), ('set_24', SMTP)] if found else []
            assert calls == want + ([('answer', '0x0' if found else '0x80070490')] if sink else []), (mail, sink, calls)
            results[mail, sink] = calls
    return results


if __name__ == '__main__':
    new = patch(open(SRC, 'rb').read())
    a = open(SRC, 'rb').read()
    print('changed bytes:', sum(x != y for x, y in zip(a, new)), 'of', len(a))
    for k, v in test(new).items():
        print(k, v)
