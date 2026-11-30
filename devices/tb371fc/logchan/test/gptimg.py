#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Test helper for abmark, independent of its C code (zlib CRC32).

  gptimg.py build OUT PRIMARY BACKUP       sparse disk from saved GPT copies
  gptimg.py show IMG                       JSON: validity, boot_a/boot_b attrs
  gptimg.py set IMG NAME ATTR_HEX [WHICH]  set an entry's attributes, fix CRCs
  gptimg.py rename IMG OLD NEW [WHICH]     rename an entry, fix CRCs
  gptimg.py poke IMG WHICH WHAT            corrupt: 'hdr' or 'entries' byte


WHICH is both (default), primary or backup. Sector size 4096.
"""
import json
import struct
import sys
import zlib

SS = 4096


def crc(b):
    return zlib.crc32(b) & 0xffffffff


def geometry(f):
    f.seek(0, 2)
    last = f.tell() // SS - 1
    return last


def read_copy(f, lba):
    f.seek(lba * SS)
    sec = bytearray(f.read(SS))
    h = sec[:92]
    ok_sig = sec[:8] == b'EFI PART'
    my, alt = struct.unpack_from('<QQ', h, 24)
    el, n, es, ecrc = struct.unpack_from('<QIII', h, 72)
    hz = bytearray(h)
    hz[16:20] = b'\0' * 4
    f.seek(el * SS)
    ents = bytearray(f.read(n * es))
    return {
        'lba': lba, 'sec': sec, 'ents': ents, 'el': el, 'n': n, 'es': es,
        'hdr_ok': ok_sig and crc(bytes(hz)) == struct.unpack_from('<I', h, 16)[0],
        'ents_ok': crc(bytes(ents)) == ecrc, 'my': my, 'alt': alt,
    }


def write_copy(f, c):
    struct.pack_into('<I', c['sec'], 88, crc(bytes(c['ents'])))
    hz = bytearray(c['sec'][:92])
    hz[16:20] = b'\0' * 4
    struct.pack_into('<I', c['sec'], 16, crc(bytes(hz)))
    f.seek(c['el'] * SS)
    f.write(c['ents'])
    f.seek(c['lba'] * SS)
    f.write(c['sec'])


def entries(c):
    for i in range(c['n']):
        e = c['ents'][i * c['es']:(i + 1) * c['es']]
        if e[:16] == b'\0' * 16:
            continue
        name = e[56:128].decode('utf-16le').split('\0')[0]
        first, last, attr = struct.unpack_from('<QQQ', e, 32)
        yield i, name, first, last, attr


def copies(f, which):
    last = geometry(f)
    sel = {'both': (1, last), 'primary': (1,), 'backup': (last,)}[which]
    return [read_copy(f, lba) for lba in sel]


def decode(a):
    x = a >> 48
    return {'attr': hex(a), 'priority': x & 3, 'active': x >> 2 & 1, 'retry': x >> 3 & 7,
            'successful': x >> 6 & 1, 'unbootable': x >> 7 & 1}


def main(argv):
    cmd = argv[1]
    if cmd == 'build':
        out, prim, back = argv[2:5]
        p = open(prim, 'rb').read()
        b = open(back, 'rb').read()
        alt = struct.unpack_from('<Q', p, SS + 32)[0]
        with open(out, 'wb') as f:
            f.truncate((alt + 1) * SS)
            f.write(p)
            f.seek((alt + 1) * SS - len(b))
            f.write(b)
        return 0
    img = argv[2]
    if cmd == 'show':
        with open(img, 'rb') as f:
            last = geometry(f)
            out = {}
            for c in copies(f, 'both'):
                key = 'primary' if c['lba'] == 1 else 'backup'
                out[key] = {'hdr_ok': c['hdr_ok'], 'ents_ok': c['ents_ok']}
                for i, name, first, lst, attr in entries(c):
                    if name in ('boot_a', 'boot_b'):
                        out[key][name] = dict(decode(attr), index=i,
                                              start512=first * SS // 512,
                                              size512=(lst - first + 1) * SS // 512)
            out['last_lba'] = last
        print(json.dumps(out, sort_keys=True))
        return 0
    with open(img, 'r+b') as f:
        if cmd in ('set', 'rename'):
            which = argv[5] if len(argv) > 5 else 'both'
            for c in copies(f, which):
                for i, name, *_ in entries(c):
                    if name != argv[3]:
                        continue
                    off = i * c['es']
                    if cmd == 'set':
                        struct.pack_into('<Q', c['ents'], off + 48, int(argv[4], 16))
                    else:
                        c['ents'][off + 56:off + 128] = argv[4].encode('utf-16le').ljust(72, b'\0')
                write_copy(f, c)
        elif cmd == 'poke':
            c = copies(f, argv[3])[0]
            what = argv[4]
            off = c['lba'] * SS + 40 if what == 'hdr' else c['el'] * SS + 5 * c['es'] + 60
            f.seek(off)
            v = f.read(1)[0]
            f.seek(off)
            f.write(bytes([v ^ 0x01]))
        else:
            print('unknown command', cmd, file=sys.stderr)
            return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
