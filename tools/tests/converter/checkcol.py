#!/usr/bin/env python3
# A converted .col against its PC original: every model the same collision
# the game makes of it (FileLoader.cpp: LoadCollisionModel from "COLL",
# LoadCollisionModelCompact from "COLC"), and the COLC ones smaller.
# usage: checkcol.py <original.col> <converted.col>; prints "N models compact, M kept"
import struct, sys


def chunks(b):
    q, out = 0, []
    while q + 8 <= len(b):
        ident, n = struct.unpack_from('<4sI', b, q)
        if ident not in (b'COLL', b'COLC'):
            break
        out.append((ident, b[q + 8:q + 32].rstrip(b'\0'), b[q + 32:q + 8 + n]))
        q += 8 + n
    return out


def f2i16(v):   # CompressedVector::Set: float x128, cut toward 0, 16 bits
    v = struct.unpack('<f', struct.pack('<f', v))[0] * 128.0
    v = struct.unpack('<f', struct.pack('<f', v))[0]
    return ((int(v) + 32768) & 0xFFFF) - 32768


def game(ident, d):
    # what the game keeps: bounds, spheres, boxes, vertices (16 bit), triangles (a, b, c 16 bit, surface)
    head = d[:40]
    ns, = struct.unpack_from('<h', d, 40)
    q = 44
    spheres = [d[q + i * 20:q + i * 20 + 18] for i in range(ns)]
    q += ns * 20
    nl, = struct.unpack_from('<h', d, q)
    q += 4 + nl * 24
    nb, = struct.unpack_from('<h', d, q)
    q += 4
    boxes = [d[q + i * 28:q + i * 28 + 26] for i in range(nb)]
    q += nb * 28
    if ident == b'COLL':
        nv, = struct.unpack_from('<h', d, q)
        q += 4
        verts = [tuple(f2i16(x) for x in struct.unpack_from('<3f', d, q + i * 12)) for i in range(nv)]
        q += nv * 12
        nt, = struct.unpack_from('<h', d, q)
        q += 4
        tris = []
        for i in range(nt):
            a, b, c = struct.unpack_from('<3i', d, q + i * 16)
            tris.append((a & 0xFFFF, b & 0xFFFF, c & 0xFFFF, d[q + i * 16 + 12]))
    else:
        assert nl == 0, 'COLC with lines'
        nv, = struct.unpack_from('<i', d, q)
        q += 4
        verts = [struct.unpack_from('<3h', d, q + i * 6) for i in range(nv)]
        q += (nv * 6 + 3) & ~3
        nt, = struct.unpack_from('<i', d, q)
        q += 4
        tris = [struct.unpack_from('<3HB', d, q + i * 8) for i in range(nt)]
        assert q + nt * 8 == len(d), 'COLC size'
    return head, spheres, boxes, verts, tris


a, b = (open(p, 'rb').read() for p in sys.argv[1:3])
ca, cb = chunks(a), chunks(b)
bad = []
if [n for _, n, _ in ca] != [n for _, n, _ in cb]:
    bad.append('models differ: %s / %s' % ([n for _, n, _ in ca], [n for _, n, _ in cb]))
compact = kept = 0
for (ia, name, da), (ib, _, db) in zip(ca, cb):
    if ib == b'COLC':
        compact += 1
        if len(db) >= len(da):
            bad.append('%s: not smaller (%d -> %d)' % (name, len(da), len(db)))
    else:
        kept += 1
        if db != da:
            bad.append('%s: kept COLL but changed' % name)
    if game(ia, da) != game(ib, db):
        bad.append('%s: not the same collision in the game' % name)
if bad:
    print('FAIL: ' + '; '.join(bad))
    sys.exit(1)
print('%d models compact, %d kept' % (compact, kept))
