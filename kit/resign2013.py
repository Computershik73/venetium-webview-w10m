"""resign2013.py - replace the signer of an Authenticode signature (PE file) or of a catalog (.cat) with another
certificate, keeping the signed content and the signed attributes byte for byte.

Why: a phone whose clock has been reset to 2018 refuses certificates that begin later. The Windows Phone OEM Test 2013
ones (2013-04-10..2018-04-10) are valid then, and expired certificates are accepted. signtool refuses to sign with an
expired certificate, so the PKCS#7 is built here.

  python -E -P resign2013.py --pfx OEM_Test_Cert_2013.pfx --chain OEM_Intermediate_Cert.cer IN OUT [IN OUT ...]
  python -E -P resign2013.py --verify FILE ...        (structure + digests + RSA signature of the first signer)

Nothing is installed anywhere: the key is read from the pfx in memory.
"""
import argparse
import hashlib
import struct
import sys
import warnings

from cryptography import x509
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import padding
from cryptography.hazmat.primitives.serialization import Encoding, pkcs12

warnings.filterwarnings('ignore', message='Parsed a serial number')

OID_SIGNED_DATA = '1.2.840.113549.1.7.2'
OID_MESSAGE_DIGEST = '1.2.840.113549.1.9.4'
OID_RSA = '1.2.840.113549.1.1.1'
HASHES = {'1.3.14.3.2.26': hashes.SHA1, '2.16.840.1.101.3.4.2.1': hashes.SHA256,
          '2.16.840.1.101.3.4.2.2': hashes.SHA384, '2.16.840.1.101.3.4.2.3': hashes.SHA512}
HASHLIB = {'1.3.14.3.2.26': 'sha1', '2.16.840.1.101.3.4.2.1': 'sha256', '2.16.840.1.101.3.4.2.2': 'sha384',
           '2.16.840.1.101.3.4.2.3': 'sha512'}


# ----------------------------------------------------------------------------- DER
class Tlv:
    def __init__(self, buf, pos):
        self.buf, self.pos = buf, pos
        self.tag = buf[pos]
        ln = buf[pos + 1]
        hl = 2
        if ln & 0x80:
            n = ln & 0x7F
            ln = int.from_bytes(buf[pos + 2:pos + 2 + n], 'big')
            hl = 2 + n
        self.hl, self.len = hl, ln
        self.end = pos + hl + ln

    @property
    def raw(self):
        return self.buf[self.pos:self.end]

    @property
    def value(self):
        return self.buf[self.pos + self.hl:self.end]

    def children(self):
        out, p = [], self.pos + self.hl
        while p < self.end:
            t = Tlv(self.buf, p)
            out.append(t)
            p = t.end
        return out


def enc_len(n):
    if n < 0x80:
        return bytes([n])
    b = n.to_bytes((n.bit_length() + 7) // 8, 'big')
    return bytes([0x80 | len(b)]) + b


def tlv(tag, value):
    return bytes([tag]) + enc_len(len(value)) + value


def enc_int(n):
    b = n.to_bytes(max(1, (n.bit_length() + 8) // 8), 'big', signed=False)
    if b[0] & 0x80:
        b = b'\0' + b
    while len(b) > 1 and b[0] == 0 and not (b[1] & 0x80):
        b = b[1:]
    return tlv(0x02, b)


def oid_str(t):
    v = t.value
    first = v[0]
    parts, n = [first // 40, first % 40], 0
    for c in v[1:]:
        n = (n << 7) | (c & 0x7F)
        if not c & 0x80:
            parts.append(n)
            n = 0
    return '.'.join(map(str, parts))


def enc_oid(s):
    p = [int(x) for x in s.split('.')]
    out = bytearray([p[0] * 40 + p[1]])
    for n in p[2:]:
        chunk = [n & 0x7F]
        n >>= 7
        while n:
            chunk.append(0x80 | (n & 0x7F))
            n >>= 7
        out += bytes(reversed(chunk))
    return tlv(0x06, bytes(out))


# ----------------------------------------------------------------------------- PE
def pe_layout(data):
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe:pe + 4] != b'PE\0\0':
        raise ValueError('not a PE file')
    opt = pe + 24
    magic = struct.unpack_from('<H', data, opt)[0]
    csum = opt + 64
    dd = opt + (96 if magic == 0x10B else 112)
    sec_entry = dd + 4 * 8
    off, size = struct.unpack_from('<II', data, sec_entry)
    return csum, sec_entry, off, size


def authenticode_digest(data, algo):
    csum, sec_entry, off, size = pe_layout(data)
    h = hashlib.new(algo)
    h.update(data[:csum])
    h.update(data[csum + 4:sec_entry])
    h.update(data[sec_entry + 8:off if size else len(data)])
    return h.digest()


def pe_checksum(data, csum_off):
    s = 0
    n = len(data)
    padded = data + (b'\0' if n % 2 else b'')
    for i in range(0, len(padded), 2):
        if i == csum_off or i == csum_off + 2:
            continue
        s += padded[i] | (padded[i + 1] << 8)
        s = (s & 0xFFFF) + (s >> 16)
    s = (s & 0xFFFF) + (s >> 16)
    return (s + n) & 0xFFFFFFFF


def extract_pkcs7(data):
    """(pkcs7 bytes, kind) for a PE (first WIN_CERTIFICATE) or a catalog (whole file)."""
    if data[:2] == b'MZ':
        _, _, off, size = pe_layout(data)
        if not size:
            raise ValueError('PE file has no embedded signature')
        length, rev, ctype = struct.unpack_from('<IHH', data, off)
        if ctype != 2:
            raise ValueError('WIN_CERTIFICATE type %d is not PKCS#7' % ctype)
        p7 = data[off + 8:off + length]
        return p7[:Tlv(p7, 0).end], 'pe'
    return data[:Tlv(data, 0).end], 'cat'


def parse_signed(p7):
    ci = Tlv(p7, 0)
    oid, body = ci.children()[:2]
    if oid_str(oid) != OID_SIGNED_DATA:
        raise ValueError('not PKCS#7 signedData')
    sd = body.children()[0]
    kids = sd.children()
    version, digest_algs, content_info = kids[0], kids[1], kids[2]
    rest = kids[3:]
    certs = [k for k in rest if k.tag == 0xA0]
    signer_infos = rest[-1]
    signers = signer_infos.children()
    return {'digest_algs': digest_algs, 'content_info': content_info, 'certs': certs[0] if certs else None, 'signers': signers}


def content_octets(content_info):
    """PKCS#7: the message digest covers the contents octets of the inner content (no tag, no length)."""
    kids = content_info.children()
    inner = kids[1].children()[0]          # [0] EXPLICIT -> the content itself
    return inner.value, oid_str(kids[0]), inner


def signer_parts(si):
    k = si.children()
    parts = {'version': k[0], 'sid': k[1], 'digest_alg': k[2]}
    i = 3
    if k[i].tag == 0xA0:
        parts['auth'] = k[i]
        i += 1
    parts['enc_alg'], parts['sig'] = k[i], k[i + 1]
    return parts


def auth_digest(auth):
    for attr in auth.children():
        a = attr.children()
        if oid_str(a[0]) == OID_MESSAGE_DIGEST:
            return a[1].children()[0].value
    return None


def check(data, label=''):
    """Old/new signature sanity: message digest matches the content, and for a PE the content's digest matches the file."""
    p7, kind = extract_pkcs7(data)
    s = parse_signed(p7)
    octets, ctype, inner = content_octets(s['content_info'])
    sp = signer_parts(s['signers'][0])
    dalg = oid_str(sp['digest_alg'].children()[0])
    md = auth_digest(sp['auth'])
    ok_md = md == hashlib.new(HASHLIB[dalg], octets).digest()
    ok_pe = None
    if kind == 'pe':
        # SpcIndirectDataContent ::= SEQUENCE { data, DigestInfo SEQUENCE { alg, OCTET STRING digest } }
        di = inner.children()[1].children()
        palg = oid_str(di[0].children()[0])
        ok_pe = di[1].value == authenticode_digest(data, HASHLIB[palg])
    return {'kind': kind, 'content_type': ctype, 'digest_alg': dalg, 'message_digest_ok': ok_md, 'pe_digest_ok': ok_pe,
            'parsed': s, 'signer': sp, 'p7': p7}


def issuer_and_serial(cert_der):
    """Issuer Name and serial INTEGER exactly as encoded in the certificate (no re-encoding)."""
    tbs = Tlv(cert_der, 0).children()[0]
    k = tbs.children()
    i = 1 if k[0].tag == 0xA0 else 0
    return k[i + 2].raw + k[i].raw         # issuer, serialNumber


def build(old, key, leaf, chain):
    s, sp = old['parsed'], old['signer']
    dalg = old['digest_alg']
    auth = sp['auth'].raw
    to_sign = b'\x31' + auth[1:]                # signature covers the attributes as a SET OF
    sig = key.sign(to_sign, padding.PKCS1v15(), HASHES[dalg]())
    sid = tlv(0x30, issuer_and_serial(leaf.public_bytes(Encoding.DER)))
    signer = tlv(0x30, enc_int(1) + sid + sp['digest_alg'].raw + auth + tlv(0x30, enc_oid(OID_RSA) + b'\x05\x00') + tlv(0x04, sig))
    certs = b''.join(c.public_bytes(Encoding.DER) for c in [leaf] + chain)
    sd = tlv(0x30, enc_int(1) + s['digest_algs'].raw + s['content_info'].raw + tlv(0xA0, certs) + tlv(0x31, signer))
    return tlv(0x30, enc_oid(OID_SIGNED_DATA) + tlv(0xA0, sd))


def embed(data, p7):
    csum, sec_entry, off, size = pe_layout(data)
    if off + size != len(data):
        raise ValueError('certificate table is not at the end of the file')
    blob = p7 + b'\0' * ((8 - len(p7) % 8) % 8)
    wc = struct.pack('<IHH', 8 + len(blob), 0x0200, 2) + blob
    out = bytearray(data[:off] + wc)
    struct.pack_into('<II', out, sec_entry, off, len(wc))
    struct.pack_into('<I', out, csum, 0)
    struct.pack_into('<I', out, csum, pe_checksum(bytes(out), csum))
    return bytes(out)


def verify_rsa(data):
    r = check(data)
    s, sp = r['parsed'], r['signer']
    certs = [x509.load_der_x509_certificate(c.raw) for c in s['certs'].children()] if s['certs'] else []
    serial = Tlv(sp['sid'].raw, 0).children()[1]
    sn = int.from_bytes(serial.value, 'big')
    leaf = next((c for c in certs if c.serial_number == sn), None)
    if leaf is None:
        return r, None, 'signer certificate not in the signature'
    auth = sp['auth'].raw
    try:
        leaf.public_key().verify(sp['sig'].value, b'\x31' + auth[1:], padding.PKCS1v15(), HASHES[r['digest_alg']]())
        return r, leaf, 'RSA ok'
    except Exception as e:
        return r, leaf, 'RSA FAILED: %s' % e


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pfx')
    ap.add_argument('--password', default=None)
    ap.add_argument('--chain', action='append', default=[], help='extra certificate (DER .cer) to include, e.g. the intermediate')
    ap.add_argument('--verify', action='store_true')
    ap.add_argument('files', nargs='+')
    a = ap.parse_args()
    if a.verify:
        bad = 0
        for f in a.files:
            r, leaf, msg = verify_rsa(open(f, 'rb').read())
            good = r['message_digest_ok'] and r['pe_digest_ok'] in (True, None) and msg == 'RSA ok'
            bad += not good
            print('%-4s %s  %s md=%s pe=%s %s  signer=%s' % ('ok' if good else 'BAD', f, r['kind'], r['message_digest_ok'], r['pe_digest_ok'], msg,
                                                       leaf.subject.rfc4514_string()[:70] if leaf else '-'))
        sys.exit(1 if bad else 0)
    if len(a.files) % 2:
        sys.exit('give IN OUT pairs')
    key, leaf, extra = pkcs12.load_key_and_certificates(open(a.pfx, 'rb').read(), a.password.encode() if a.password else None)
    chain = [x509.load_der_x509_certificate(open(c, 'rb').read()) for c in a.chain]
    for src, dst in zip(a.files[::2], a.files[1::2]):
        data = open(src, 'rb').read()
        old = check(data)
        if not old['message_digest_ok'] or old['pe_digest_ok'] is False:
            sys.exit('%s: the existing signature does not match the file (md=%s pe=%s); refusing' % (src, old['message_digest_ok'], old['pe_digest_ok']))
        p7 = build(old, key, leaf, chain)
        new = embed(data, p7) if old['kind'] == 'pe' else p7 + data[len(old['p7']):]
        r, _leaf, msg = verify_rsa(new)
        if not (r['message_digest_ok'] and r['pe_digest_ok'] in (True, None) and msg == 'RSA ok'):
            sys.exit('%s: the new signature does not verify (%s)' % (src, msg))
        if old['kind'] == 'pe' and authenticode_digest(new, 'sha256') != authenticode_digest(data, 'sha256'):
            sys.exit('%s: Authenticode digest changed' % src)
        open(dst, 'wb').write(new)
        print('signed %s -> %s (%s, %s, %d -> %d bytes)' % (src, dst, old['kind'], old['content_type'], len(data), len(new)))


if __name__ == '__main__':
    main()
