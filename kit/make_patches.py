r"""make_patches.py - patches\mail.json and patches\gmail.json: the changed files as byte differences, both ways, so that the
kit carries no file of Microsoft's.

    python make_patches.py [mail | gmail]

  mail    HxComm.dll of Mail 16006.11001.20116.0 (ARM32), changed by mail\patch_hxcomm.py
  gmail   InternetMail.dll of Windows 10 Mobile 10.0.15254.603, changed by make_internetmail.py

Both changed files are signed (signing.py). Microsoft's files are not in this repository: take them from a phone and put them
into the folder microsoft, as HxComm.dll and InternetMail.dll; their SHA-256 are checked. The two .json files here were made
in this way, so the script is only needed after a change to one of the patches.

A patch: src_sha256, src_size, dst_sha256, dst_size, edits [[offset, base64], ...]; the file is cut or extended to dst_size
first. `undo` leads back. `also`: the hash of the same file without the signature, left alone by the installer. `old`: files
that earlier versions of the kit wrote, each with its way back; the installer replaces them. It is taken from the .json that
is there.
"""
import base64
import hashlib
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MS = os.path.join(HERE, 'microsoft')
sys.path[:0] = [HERE, os.path.join(HERE, 'mail')]
import make_internetmail  # noqa: E402
import patch_hxcomm  # noqa: E402
import signing  # noqa: E402

WHAT = {
    'mail': {'title_ru': 'Почта: вход в Google', 'title_en': 'Mail: Google accounts',
             'package': 'microsoft.windowscommunicationsapps_16006.11001.20116.0_arm__8wekyb3d8bbwe', 'name': 'HxComm.dll'},
    'gmail': {'title_ru': 'Учётные записи Google в параметрах телефона', 'title_en': "Google accounts in the phone's Settings",
              'system': True, 'name': 'InternetMail.dll'},
}


def sha(b):
    return hashlib.sha256(b).hexdigest()


def edits(a, b, gap=8):
    n, runs, step = min(len(a), len(b)), [], 4096
    for o in range(0, n, step):
        if a[o:o + step] == b[o:o + step]:
            continue
        for i in range(o, min(o + step, n)):
            if a[i] != b[i]:
                if runs and i - runs[-1][1] <= gap:
                    runs[-1][1] = i + 1
                else:
                    runs.append([i, i + 1])
    if len(b) > n:
        if runs and runs[-1][1] == n:
            runs[-1][1] = len(b)
        else:
            runs.append([n, len(b)])
    return [[s, base64.b64encode(b[s:e]).decode()] for s, e in runs]


def apply(a, p):
    d = bytearray(a[:p['dst_size']].ljust(p['dst_size'], b'\0'))
    for o, t in p['edits']:
        t = base64.b64decode(t)
        d[o:o + len(t)] = t
    return bytes(d)


def one(a, b):
    p = {'src_sha256': sha(a), 'src_size': len(a), 'dst_sha256': sha(b), 'dst_size': len(b), 'edits': edits(a, b)}
    assert apply(a, p) == b
    return p


def make(which):
    name = WHAT[which]['name']
    with open(os.path.join(MS, name), 'rb') as f:
        a = f.read()
    raw = patch_hxcomm.patch(a) if which == 'mail' else make_internetmail.patch(a)
    b = signing.sign(raw, name, *signing.load())
    if which == 'gmail':
        make_internetmail.test(b)
    p = dict({'id': which}, **WHAT[which])
    p.update({'also': [sha(raw)], 'do': one(a, b), 'undo': one(b, a)})
    file = os.path.join(HERE, 'patches', which + '.json')
    if os.path.isfile(file):
        with open(file, encoding='utf-8') as f:
            old = json.load(f)
        # what the last .json wrote is an earlier version now, if it differs
        earlier = old.get('old', []) + ([old['undo']] if old['do']['dst_sha256'] != p['do']['dst_sha256'] else [])
        if earlier:
            p['old'] = earlier
    with open(file, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(p, f, indent=1, ensure_ascii=False)
    for w in ('do', 'undo'):
        e = p[w]['edits']
        print(which, w, p[w]['dst_sha256'][:16], p[w]['dst_size'], len(e), 'places', sum(len(base64.b64decode(t)) for _, t in e), 'bytes')


if __name__ == '__main__':
    for which in sys.argv[1:] or WHAT:
        make(which)
