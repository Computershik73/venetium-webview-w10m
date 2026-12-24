r"""make_kit.py - puts the kit together: what a user unpacks on a PC and starts with install.cmd.

    bash build_dlls.sh                              bin\ gets the three DLLs
    python make_kit.py --engine FOLDER [--out FOLDER] [--zip]

--engine   the engine: the folder Venetium of a ready kit (files\phone\Venetium), or the same files from a build of
           venetium-w10m with the WebView functions of engine/venetium_w10m/capi/venetium_w10m_capi.h. All of it goes in but
           VenetiumWebApps.dll, which is built here.
--out      where to make the kit (default: out\Venetium-W10M-15254.603). A second folder, with "-update" after its name, is
           the same kit without the engine: under 1 MB, for phones that have an earlier version with the same engine.
--zip      also the two archives

The kit is for Windows 10 Mobile 10.0.15254.603 (ARM32) with WPInternals' Root Access; setup.ps1 writes it to a phone in Mass
Storage mode. EdgeManager.dll and Wabapis.dll take the place of Microsoft's in Windows\System32, which stay beside them as
EdgeManagerMs.dll and WabapisMs.dll. WWAHost.exe loads VenetiumWebApps.dll by the registry value WWAInject. Mail's HxComm.dll
and Windows' InternetMail.dll are changed in place by the byte differences in patches\. No Microsoft file goes into the kit.
"""
import argparse
import hashlib
import json
import os
import shutil
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import signing  # noqa: E402

VERSION = 7
NAME = 'Venetium-W10M-15254.603'
BUILD = '10.0.15254.603'
TI = 'S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464'                 # TrustedInstaller
# Microsoft's files of 15254.603: what the installer expects to find on the phone
PAIRS = [('EdgeManager.dll', 'EdgeManagerMs.dll', 'd31dcaa641967ccf583e4a4c504c036f58810ee2b7a3e08f2eca14f8188fcd2f'),
         ('Wabapis.dll', 'WabapisMs.dll', '473ea426b3a32e6e28edd06ee365f0797cfd8ef1bb0a1311884ae3e0a82d35fa')]
SYSTEM = {'Windows.UI.Xaml.dll': '79d0511bb6fd4b734bd5b68c3dbfe7ea01eb89a8ac9b6cda8dfc25d3ad1398fb',
          'Windows.UI.dll': '1e252a5907aa8eb816956a153afc28e540282e2340d215acec44c9b0e35891ea'}
# WWAHost.exe names a DLL of ours by this value, loads it (LoadLibraryEx, any failure ends the app) and calls its
# CreateHostModule before the app's window; looked up in the WWAHost.exe with this hash
HOOK = {'file': 'Venetium\\VenetiumWebApps.dll', 'key': 'Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\wwahost.exe',
        'value': 'WWAInject', 'data': 'C:\\Windows\\System32\\Venetium\\VenetiumWebApps.dll', 'host': 'WWAHost.exe',
        'host_sha256': '2942b2f5689b6b45513b401d1eb7356233e667b6897249ad40949a7ca7e25998'}
# ci.dll before and after WPInternals' Root Access (its PatchDefinitions.xml, SecureBootHack-MainOS, 10.0.15254.603)
CI = {'original_sha1': '2a6790613c64fbc5a1fe876dc35f272652e0228f', 'wpinternals_sha1': '7f28e5b37eaba758d56865d334d0420d1c33a228'}
UPDATE = (('README_RU.txt', 'Версия %d' % VERSION, """. ЭТО АРХИВ ОБНОВЛЕНИЯ
Он для телефона, на котором уже стоит этот набор, любой версии от 1 до %d. Движка здесь нет, поэтому архив маленький.
Если набора на телефоне нет, возьмите полный архив: этот скажет об этом и ничего не изменит.""" % (VERSION - 1)),
          ('README_EN.txt', 'Version %d' % VERSION, """. THIS IS THE UPDATE ARCHIVE
It is for a phone that already has this kit, any version from 1 to %d. The engine is not in it, so it is small.
If the phone does not have the kit, take the full archive: this one says so and changes nothing.""" % (VERSION - 1)))


def sha(p):
    with open(p, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


def manifest(folder, man):
    with open(os.path.join(folder, 'files', 'manifest.json'), 'w', encoding='utf-8', newline='\r\n') as f:
        json.dump(man, f, indent=1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--engine', required=True)
    ap.add_argument('--out', default=os.path.join(HERE, 'out', NAME))
    ap.add_argument('--zip', action='store_true')
    a = ap.parse_args()
    out, small = os.path.abspath(a.out), os.path.abspath(a.out) + '-update'
    if not os.path.isfile(os.path.join(a.engine, 'venetium_engine.dll')):
        sys.exit('no venetium_engine.dll in %s' % a.engine)
    for d in (out, small):
        if os.path.isdir(d):
            sys.exit('%s is there already: remove it or give another --out' % d)
    phone = os.path.join(out, 'files', 'phone')
    os.makedirs(os.path.join(phone, 'Venetium'))
    keys = signing.load()

    def ours(name, rel):
        with open(os.path.join(HERE, 'bin', name), 'rb') as f:
            data = signing.sign(f.read(), name, *keys)
        with open(os.path.join(phone, rel), 'wb') as f:
            f.write(data)
        return {'sha256': hashlib.sha256(data).hexdigest(), 'size': len(data)}
    pairs = []
    for name, copy, ms in PAIRS:
        o = ours(name, name)
        pairs.append({'name': name, 'copy': copy, 'ms_sha256': ms, 'new_sha256': o['sha256'], 'size': o['size']})
    files, dirs = [], ['Venetium']
    for d, ds, ns in os.walk(a.engine):
        ds.sort()
        at = os.path.normpath(os.path.join('Venetium', os.path.relpath(d, a.engine)))
        if at != 'Venetium':
            dirs.append(at)
            os.makedirs(os.path.join(phone, at))
        for n in sorted(ns):
            rel = os.path.join(at, n)
            if rel.lower() != HOOK['file'].lower():
                shutil.copyfile(os.path.join(d, n), os.path.join(phone, rel))
                files.append({'path': rel, 'sha256': sha(os.path.join(phone, rel)), 'size': os.path.getsize(os.path.join(phone, rel))})
    engine = {os.path.normcase(os.path.join(phone, f['path'])) for f in files}
    files.append(dict({'path': HOOK['file']}, **ours('VenetiumWebApps.dll', HOOK['file'])))
    apps = []
    os.makedirs(os.path.join(out, 'files', 'apps'))
    for i in ('mail', 'gmail'):
        rel = os.path.join('apps', i + '.json')
        shutil.copyfile(os.path.join(HERE, 'patches', i + '.json'), os.path.join(out, 'files', rel))
        apps.append({'id': i, 'file': rel, 'sha256': sha(os.path.join(out, 'files', rel))})
    man = {'kit': 'webview-stock', 'version': VERSION, 'build': BUILD, 'margin': 60 << 20, 'pairs': pairs, 'dirs': dirs,
           'system': [{'name': n, 'sha256': h} for n, h in SYSTEM.items()], 'ci': CI, 'hook': HOOK, 'apps': apps, 'files': files,
           'sddl': f'O:{TI}G:{TI}D:PAI(A;;0x1200a9;;;SY)(A;;0x1200a9;;;BA)(A;;0x1200a9;;;BU)(A;;FA;;;{TI})(A;;0x1200a9;;;AC)(A;;0x1200a9;;;S-1-15-2-2)'}
    manifest(out, man)
    for n in ('setup.ps1', 'collect_logs.ps1'):
        shutil.copyfile(os.path.join(HERE, n), os.path.join(out, 'files', n))
    shutil.copyfile(os.path.join(HERE, '..', 'LICENSE'), os.path.join(out, 'LICENSE.txt'))
    # whatever git did to the line ends: cmd.exe and Notepad want both characters
    for n in ('install.cmd', 'uninstall.cmd', 'collect_logs.cmd', 'README_RU.txt', 'README_EN.txt'):
        with open(os.path.join(HERE, n), encoding='utf-8-sig') as f:
            text = f.read()
        with open(os.path.join(out, n), 'w', encoding='utf-8-sig' if n.endswith('.txt') else 'utf-8', newline='\r\n') as f:
            f.write(text)
    # the small archive: the engine is left out, setup.ps1 looks for it on the phone
    for d, _s, names in os.walk(out):
        for n in names:
            p = os.path.join(d, n)
            if os.path.normcase(p) not in engine:
                to = os.path.join(small, os.path.relpath(p, out))
                os.makedirs(os.path.dirname(to), exist_ok=True)
                shutil.copyfile(p, to)
    manifest(small, dict(man, update=True))
    for n, line, more in UPDATE:
        with open(os.path.join(small, n), encoding='utf-8-sig') as f:
            text = f.read()
        assert text.count(line + '\n') == 1, n
        with open(os.path.join(small, n), 'w', encoding='utf-8-sig', newline='\r\n') as f:
            f.write(text.replace(line + '\n', line + more + '\n'))
    print(out, len(files), 'files for the phone,', sum(f['size'] for f in files) >> 20, 'MB', [(p['name'], p['new_sha256'][:16]) for p in pairs])
    if a.zip:
        for folder, end in (out, ''), (small, '-update'):
            z = os.path.join(os.path.dirname(out), '%s-v%d%s.zip' % (NAME, VERSION, end))
            with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as f:
                for d, _s, names in os.walk(folder):
                    for n in sorted(names):
                        p = os.path.join(d, n)
                        f.write(p, os.path.relpath(p, os.path.dirname(out)))
            print(z, os.path.getsize(z), sha(z))


if __name__ == '__main__':
    main()
