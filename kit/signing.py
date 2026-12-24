"""signing.py - puts an embedded signature on a PE file with the certificate "OEM Test 2013" that comes with the WDK.

    key, leaf, chain = load()
    data = sign(data, 'EdgeManager.dll', key, leaf, chain)

The files the kit writes are signed with it. The certificate and its key are Microsoft's public test ones, in
"Windows Kits\\10\\Tools\\certificates" (OEM_Test_Cert_2013.pfx, OEM_Intermediate_Cert.pfx); they are not in this repository.
signtool refuses to sign with a certificate that has run out, so it signs with a throwaway one made here on the spot, and
resign2013.py puts the real signer in its place. The result is the same bytes every time.

WINDOWS_KITS: where Windows Kits 10 is, when it is not in its usual place. Needs the Python package cryptography.
"""
import datetime
import glob
import os
import struct
import subprocess
import tempfile

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.hazmat.primitives.serialization import pkcs12
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

import resign2013

KITS = os.environ.get('WINDOWS_KITS', r'C:\Program Files (x86)\Windows Kits\10')
CERTS = os.path.join(KITS, 'Tools', 'certificates')


def signtool():
    found = glob.glob(os.path.join(KITS, 'bin', '10.*', 'x64', 'signtool.exe'))
    if not found:
        raise SystemExit('no signtool.exe under %s: install the Windows SDK or set WINDOWS_KITS' % KITS)
    return max(found, key=lambda p: [int(x) for x in p.split(os.sep)[-3].split('.')])


def load():
    """the key, the certificate and the one above it"""
    def pfx(name):
        return pkcs12.load_key_and_certificates(open(os.path.join(CERTS, name), 'rb').read(), None)
    key, leaf, _ = pfx('OEM_Test_Cert_2013.pfx')
    return key, leaf, [pfx('OEM_Intermediate_Cert.pfx')[1]]


def throwaway(path):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, 'throwaway (replaced by OEM Test 2013)')])
    now = datetime.datetime(2017, 6, 1)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now).not_valid_after(now + datetime.timedelta(days=3650))
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING]), critical=False)
            .sign(key, hashes.SHA256()))
    with open(path, 'wb') as f:
        f.write(pkcs12.serialize_key_and_certificates(b'throwaway', key, cert, None, serialization.NoEncryption()))


def sign(data, name, key, leaf, chain):
    d = bytearray(data)
    field = resign2013.pe_layout(data)[0]
    struct.pack_into('<I', d, field, 0)
    struct.pack_into('<I', d, field, resign2013.pe_checksum(bytes(d), field))
    with tempfile.TemporaryDirectory() as tmp:
        pfx, file = os.path.join(tmp, 'throwaway.pfx'), os.path.join(tmp, name)
        throwaway(pfx)
        with open(file, 'wb') as f:
            f.write(d)
        r = subprocess.run([signtool(), 'sign', '/f', pfx, '/fd', 'sha256', file], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit('signtool: %s %s' % (r.stdout, r.stderr))
        with open(file, 'rb') as f:
            signed = f.read()
    old = resign2013.check(signed)
    out = resign2013.embed(signed, resign2013.build(old, key, leaf, chain))
    r, _leaf, said = resign2013.verify_rsa(out)
    if not (r['message_digest_ok'] and r['pe_digest_ok'] and said == 'RSA ok'):
        raise SystemExit('%s: the signature does not verify: %s' % (name, said))
    return out
