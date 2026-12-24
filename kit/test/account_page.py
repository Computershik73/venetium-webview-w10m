r"""account_page.py - a Google account in the phone's Settings: our Wabapis.dll beside the phone's own code, on the PC.

    PYTHONIOENCODING=utf-8 python test/account_page.py [Wabapis.dll [its .map]] [-v]

The window for a Google account is AccountsControlUI.dll. It reads Google's answers with Windows.Web.dll's JSON code and ends
with 0x8000000B when "name" or "refresh_token" is not there. Ours (webview/webauth/accounts.h) takes three of the
window's imports. Here the three DLLs run in the emulator (arm_emu.py): the phone's functions are called as the window calls
them, once without ours and once with it. Google's answers are written here, no request is made. Takes a second.
The phone's two DLLs go into the folder microsoft; the map is made by build_dlls.sh, bin/Wabapis.map.
"""
import os
import re
import struct
import sys
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from arm_emu import A, Emu, Stop  # noqa: E402

STOCK = os.path.join(HERE, '..', 'microsoft')
BIN = os.path.join(HERE, '..', 'bin')
# AccountsControlUI.dll 10.0.15254.603, addresses in it
TOKENS, EMAIL, NAME, FORMAT = 0x84C90, 0x85150, 0x85294, 0x64124
JSON_OBJECT, JSON_VALUE = '2289f159-54de-45d8-abcc-22603fa066a0', '5f6b544a-2f53-48e1-91a3-f78b50a6345c'
FACTORY = '?GetActivationFactoryByPCWSTR@@YAJPAXAAVGuid@Platform@@PAPAX@Z'


class Raised(Exception):
    """an exception of the phone's code, by its HRESULT"""


def guid(s):
    return uuid.UUID(s).bytes_le


def strings(e):
    """HSTRINGs as the phone's combase.dll has them: flags, length, 0, 0, the text's address; flag 1: somebody else's text. A
    string of its own has the count of its owners at +20 and the text at +24. C++/WinRT, in ours, counts by itself."""
    def new(text):
        if not text:
            return 0
        t = text.encode('utf-16le') + b'\0\0'
        h = e.alloc(24 + len(t))
        e.mu.mem_write(h, struct.pack('<6I', 0, len(text), 0, 0, h + 24, 1) + t)
        return h

    def get(h):
        return '' if not h else e.read(e.u32(h + 16), 2 * e.u32(h + 4)).decode('utf-16le')

    def count(h, by):
        n = e.u32(h + 20)
        if n == 0:
            raise Stop('a string is used after its end: %r' % get(h))
        e.put(h + 20, n + by)

    def reference(e, a):
        if a[1]:
            e.mu.mem_write(a[2], struct.pack('<5I', 1, a[1], 0, 0, a[0]))
        e.put(a[3], a[2] if a[1] else 0)
        return 0

    def create(e, a):
        e.put(a[2], new(e.read(a[0], 2 * a[1]).decode('utf-16le')) if a[1] else 0)
        return 0

    def duplicate(e, a):
        h = a[0]
        if h and e.u32(h) & 1:
            h = new(get(h))
        elif h:
            count(h, 1)
        e.put(a[1], h)
        return 0

    def delete(e, a):
        if a[0] and not e.u32(a[0]) & 1:
            count(a[0], -1)
        return 0

    def buffer(e, a):
        if a[1]:
            e.put(a[1], e.u32(a[0] + 4) if a[0] else 0)
        return e.u32(a[0] + 16) if a[0] else nothing

    def preallocate(e, a):
        h = e.alloc(26 + 2 * a[0])
        e.mu.mem_write(h, struct.pack('<6I', 0, a[0], 0, 0, h + 24, 1))
        e.put(a[1], h + 24)
        e.put(a[2], h)
        return 0

    def compare(e, a):
        x, y = get(a[0]), get(a[1])
        e.put(a[2], (x > y) - (x < y))
        return 0

    def store(v):
        return lambda e, a: (e.put(a[1], v(a)), 0)[1]
    nothing = e.text('')
    e.hs, e.get = new, get
    for k, f in {'CreateStringReference': reference, 'CreateString': create, 'DuplicateString': duplicate, 'DeleteString': delete,
                 'GetStringRawBuffer': buffer, 'GetStringLen': lambda e, a: e.u32(a[0] + 4) if a[0] else 0,
                 'IsStringEmpty': lambda e, a: int(not a[0] or not e.u32(a[0] + 4)), 'CompareStringOrdinal': compare,
                 'PreallocateStringBuffer': preallocate, 'PromoteStringBuffer': store(lambda a: a[0]), 'DeleteStringBuffer': 0,
                 'ConcatString': lambda e, a: (e.put(a[2], new(get(a[0]) + get(a[1]))), 0)[1],
                 'StringHasEmbeddedNull': store(lambda a: 0)}.items():
        e.on('Windows' + k, f)


def windows(e):
    """what the three DLLs ask of Windows besides arm_emu.py's own list"""
    def on(names, f):
        for n in names.split():
            e.on(n, f)

    def raises(hr):
        def f(e, a):
            raise Raised('0x%08X' % (a[0] if hr is None else hr))
        return f
    for n, hr in {'OutOfBounds': 0x8000000B, 'Failure': 0x80004005, 'ChangedState': 0x8000000C, 'ObjectDisposed': 0x80000013,
                  'NotImplemented': 0x80004001, 'InvalidCast': 0x80004002, 'NullReference': 0x80004003, 'OperationCanceled': 0x80004004,
                  'InvalidArgument': 0x80070057, 'OutOfMemory': 0x8007000E, 'AccessDenied': 0x80070005,
                  'ClassNotRegistered': 0x80040154, 'WrongThread': 0x8001010E, 'Disconnected': 0x80010108}.items():
        e.on('?__abi_WinRTraise%sException@@YAXXZ' % n, raises(hr))
    e.on('?__abi_WinRTraiseCOMException@@YAXJ@Z', raises(None))
    on('_CxxThrowException', raises(0xE06D7363))

    def unwind(e, a):                                           # C++ exceptions of ours: the emulator has no unwinding
        raise Stop('a C++ exception from %s' % e.where(e.mu.reg_read(A.UC_ARM_REG_LR) & ~1))
    on('RaiseException', unwind)
    on('EncodePointer DecodePointer RtlNtStatusToDosError', lambda e, a: a[0])
    on('DisableThreadLibraryCalls RoOriginateError RoOriginateErrorW RoTransformError RoTransformErrorW _XcptFilter GetModuleHandleExW '
       'RtlFreeHeap _finite FlsFree TlsFree InitializeCriticalSectionAndSpinCount IsValidCodePage FreeEnvironmentStringsW GetStringTypeW', 1)
    on('??3@YAXPAX@Z _callnewh GetModuleHandleW __crtLCMapStringW RtlVirtualUnwind RtlCaptureContext InterlockedFlushSList '
       'InterlockedPushEntrySList IsProcessorFeaturePresent GetStdHandle GetFileType GetModuleFileNameA GetModuleFileNameW LCMapStringW '
       'LCMapStringEx HeapSize CloseThreadpoolWait SetThreadpoolWait WakeAllConditionVariable CreateThreadpoolWait oleaut32#201', 0)
    on('RegOpenKeyExW', 2)
    on('GetACP', 1252)
    on('GetOEMCP', 437)
    on('CoTaskMemAlloc ??2@YAPAXI@Z', lambda e, a: e.alloc(a[0]))
    on('realloc', lambda e, a: e.alloc(a[1]))
    on('RtlAllocateHeap', lambda e, a: e.alloc(a[2]))
    on('HeapReAlloc', lambda e, a: e.alloc(a[3], e.read(a[2], a[3])))
    on('memcpy_s memmove_s', lambda e, a: (e.mu.mem_write(a[0], e.read(a[2], a[3])) if a[3] else None, 0)[1])
    on('CoCreateFreeThreadedMarshaler', lambda e, a: (e.put(a[1], 0), 0x80004001)[1])
    on('oleaut32#200 RtlPcToFileHeader', lambda e, a: (e.put(a[1], 0), 1)[1])
    on('wcscmp StrCmpW', lambda e, a: (lambda x, y: (x > y) - (x < y))(e.wstr(a[0]), e.wstr(a[1])))

    def fill(n, data=b'', at=0):
        return lambda e, a: (e.mu.mem_write(a[at], data.ljust(n, b'\0')), 1)[1]
    on('QueryPerformanceCounter', fill(8, b'\x39\x30'))
    on('InitializeSListHead', fill(8))
    on('GetStartupInfoW', fill(68, b'\x44'))
    on('GetSystemInfo', fill(36))
    on('GetCPInfo', fill(20, b'\1', 1))
    on('GetLocalTime', fill(16, struct.pack('<8H', 2026, 12, 3, 23, 7, 40, 0, 1)))
    on('GetCommandLineA GetCommandLineW', e.text('x'))
    on('GetEnvironmentStringsW', e.text(''))

    def number(e, a):
        e.mu.reg_write(A.UC_ARM_REG_D0, struct.unpack('<Q', struct.pack('<d', float(e.wstr(a[0]))))[0])
        return 0
    on('_wtof', number)
    local = {}

    def alloc(e, a):
        local[len(local) + 1] = 0
        return len(local)
    on('FlsAlloc TlsAlloc', alloc)
    on('FlsGetValue TlsGetValue', lambda e, a: local.get(a[0], 0))
    on('FlsSetValue TlsSetValue', lambda e, a: (local.update({a[0]: a[1]}), 1)[1])

    def wide(e, a):
        t = e.read(a[2], a[3]).decode('latin1')
        if a[5]:
            e.mu.mem_write(a[4], t[:a[5]].encode('utf-16le'))
        return len(t)
    on('MultiByteToWideChar', wide)

    def utf8(e, a):
        whole = a[3] >= 0x80000000
        d = (e.wstr(a[2]) + '\0' if whole else e.read(a[2], 2 * a[3]).decode('utf-16le')).encode('utf-8')
        if a[5]:
            e.mu.mem_write(a[4], d[:a[5]])
        return len(d)
    on('WideCharToMultiByte', utf8)

    def message(e, a):                                          # FORMAT_MESSAGE_FROM_STRING with a va_list
        assert a[0] == 0x400
        args = e.u32(a[6])
        t = re.sub(r'%(\d)!(x|s)!', lambda m: (lambda v: '%x' % v if m[2] == 'x' else e.wstr(v))(e.u32(args + 4 * int(m[1]) - 4)), e.wstr(a[1]))
        if len(t) >= a[5]:
            return 0
        e.mu.mem_write(a[4], (t + '\0').encode('utf-16le'))
        return len(t)
    on('FormatMessageW', message)

    # our log, and the page protection
    def variable(e, a):
        if e.wstr(a[0]) != 'VW_WEBVIEW_TRACE_DIR':
            return 0
        e.mu.mem_write(a[1], 'C:\\log\0'.encode('utf-16le'))
        return 6
    on('GetEnvironmentVariableW', variable)
    on('CreateFile2', 0x777)
    e.lines, e.protected = [], []

    def write(e, a):
        assert a[0] == 0x777
        e.lines.append(e.read(a[1], a[2]).decode('utf-8'))
        e.put(a[3], a[2])
        return 1
    on('WriteFile', write)

    def protect(e, a):
        e.protected.append((a[0], a[1], a[2]))
        e.put(a[3], 2)
        return 1
    on('VirtualProtectFromApp', protect)


class Phone:
    def __init__(self, dll, table, ours=True, trace=False):
        e = self.e = Emu(trace=trace)
        strings(e)
        windows(e)
        load = lambda n, p: e.load(n, open(p, 'rb').read())  # noqa: E731
        self.web = load('Windows.Web.dll', os.path.join(STOCK, 'Windows.Web.dll'))
        self.page = load('AccountsControlUI.dll', os.path.join(STOCK, 'AccountsControlUI.dll'))
        self.ours = load('Wabapis.dll', dll)
        self.table = table
        self.thread_storage(dll)
        e.start(self.web)
        # the classes the two ask for by name; handlers cannot call into the emulator, so they are made beforehand
        self.made = {'Windows.Data.Json.JsonObject': (guid(JSON_OBJECT), self.statics('Windows.Data.Json.JsonObject', JSON_OBJECT)),
                     'Windows.Data.Json.JsonValue': (guid(JSON_VALUE), self.statics('Windows.Data.Json.JsonValue', JSON_VALUE))}
        e.on(FACTORY, lambda e, a: self.give(e.wstr(a[0]), a))
        e.on('RoGetActivationFactory', lambda e, a: self.give(e.get(a[0]), a))
        e.on('GetProcAddress', self.by_name)
        if ours:
            e.start(self.ours)
            log = next(n for n in table if n.startswith('?Log@?A0x'))
            e.call(self.at('?Watch@vw_accounts@@'), self.page.base, self.ours.base + table[log] | 1)

    def thread_storage(self, dll):
        """the thread's own data of our DLL: the static variables of functions look into it"""
        e, d = self.e, open(dll, 'rb').read()
        rva = struct.unpack_from('<I', d, struct.unpack_from('<I', d, 60)[0] + 24 + 96 + 8 * 9)[0]
        if rva:
            first, last, index = (e.u32(self.ours.base + rva + 4 * k) for k in range(3))
            block, blocks = e.alloc(last - first + 64, e.read(first, last - first)), e.alloc(64)
            e.put(blocks, block)
            e.put(index, 0)
            e.put(0x7FFD0000 + 0x2C, blocks)

    def statics(self, name, iid):
        e = self.e
        out = e.alloc(8)
        assert e.call(self.web.exports['DllGetActivationFactory'], e.hs(name), out) == 0, name
        f = e.u32(out)
        assert e.call(e.u32(e.u32(f)), f, e.alloc(16, guid(iid)), out + 4) == 0, name
        return e.u32(out + 4)

    def give(self, name, a):
        iid, p = self.made.get(name, (None, 0))
        if self.e.read(a[1], 16) != iid:
            raise Stop('asks for %s' % name)
        self.e.put(a[2], p)
        return 0

    def by_name(self, e, a):                                    # C++/WinRT asks combase.dll for its functions so
        t = b''
        while not t.endswith(b'\0'):
            t += e.read(a[1] + len(t), 1)
        n = t[:-1].decode()
        return e.slot(n) if n in e.handlers else 0

    def at(self, name):
        return self.ours.base + next(r for n, r in self.table.items() if n.startswith(name))

    # the window's own functions
    def tokens(self, text):
        e = self.e
        t = e.alloc(0x20)
        try:
            e.call(self.page.base + TOKENS, t, e.hs(text))
        except Raised as x:
            return 'error %s' % x
        return [e.get(e.u32(t)), e.get(e.u32(t + 4)), struct.unpack('<d', e.read(t + 8, 8))[0], e.get(e.u32(t + 16))]

    def field(self, rva, text):
        try:
            return self.e.get(self.e.call(self.page.base + rva, self.e.hs(text)))
        except Raised as x:
            return 'error %s' % x

    def shown(self, text, value):
        return self.e.get(self.e.call(self.page.base + FORMAT, self.e.hs(text), value))

    def step(self, name):
        """the window names a step: through its import, whoever has it now"""
        e = self.e
        f, out = e.u32(self.page.imports['WindowsCreateStringReference']), e.alloc(4)
        assert e.call(f, e.text(name), len(name), e.alloc(24), out) == 0 and e.get(e.u32(out)) == name

    # ours
    def ask(self, url):
        e = self.e
        s, out = e.alloc(24), e.alloc(24)                       # two std::wstring
        e.mu.mem_write(s, struct.pack('<6I', e.text(url), 0, 0, 0, len(url), max(len(url), 8)))
        e.call(self.at('?Ask@vw_accounts@@'), out, s)
        n, room = e.u32(out + 16), e.u32(out + 20)
        return e.read(out if room < 8 else e.u32(out), 2 * n).decode('utf-16le')

    def said(self):
        t, self.e.lines = ''.join(self.e.lines), []
        return [x[25:] for x in t.split('\r\n') if x]


def main():
    files = [a for a in sys.argv[1:] if a != '-v']
    dll = files[0] if files else os.path.join(BIN, 'Wabapis.dll')
    table = {}
    for x in open(files[1] if len(files) > 1 else os.path.join(BIN, 'Wabapis.map'), encoding='latin1'):
        a = x.split()
        if len(a) >= 3 and re.fullmatch('[0-9a-f]{4}:[0-9a-f]{8}', a[0]) and re.fullmatch('1[0-9a-f]{7}', a[2]):
            table[a[1]] = int(a[2], 16) - 0x10000000
    new = lambda ours=True: Phone(dll, table, ours, '-v' in sys.argv)  # noqa: E731
    bad = [0, 0]

    def check(what, got, want):
        bad[0] += 1
        bad[1] += got != want
        print('%-4s %-46s %s' % ('ok' if got == want else 'FAIL', what, str(got)[:150] if got == want else '%r, expected %r' % (got, want)))
    token = '{"access_token":"SECRET-A","expires_in":3599,%s"scope":"openid","token_type":"Bearer","id_token":"SECRET-I"}'
    user = '{"id":"SECRET-N","email":"user@example.com","verified_email":true,%s"picture":"https://example.com/p"}'
    all_four = ['SECRET-A', 'Bearer', 3599.0, 'SECRET-R']

    # the phone alone: a new one for each, an exception leaves it in the middle of a call
    check('phone: tokens', new(False).tokens(token % '"refresh_token":"SECRET-R",'), all_four)
    check('phone: tokens without refresh_token', new(False).tokens(token % ''), 'error 0x8000000B')
    check('phone: name', new(False).field(NAME, user % '"name":"User Name",'), 'User Name')
    check('phone: no name', new(False).field(NAME, user % ''), 'error 0x8000000B')

    p = new()
    check('three imports, each page opened and closed', [(a - p.page.base, n, how) for a, n, how in p.e.protected],
          [(p.page.imports[i] - p.page.base, 4, how) for i in (FACTORY, 'WindowsCreateStringReference', 'FormatMessageW') for how in (4, 2)])
    check('the log says so', p.said(), ['the account page is watched: answers 1, steps 1, errors 1'])
    check('ours: tokens', p.tokens(token % '"refresh_token":"SECRET-R",'), all_four)
    check('ours: name', p.field(NAME, user % '"name":"User Name",'), 'User Name')
    check('ours: e-mail', p.field(EMAIL, user % '"name":"User Name",'), 'user@example.com')
    log = p.said()
    check('  nothing about a name', [x for x in log if 'stands for it' in x], [])
    for what, name in ('no name', ''), ('an empty name', '"name":"",'), ('null for a name', '"name":null,'), ('a number for a name', '"name":5,'):
        check('ours: %s' % what, p.field(NAME, user % name), 'user@example.com')
        check('  and the e-mail', p.field(EMAIL, user % name), 'user@example.com')
    more = p.said()
    check('  said each time', len([x for x in more if 'stands for it' in x]), 8)
    check('ours: a refusal', p.tokens('{"error":"invalid_grant","error_description":"Bad Request"}'), 'error 0x8000000B')
    more += p.said()
    check('  its reason is in the log', more[-2:], ['  error: invalid_grant', '  error_description: Bad Request'])
    check('no value of an answer in the log', [x for x in log + more if re.search('SECRET|example|User Name|Bearer|3599', x)], [])
    p = new()
    check('ours: tokens without refresh_token', p.tokens(token % ''), 'error 0x8000000B')

    # steps and the error in the window
    p = new()
    p.said()
    text = 'Код ошибки: 0x%1!x!.'
    check('an error before any step', p.shown(text, 0x80070490), 'Код ошибки: 0x80070490.')
    for s in 'PostAsync', 'ReadGoogleResponse', 'DiscoverInternetMailServerConfigAsync', 'SomethingElseAsync', 'email':
        p.step(s)
    check('an error at a step', p.shown(text, 0x80070490), 'Код ошибки: 0x80070490. DiscoverInternetMailServerConfigAsync')
    long = 'x' * (0x400 - 15) + ' 0x%1!x!.'
    check('no room for the step: the text as it is', p.shown(long, 0x80070490) == long.replace('%1!x!', '80070490'), True)
    address = p.e.text('SECRET-A')
    check('another text of the window', p.shown('https://example.com/?access_token=%1!s!', address), 'https://example.com/?access_token=SECRET-A')
    check('  the log', p.said(), ['the account page shows an error: 0x80070490, at no step', 'the account page: PostAsync',
                                 'the account page: ReadGoogleResponse', 'the account page: DiscoverInternetMailServerConfigAsync']
          + 2 * ['the account page shows an error: 0x80070490, at DiscoverInternetMailServerConfigAsync'])

    # the address, as the window makes it from the phone's registry
    scope = '+'.join('https%3A%2F%2F' + s for s in ('www.googleapis.com%2Fauth%2Fuserinfo.email', 'mail.google.com', 'www.googleapis.com%2Fauth%2Fcarddav', 'www.googleapis.com%2Fauth%2Fcalendar'))
    profile = '+https%3A%2F%2Fwww.googleapis.com%2Fauth%2Fuserinfo.profile'
    made = lambda s, hint='', end='': ('https://accounts.google.com/o/oauth2/auth?client_id=X&response_type=code&scope=%s&redirect_uri=https%%3A%%2F%%2Flocalhost'  # noqa: E731
                                       '&access_type=offline&login_hint=%s%s' % (s, hint, end))
    for what, url, want in (('the address: name and consent', made(scope), made(scope + profile, end='&prompt=consent')),
                            ('  with the user\'s address', made(scope, 'a%40gmail.com'), made(scope + profile, 'a%40gmail.com', '&prompt=consent')),
                            ('  asked for already', made(scope + profile, end='&prompt=select_account'), made(scope + profile, end='&prompt=select_account')),
                            ('  no permission for the e-mail', made('openid'), made('openid', end='&prompt=consent')),
                            ('  not offline', made(scope).replace('offline', 'online'), made(scope + profile).replace('offline', 'online')),
                            ('  no query', 'https://accounts.google.com/o/oauth2/auth', 'https://accounts.google.com/o/oauth2/auth')):
        got = p.ask(url)
        check(what, 'as wanted' if got == want else got, 'as wanted')
    for url in made(scope).replace('accounts.google.com', 'example.com'), made(scope) + '#x', 'https://login.live.com/oauth20_authorize.srf?scope=userinfo.email&access_type=offline', 'about:blank', '':
        check('left alone: %s' % url[:32], p.ask(url) == url, True)
    print('%d checks, failed %d' % tuple(bad))
    return bad[1]


if __name__ == '__main__':
    sys.exit(main())
