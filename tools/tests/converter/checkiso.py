#!/usr/bin/env python3
# The converter's disc images (utils/pspconv/isowrite.cpp), read here with
# a reader of their own, written from ISO 9660 (ECMA-119) and the CISO
# format:
#   checkiso.py pbp <EBOOT.PBP>              a pretend EBOOT.PBP to put in
#   checkiso.py iso <file.iso> <folder> <EBOOT.PBP>
#       the descriptor, both path tables and every directory (records in a
#       sector, sorted, '.' and '..'), the files: the folder's under
#       PSP_GAME/USRDIR (upper case), UMD_DATA.BIN, a UMD game's PARAM.SFO
#       and the EBOOT.PBP's icon, picture and program, byte for byte
#   checkiso.py cso <file.cso> <folder> <EBOOT.PBP>
#       the header, the index, every block inflated (zlib, raw) or stored,
#       then the image they make as above
import os, struct, sys, zlib

SECTOR = 2048
bad = []


def expect(ok, what):
    if not ok:
        bad.append(what)


def sfo(entries):
    keys = data = idx = b''
    for k, v in entries:
        if isinstance(v, int):
            d, fmt, ln, mx = struct.pack('<I', v), 0x404, 4, 4
        else:
            d = v.encode() + b'\0'; fmt, ln = 0x204, len(d); mx = (ln + 3) // 4 * 4; d = d.ljust(mx, b'\0')
        idx += struct.pack('<HHIII', len(keys), fmt, ln, mx, len(data)); keys += k.encode() + b'\0'; data += d
    keys = keys.ljust((len(keys) + 3) // 4 * 4, b'\0')
    ks = 20 + len(idx)
    return b'\0PSF' + struct.pack('<IIII', 0x101, ks, ks + len(keys), len(entries)) + idx + keys + data


def read_sfo(b, ours=True):
    assert b[:4] == b'\0PSF'
    ks, ds, n = struct.unpack_from('<III', b, 8)
    out, prev = {}, None
    for i in range(n):
        ko, fmt, ln, mx, do = struct.unpack_from('<HHIII', b, 20 + 16 * i)
        k = b[ks + ko:b.index(b'\0', ks + ko)].decode()
        expect(not ours or prev is None or k > prev, 'PARAM.SFO keys not sorted: %s after %s' % (k, prev)); prev = k
        v = struct.unpack_from('<I', b, ds + do)[0] if fmt == 0x404 else b[ds + do:ds + do + ln].rstrip(b'\0').decode()
        out[k] = v
    return out


def pbp_parts(path):
    b = open(path, 'rb').read()
    offs = list(struct.unpack_from('<8I', b, 8)) + [len(b)]
    return [b[offs[i]:offs[i + 1]] for i in range(8)]


def make_pbp(path):
    s = sfo([('CATEGORY', 'MG'), ('MEMSIZE', 1), ('TITLE', 'GTA III')])
    parts = [s, b'\x89PNG icon0' * 10, b'PSMF0014 icon1' * 40, b'', b'\x89PNG pic1' * 50, b'RIFF snd0' * 70,
             b'\x7fELF' + bytes(range(256)) * 300, b'']
    off, offs = 40, []
    for p in parts:
        offs.append(off); off += len(p)
    open(path, 'wb').write(b'\0PBP' + struct.pack('<I', 0x10000) + struct.pack('<8I', *offs) + b''.join(parts))


def both32(b, o, what):
    le, = struct.unpack_from('<I', b, o); be, = struct.unpack_from('>I', b, o + 4)
    expect(le == be, what + ': little and big endian differ')
    return le


def check_iso(img, folder, pbp):
    expect(len(img) % SECTOR == 0, 'size not whole sectors')
    pvd = img[16 * SECTOR:17 * SECTOR]
    expect(pvd[0] == 1 and pvd[1:6] == b'CD001' and pvd[6] == 1, 'primary volume descriptor')
    expect(pvd[8:40].rstrip() == b'PSP GAME', 'system id')
    vol = both32(pvd, 80, 'volume size')
    expect(vol * SECTOR == len(img), 'volume size %d sectors, file %d' % (vol, len(img) // SECTOR))
    expect(struct.unpack_from('<H', pvd, 128)[0] == SECTOR, 'block size')
    term = img[17 * SECTOR:18 * SECTOR]
    expect(term[0] == 255 and term[1:6] == b'CD001', 'terminator')
    ptsize = both32(pvd, 132, 'path table size')
    ptl, = struct.unpack_from('<I', pvd, 140); ptm, = struct.unpack_from('>I', pvd, 148)

    def rec(b, o):
        ln = b[o]
        lba = both32(b, o + 2, 'record lba'); size = both32(b, o + 10, 'record size')
        nl = b[o + 32]
        return ln, lba, size, b[o + 25], b[o + 33:o + 33 + nl]

    root = rec(pvd, 156)
    files, dirs = {}, {}   # path -> bytes; path -> lba
    used = []

    def walk(lba, size, path, parent_lba):
        dirs[path] = lba
        d = img[lba * SECTOR:lba * SECTOR + size]
        expect(size % SECTOR == 0, path + ': directory size')
        o, names, first = 0, [], 0
        while o < size:
            if d[o] == 0:
                o = (o // SECTOR + 1) * SECTOR
                continue
            ln, l2, s2, fl, name = rec(d, o)
            expect(o % SECTOR + ln <= SECTOR, path + ': a record crosses a sector')
            expect(ln % 2 == 0 and ln == 33 + len(name) + (len(name) + 1) % 2, path + ': record length')
            if first == 0:
                expect(name == b'\0' and l2 == lba and fl & 2, path + ': "."')
            elif first == 1:
                expect(name == b'\1' and l2 == parent_lba and fl & 2, path + ': ".."')
            else:
                n = name.decode()
                expect(n == n.upper() and 0 < len(n) <= 31, path + ': name ' + n)
                names.append(n)
                p = (path + '/' if path else '') + n
                if fl & 2:
                    walk(l2, s2, p, lba)
                else:
                    files[p] = img[l2 * SECTOR:l2 * SECTOR + s2]
                    if s2:
                        used.append((l2, l2 + (s2 + SECTOR - 1) // SECTOR, p))
            first += 1
            o += ln
        expect(names == sorted(names), path + ': names not sorted')

    walk(root[1], root[2], '', root[1])
    used.sort()
    for a, b in zip(used, used[1:]):
        expect(a[1] <= b[0], 'files overlap: %s and %s' % (a[2], b[2]))
    expect(not used or used[-1][1] <= vol, 'a file past the end')

    # path tables: the same directories, numbered breadth first
    for at, big in ((ptl, False), (ptm, True)):
        t = img[at * SECTOR:at * SECTOR + ptsize]
        o, entries = 0, []
        while o < ptsize:
            nl = t[o]
            lba, par = struct.unpack_from('>IH' if big else '<IH', t, o + 2)
            entries.append((t[o + 8:o + 8 + nl], lba, par))
            o += 8 + nl + (nl & 1)
        names = {1: ''}
        for i, (n, lba, par) in enumerate(entries):
            p = '' if i == 0 else (names[par] + '/' if names[par] else '') + n.decode()
            names[i + 1] = p
            expect(dirs.get(p) == lba, 'path table (%s): %s at %d' % ('M' if big else 'L', p, lba))
        expect(len(entries) == len(dirs), 'path table: %d directories, the tree has %d' % (len(entries), len(dirs)))

    # the contents
    parts = pbp_parts(pbp)
    want = {}
    for dp, dn, fn in os.walk(folder):
        for f in fn:
            rel = os.path.relpath(os.path.join(dp, f), folder).replace(os.sep, '/')
            want['PSP_GAME/USRDIR/' + rel.upper()] = open(os.path.join(dp, f), 'rb').read()
    want['UMD_DATA.BIN'] = b'RE30-00001|0000000000000001|0001|G'
    for i, name in ((1, 'ICON0.PNG'), (2, 'ICON1.PMF'), (3, 'PIC0.PNG'), (4, 'PIC1.PNG'), (5, 'SND0.AT3')):
        if parts[i]:    # (the XMB's: what the EBOOT has)
            want['PSP_GAME/' + name] = parts[i]
    want['PSP_GAME/SYSDIR/EBOOT.BIN'] = parts[6]
    got_sfo = files.pop('PSP_GAME/PARAM.SFO', None)
    expect(got_sfo is not None, 'no PSP_GAME/PARAM.SFO')
    if got_sfo:
        s = read_sfo(got_sfo)
        title = read_sfo(parts[0], False).get('TITLE')
        for k, v in (('BOOTABLE', 1), ('CATEGORY', 'UG'), ('DISC_ID', 'RE3000001'), ('DISC_NUMBER', 1),
                     ('DISC_TOTAL', 1), ('MEMSIZE', 1), ('PARENTAL_LEVEL', 1), ('TITLE', title)):
            expect(s.get(k) == v, 'PARAM.SFO %s = %r, wanted %r' % (k, s.get(k), v))
    for p in sorted(set(want) | set(files)):
        if p not in files:
            expect(False, 'missing from the image: ' + p)
        elif p not in want:
            expect(False, 'in the image but not wanted: ' + p)
        elif files[p] != want[p]:
            expect(False, 'differs: ' + p)
    return len(files) + 1, len(dirs)


def check_cso(path):
    c = open(path, 'rb').read()
    magic, hsize, total, bsize, ver, align = struct.unpack_from('<4sIQIBB', c, 0)
    expect(magic == b'CISO' and hsize == 24 and ver == 1 and bsize == SECTOR, 'CISO header')
    n = total // bsize
    iso = bytearray()
    idx = struct.unpack_from('<%dI' % (n + 1), c, 24)
    stored = 0
    for i in range(n):
        a, b = (idx[i] & 0x7FFFFFFF) << align, (idx[i + 1] & 0x7FFFFFFF) << align
        expect(b > a and (b - a <= bsize), 'block %d: %d bytes' % (i, b - a))
        if idx[i] & 0x80000000:
            stored += 1
            out = c[a:a + bsize]
        else:
            try:
                out = zlib.decompress(c[a:b], -15)
            except zlib.error as e:
                expect(False, 'block %d: %s' % (i, e)); out = bytes(bsize)
        expect(len(out) == bsize, 'block %d: %d bytes inflated' % (i, len(out)))
        iso += out
    expect(((idx[n] & 0x7FFFFFFF) << align) == len(c), 'the index doesn\'t end at the end of the file')
    return bytes(iso), n, stored, len(c)


if __name__ == '__main__':
    mode = sys.argv[1]
    if mode == 'pbp':
        make_pbp(sys.argv[2])
        sys.exit(0)
    if mode == 'iso':
        nf, nd = check_iso(open(sys.argv[2], 'rb').read(), sys.argv[3], sys.argv[4])
        info = '%d files in %d folders' % (nf, nd)
    else:
        img, n, st, size = check_cso(sys.argv[2])
        nf, nd = check_iso(img, sys.argv[3], sys.argv[4])
        info = '%d files in %d folders, %d blocks (%d stored), %d -> %d bytes (%d%%)' % (nf, nd, n, st, len(img), size, 100 * size // len(img))
    for b in bad[:20]:
        print('FAIL ' + os.path.basename(sys.argv[2]) + ': ' + b)
    print('%s %s: %s' % ('ok' if not bad else 'FAILED', os.path.basename(sys.argv[2]), info))
    sys.exit(1 if bad else 0)
