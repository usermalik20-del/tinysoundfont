#!/usr/bin/env python3
"""Build the multi-bank SoundFont test fixture.

Florestan-subset is bank-0-only, so it cannot prove bank selection. To exercise
GS-style bank resolution without hand-building a fragile from-scratch RIFF, we
copy the known-good florestan-subset.sf2 and re-target two existing presets:

    phdr[1]   "Music Box"  (preset 10,  bank 0)   ->  (preset 24,  bank 8)
    phdr[16]  "Taiko"      (preset 116, bank 0)   ->  (preset 0,   bank 128)  "Drum Kit 1"

so the fixture contains:
    (bank 0,   program 24)  = "Nylon-str.Gt"
    (bank 8,   program 24)  = former "Music Box"      (GS CC0=8 melodic bank)
    (bank 128, program 0)   = former "Taiko"          (drum kit / GS 128 fallback)

All are real presets with valid instrument/sample chains, so they resolve to
distinct preset indices and render non-silently. The only bytes touched are the
name + (preset, bank) fields of two 38-byte phdr records; the entire
pbag/pgen/inst/ibag/igen/shdr/smpl structure is inherited verbatim. The sort
order of the preset list is unchanged by the second re-target ((0,128) sorts
before (8,24)), so no preset index shifts.

Usage: python3 tools/make-multibank-fixture.py [output.sf2]
"""
import os
import struct
import sys

SRC = os.path.join(os.path.dirname(__file__), '..', 'examples', 'florestan-subset.sf2')
PHDR_REC = 38


def patch_multibank(data):
    idx = data.find(b'pdta')
    assert idx > 0, 'no pdta list'
    lst_size = struct.unpack_from('<I', data, idx - 4)[0]
    q = idx + 4
    end = idx + 4 + lst_size
    while q + 8 <= end:
        sid = data[q:q + 4]
        ssz = struct.unpack_from('<I', data, q + 4)[0]
        if sid == b'phdr':
            off = q + 8
            # phdr[1] is the melodic bank-8 re-target.
            r = off + PHDR_REC
            name = data[r:r + 20].split(b'\0')[0].decode('latin1', 'replace')
            old_preset, old_bank = struct.unpack_from('<HH', data, r + 20)
            assert name == 'Music Box', 'layout drift: phdr[1] = %r (expected Music Box)' % name
            assert old_preset == 10 and old_bank == 0, 'phdr[1] = (preset %d, bank %d)' % (old_preset, old_bank)
            # preset 10 -> 24 (match the bank-0 Nylon program), bank 0 -> 8.
            struct.pack_into('<HH', data, r + 20, 24, 8)
            # phdr[16] "Taiko" (preset 116, bank 0) -> the bank-128 drum kit
            # (preset 0). (0,128) sorts before (8,24), so no index shifts.
            r2 = off + 16 * PHDR_REC
            name2 = data[r2:r2 + 20].split(b'\0')[0].decode('latin1', 'replace')
            old_preset2, old_bank2 = struct.unpack_from('<HH', data, r2 + 20)
            assert name2 == 'Taiko', 'layout drift: phdr[16] = %r (expected Taiko)' % name2
            assert old_preset2 == 116 and old_bank2 == 0, 'phdr[16] = (preset %d, bank %d)' % (old_preset2, old_bank2)
            struct.pack_into('<20s', data, r2, b'Drum Kit 1')
            struct.pack_into('<HH', data, r2 + 20, 0, 128)
            return r
        q += 8 + ssz
        if ssz & 1:
            q += 1
    raise AssertionError('no phdr subchunk')


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(__file__), '..', 'examples', 'multibank.sf2')
    out = os.path.abspath(out)
    with open(os.path.abspath(SRC), 'rb') as f:
        data = bytearray(f.read())
    r = patch_multibank(data)
    with open(out, 'wb') as f:
        f.write(bytes(data))
    print('multibank fixture -> %s (patched phdr at offset %d)' % (out, r))


if __name__ == '__main__':
    main()
