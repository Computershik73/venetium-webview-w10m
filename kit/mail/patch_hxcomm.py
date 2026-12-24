"""patch_hxcomm.py [ORIGINAL [RESULT]]: Mail for Windows 10 Mobile adds Google accounts again.

Mail 16006.11001.20116.0 (ARM32) asks a server for the mail servers of every new account, and that
server no longer exists, so each attempt ends with 0x80070490.
This changes HxComm.dll so that an account of type 4 (InternetGoogle) gets Gmail's two host names
instead of the request. All other types still make the request, as before.

    2e1c60e4  makes the account's record from the discovery's answer. It has an empty answer object
              ready: port 993 with SSL, port 465 with SSL, user name = address, log in to send. Those
              are Gmail's settings already; only the two host names are missing.
    2e1c6176  reads the address of the discovery's method (4 bytes); now it calls `pick`.
    pick      returns that same address, or that of `gmail` for type 4.
    gmail     is called in place of the discovery: puts the host names into the answer, returns S_OK.

`pick` and `gmail` go into the zeros between the end of .text and the end of its last page in the file.
`gmail` has a frame, so it gets an unwind entry in the zeros after .pdata's last one. No absolute
addresses, so no relocations. The Microsoft signature no longer fits and is cut off: the result has to
be signed by whoever installs it. Microsoft's file is not in this repository; nothing here downloads it.
"""
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ORIGINAL = os.path.join(os.path.dirname(HERE), 'microsoft', 'HxComm.dll')
RESULT = os.path.join(HERE, 'out', 'HxComm.dll')

SHA256 = 'a38fa2d8011cca29876ada18c53137c94efbcca9db1fca4f3995d3df70663589'
BASE = 0x2e010000
CALL = 0x2e1c6176       # ldr r1, [r1] ; ldr r1, [r1, #0xc] -- r1: the discovery, r6: the request
PICK = 0x2e632d10       # .text ends at 2e632d0e, its last page in the file at 2e632e00
GMAIL = PICK + 0x18
ASSIGN = 0x2e07fd40     # wstring::assign(this, text, length)
IMAP = 0x2e687404       # L"imap.gmail.com:993:1", the program's own; the first 14 characters are used
SMTP = 0x2e687430       # L"smtp.gmail.com:465:1"
UNWIND = 0xfd306001     # packed: push {r3, r4, r11, lr}; add r11, sp, #8 -- as 5288 functions here have


def bl(at, to):
    off = to - (at + 4)
    assert -(1 << 24) <= off < 1 << 24 and not off & 1
    s = off >> 31 & 1
    j1, j2 = (1 - (off >> 23 & 1)) ^ s, (1 - (off >> 22 & 1)) ^ s
    return struct.pack('<HH', 0xf000 | s << 10 | off >> 12 & 0x3ff, 0xd000 | j1 << 13 | j2 << 11 | off >> 1 & 0x7ff)


def mov32(reg, value):
    """movw reg, #low ; movt reg, #high"""
    out = b''
    for op, v in ((0xf240, value & 0xffff), (0xf2c0, value >> 16 & 0xffff)):
        out += struct.pack('<HH', op | (v >> 11 & 1) << 10 | v >> 12, (v >> 8 & 7) << 12 | reg << 8 | v & 0xff)
    return out


def code():
    pick = bytes.fromhex(
        '0968'          # ldr    r1, [r1]            the two instructions replaced at CALL
        'c968'          # ldr    r1, [r1, #0xc]
        'd6f8c8c0'      # ldr.w  ip, [r6, #0xc8]     the account's type
        'bcf1040f'      # cmp.w  ip, #4
        '00d0'          # beq    1f
        '7047'          # bx     lr
        '0ff20501'      # 1: adr.w r1, gmail + 1
        '7047'          # bx     lr
        '00bf')         # nop
    assert PICK + len(pick) == GMAIL
    # HRESULT gmail(this, id, id, [sp] address, [sp+4] answer **, [sp+8] text *)
    gmail = bytes.fromhex(
        '2de91848'      # push.w {r3, r4, fp, lr}
        '0df1080b'      # add.w  fp, sp, #8
        '059c'          # ldr    r4, [sp, #0x14]
        '2468')         # ldr    r4, [r4]            the answer object
    for field, text in ((0x3c, IMAP), (0x78, SMTP)):    # its incoming and outgoing host
        gmail += struct.pack('<HH', 0xf104, field)      # add.w  r0, r4, #field
        add = GMAIL + len(gmail) + 8
        gmail += mov32(1, text - (add + 4) & 0xffffffff)
        gmail += bytes.fromhex('7944'                   # add    r1, pc
                               '0e22')                  # movs   r2, #14
        gmail += bl(GMAIL + len(gmail), ASSIGN)
    gmail += bytes.fromhex(
        '0020'          # movs   r0, #0
        'bde81888')     # pop.w  {r3, r4, fp, pc}
    return pick, gmail


def checksum(d, field):
    d = d + b'\0' * (-len(d) % 4)
    s = sum(struct.unpack('<%dI' % (len(d) // 4), d)) - struct.unpack_from('<I', d, field)[0]
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return s


def patch(original):
    if hashlib.sha256(original).hexdigest() != SHA256:
        raise SystemExit('not HxComm.dll of Mail 16006.11001.20116.0: nothing written')
    d = bytearray(original)
    pe = struct.unpack_from('<I', d, 0x3c)[0]
    opt = pe + 24
    table = opt + struct.unpack_from('<H', d, pe + 20)[0]
    sections = {}
    for i in range(struct.unpack_from('<H', d, pe + 6)[0]):
        h = table + 40 * i
        sections[bytes(d[h:h + 8]).rstrip(b'\0').decode()] = (h,) + struct.unpack_from('<IIII', d, h + 8)

    def replace(offset, old, new):
        if bytes(d[offset:offset + len(old)]) != old or len(old) != len(new):
            raise SystemExit('unexpected bytes at file offset %#x: nothing written' % offset)
        d[offset:offset + len(new)] = new

    head, vsize, va, raw, start = sections['.text']
    text = lambda address: address - BASE - va + start
    pick, gmail = code()
    body = pick + gmail
    end = PICK + len(body) - BASE - va
    if not vsize <= PICK - BASE - va or end > raw:
        raise SystemExit('no room after .text: nothing written')
    replace(text(CALL), bytes.fromhex('0968c968'), bl(CALL, PICK))
    replace(text(PICK), bytes(len(body)), body)
    replace(head + 8, struct.pack('<I', vsize), struct.pack('<I', end))

    _, pvsize, pva, praw, pstart = sections['.pdata']
    where = opt + 96 + 8 * 3
    rva, size = struct.unpack_from('<II', d, where)
    if rva != pva or size + 8 > min(pvsize, praw):
        raise SystemExit('no room after .pdata: nothing written')
    last = struct.unpack_from('<I', d, pstart + size - 8)[0]
    entry = struct.pack('<II', GMAIL - BASE | 1, UNWIND | len(gmail) // 2 << 2)
    assert last < GMAIL - BASE
    replace(pstart + size, bytes(8), entry)
    replace(where + 4, struct.pack('<I', size), struct.pack('<I', size + 8))

    where = opt + 96 + 8 * 4                                    # the signature, at the end of the file
    cert, size = struct.unpack_from('<II', d, where)
    if cert + size != len(d):
        raise SystemExit('the signature is not where it was: nothing written')
    replace(where, struct.pack('<II', cert, size), bytes(8))
    del d[cert:]

    struct.pack_into('<I', d, opt + 64, 0)
    struct.pack_into('<I', d, opt + 64, checksum(bytes(d), opt + 64) + len(d))
    return bytes(d)


if __name__ == '__main__':
    source = sys.argv[1] if len(sys.argv) > 1 else ORIGINAL
    target = sys.argv[2] if len(sys.argv) > 2 else RESULT
    with open(source, 'rb') as f:
        result = patch(f.read())
    os.makedirs(os.path.dirname(os.path.abspath(target)), exist_ok=True)
    with open(target, 'wb') as f:
        f.write(result)
    print(target, len(result), 'bytes, unsigned')
    print('sha256', hashlib.sha256(result).hexdigest())
