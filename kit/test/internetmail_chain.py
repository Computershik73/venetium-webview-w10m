r"""internetmail_chain.py [file] [trace] - the whole way of the question "which mail servers has this address", on the PC.

Microsoft's own code runs: the function of synccontroller.dll that the accounts window calls over RPC (0x1b230) and
InternetMail.dll behind it, from its entry point on. What Windows does for them is played by arm_emu.py, as on a phone:
there is no "C:\Program Files", so SHGetKnownFolderPath answers "file not found"; the server ess.windowsphone.net is gone.
The answer is unpacked by AccountsRt.dll's own code (AutoConfigServerSettings::DeSerialize, 0x13a34), as in the window.

ask(data, address, folder=False) -> (result, settings or None, went to the server?)
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.dirname(HERE)]
import arm_emu  # noqa: E402

MS = os.path.join(HERE, '..', 'microsoft')
DISCOVER = 0x1B230
UNPACK = 0x13A34
PROGRAM_FILES = bytes.fromhex('b6635e90bfc14e49b29c65b732d3d21a')


def ask(data, mail, folder=False, trace=False):
    e, net = arm_emu.Emu(trace), []

    def known_folder(e, a):
        assert e.read(a[0], 16) == PROGRAM_FILES and a[1] == 0
        if not folder:
            e.put(a[3], 0)
            return arm_emu.E_FILE_NOT_FOUND                     # what Windows says of a folder that is not there
        e.put(a[3], e.text('C:\\Program Files'))

    def server(e, a):
        net.append(True)                                        # the thread that asks ess.windowsphone.net
        e.last_error = 0x490
        return 0
    e.on('SHGetKnownFolderPath', known_folder)
    e.on('FindFirstFileW', 0xFFFFFFFF)
    e.on('CreateThread', server)
    e.on('WaitForServerReady', 0)
    im = e.load('internetmail.dll', data)
    sc = e.load('synccontroller.dll', open(os.path.join(MS, 'synccontroller.dll'), 'rb').read())
    e.start(im)
    e.start(sc)
    size, blob = e.alloc(4), e.alloc(4)
    r = e.call(sc.base + DISCOVER, e.alloc(16, bytes(range(16))), e.text(mail), size, blob, 0)
    p, n = e.u32(blob), e.u32(size)
    if not p:
        return r, None, bool(net)
    d = e.read(p, n)
    e = arm_emu.Emu(trace)
    rt = e.load('accountsrt.dll', open(os.path.join(MS, 'AccountsRt.dll'), 'rb').read())
    this = e.alloc(0x40, bytes(0x40))
    u = e.call(rt.base + UNPACK, this, n, e.alloc(n, d))
    if u:
        return u, None, bool(net)
    f = struct.unpack('<11I', e.read(this, 0x2C))
    s = [e.read(f[k], 128).decode('utf-16le', 'replace').split('\0')[0] for k in (0, 2, 6)]
    assert d[0x2C:].decode('utf-16le').split('\0') == s + [''], s
    return r, {'domain': s[0], 'protocol': f[1], 'in': (s[1], f[3], f[4] & 255), 'out': (s[2], f[7], f[8] & 255), 'login for out': f[10] & 255,
               'user name': (f[5], f[9])}, bool(net)                  # protocol 1 is IMAP, user name 0 the whole address


if __name__ == '__main__':
    import make_internetmail as M
    old = open(M.SRC, 'rb').read()
    files = [('given', open(sys.argv[1], 'rb').read())] if len(sys.argv) > 1 else [("Microsoft's", old), ('patched', M.patch(old))]
    for n, d in files:
        for mail in ('someone@gmail.com', '@gmail.com', 'A.B@GMail.Com', 'someone@example.org'):
            for folder in (False, True):
                r, s, net = ask(d, mail, folder, 'trace' in sys.argv)
                print('%-12s %-22s Program Files %-4s %08x %s %s' % (n, mail, 'yes' if folder else 'no', r, 'asked the server' if net else '', s))
