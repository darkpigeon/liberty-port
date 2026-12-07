#!/usr/bin/env python3
# A pretend GTA III PC folder (from the reVC PSP port's test) for tools/tests/converter/run.sh: the
# real folder layout, with the repository's own .txd files as textures,
# synthetic animations (tools/tests/anim/mkifp.py) and dummy files.
# usage: mkgame.py <folder> <repository> [main.scm]
import math, os, random, shutil, struct, subprocess, sys

dst, repo = sys.argv[1], sys.argv[2]
os.makedirs(dst, exist_ok=True)
scm = sys.argv[3] if len(sys.argv) > 3 else None

def put(rel, data):
    p = os.path.join(dst, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(data)

def ifp(seed):
    # a synthetic animation file (tools/tests/anim/mkifp.py)
    tmp = os.path.join(dst, '.tmp%d.ifp' % seed)
    subprocess.check_call([sys.executable, os.path.join(repo, 'tools/tests/anim/mkifp.py'), tmp, tmp + '.txt', str(seed)],
                          stdout=subprocess.DEVNULL)
    data = open(tmp, 'rb').read()
    os.remove(tmp); os.remove(tmp + '.txt')
    return data

def img(dirrel, imgrel, entries):
    body, d, sector = b'', b'', 0
    for name, data in entries:
        n = (len(data) + 2047) // 2048
        body += data + b'\0' * (n * 2048 - len(data))
        d += struct.pack('<II24s', sector, n, name.encode())
        sector += n
    put(imgrel, body)
    put(dirrel, d)

txd = lambda n: open(os.path.join(repo, 'gamefiles/models', n), 'rb').read()

# a model in the PC format: five geometries, four the converter makes ready
# for the GE (a prelit textured one with two materials and a triangle
# list, small enough for compact positions; a lit one with normals, as a
# strip, too big for them; two skinned ones) and one it leaves (two morph
# targets)
LIB = 0x1803FFFF   # RenderWare 3.4.0.3, as GTA Vice City
def ch(t, body):
    return struct.pack('<III', t, len(body), LIB) + body
def string(s):
    b = s.encode() + b'\0'
    return ch(0x02, b + b'\0' * (-len(b) % 4))
def material(rgba, tex=None):
    st = struct.pack('<i4Biifff', 0, *rgba, 0, 1 if tex else 0, 1.0, 1.0, 1.0)
    body = ch(0x01, st)
    if tex:
        body += ch(0x06, ch(0x01, struct.pack('<I', 0x1106)) + string(tex) + string('') + ch(0x03, b''))
    return ch(0x07, body + ch(0x03, b''))
def geometry(seed, nv, flags, prims, nmeshes, strip, extent, morphs=1, extra=b''):
    import random
    r = random.Random(seed)
    pos = [(r.uniform(-extent, extent), r.uniform(-extent, extent), r.uniform(-extent / 4, extent / 4)) for _ in range(nv)]
    st = struct.pack('<IIII', flags | (1 << 16 if flags & 0x04 else 0), 0, nv, morphs)
    if flags & 0x08:
        st += b''.join(struct.pack('<4B', r.randrange(256), r.randrange(256), r.randrange(256), 255 if i % 7 else 128) for i in range(nv))
    if flags & 0x04:
        st += b''.join(struct.pack('<ff', r.uniform(-2, 3), r.uniform(-1, 1)) for _ in range(nv))
    for m in range(morphs):
        st += struct.pack('<4f', 0, 0, 0, extent * 2) + struct.pack('<ii', 1, 1 if flags & 0x10 else 0)
        st += b''.join(struct.pack('<3f', x + m, y, z) for x, y, z in pos)
        if flags & 0x10:
            for _ in range(nv):
                n = [r.uniform(-1, 1) for _ in range(3)]; l = math.sqrt(sum(c * c for c in n)) or 1
                st += struct.pack('<3f', *[c / l for c in n])
    mats = [material((200, 100, 50, 255), 'wall%d' % i if flags & 0x04 else None) for i in range(nmeshes)]
    ml = ch(0x08, ch(0x01, struct.pack('<i', nmeshes) + struct.pack('<i', -1) * nmeshes) + b''.join(mats))
    meshes, total = b'', 0
    for m in range(nmeshes):
        if strip:
            idx = [r.randrange(nv) for _ in range(prims + 2)]
        else:
            idx = [r.randrange(m * nv // nmeshes, (m + 1) * nv // nmeshes) for _ in range(prims * 3)]
        meshes += struct.pack('<II', len(idx), m) + struct.pack('<%dI' % len(idx), *idx); total += len(idx)
    ext = ch(0x50E, struct.pack('<III', 1 if strip else 0, nmeshes, total) + meshes) + extra
    return ch(0x0F, ch(0x01, st) + ml + ch(0x03, ext))
def skinned(seed, nv, nmeshes, ntri, extent, flags, nbones=20, cap=False):
    # a skinned geometry shaped like a limb or a body: a tube of rings
    # along x, each ring on its bone and the next one (weights not quite
    # adding up to 1, as in some files), quads between neighbouring rings
    # (so most vertices are shared by six triangles, as in a real model),
    # an exact copy of every tenth vertex used by some triangles (the
    # converter merges those), the skin chunk in the 3.4 format (used bones,
    # indices, weights, inverse matrices, split data). ntri: unused, the
    # tube has 2*(rings-1)*cols triangles. cap: a first mesh closing the
    # tube's end, all on bone 0 (a batch of one bone, whose vertex type says
    # 0 weights: Donald Love's head in The Party)
    import random
    r = random.Random(seed)
    rings = nbones * 2
    cols = max(3, nv // rings)
    base = []
    for ring in range(rings):
        x = -extent + 2 * extent * ring / (rings - 1)
        b0 = min(nbones - 1, ring // 2)
        for c in range(cols):
            a = 2 * math.pi * c / cols
            nrm = (0.0, math.cos(a), math.sin(a))
            p = (x, 0.3 * extent * nrm[1], 0.3 * extent * nrm[2])
            if ring % 2 and b0 + 1 < nbones:
                f = r.uniform(0.3, 0.7)
                idx, w = [b0, b0 + 1, 0, 0], [f, 1 - f, 0.0, 0.0]
                if c % 3 == 0 and b0 + 2 < nbones:
                    idx[2], w = b0 + 2, [f * 0.8, (1 - f) * 0.8, 0.2, 0.0]
            else:
                idx, w = [b0, 0, 0, 0], [1.0, 0.0, 0.0, 0.0]
            t = r.uniform(0.95, 1.05)
            base.append((p, (c / cols, ring / rings), nrm,
                         bytes((r.randrange(256), r.randrange(256), r.randrange(256), 255 if c % 5 else 200)), idx, [v * t for v in w]))
    ngrid = len(base)
    copies = {}
    for i in range(9, ngrid, 10):
        copies[i] = len(base); base.append(base[i])
    nv = len(base)
    st = struct.pack('<IIII', flags | (1 << 16 if flags & 0x04 else 0), 0, nv, 1)
    if flags & 0x08:
        st += b''.join(v[3] for v in base)
    if flags & 0x04:
        st += b''.join(struct.pack('<ff', *v[1]) for v in base)
    st += struct.pack('<4f', 0, 0, 0, extent * 2) + struct.pack('<ii', 1, 1 if flags & 0x10 else 0)
    st += b''.join(struct.pack('<3f', *v[0]) for v in base)
    if flags & 0x10:
        st += b''.join(struct.pack('<3f', *v[2]) for v in base)
    nm = nmeshes + (1 if cap else 0)
    mats = [material((200, 100, 50, 255), 'skin%d' % i if flags & 0x04 else None) for i in range(nm)]
    ml = ch(0x08, ch(0x01, struct.pack('<i', nm) + struct.pack('<i', -1) * nm) + b''.join(mats))
    def vid(ring, c):
        i = ring * cols + c % cols
        return copies[i] if i in copies and (ring + c) % 2 else i
    meshes, total = b'', 0
    if cap:
        idx = []
        for c in range(1, cols - 1):
            idx += [vid(0, 0), vid(0, c + 1), vid(0, c)]
        meshes += struct.pack('<II', len(idx), 0) + struct.pack('<%dI' % len(idx), *idx); total += len(idx)
    for m in range(nmeshes):
        idx = []
        for ring in range(rings - 1):
            for c in range(m * cols // nmeshes, (m + 1) * cols // nmeshes):
                a, b_, cc, d = vid(ring, c), vid(ring + 1, c), vid(ring + 1, c + 1), vid(ring, c + 1)
                idx += [a, b_, cc, a, cc, d]
        meshes += struct.pack('<II', len(idx), m + nm - nmeshes) + struct.pack('<%dI' % len(idx), *idx); total += len(idx)
    sk = struct.pack('<4B', nbones, nbones, 4, 0) + bytes(range(nbones))
    sk += b''.join(bytes(v[4]) for v in base) + b''.join(struct.pack('<4f', *v[5]) for v in base)
    sk += b''.join(struct.pack('<16f', 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -b * 0.1, 0, 0, 1) for b in range(nbones))
    sk += struct.pack('<3i', 0, 0, 0)
    ext = ch(0x50E, struct.pack('<III', 0, nm, total) + meshes) + ch(0x116, sk) + ch(0x253F2F9, struct.pack('<I', 1) + b'\x10' * 4 * nv)
    return ch(0x0F, ch(0x01, st) + ml + ch(0x03, ext))

def model():
    frames = ch(0x0E, ch(0x01, struct.pack('<i', 1) + struct.pack('<9f3fiI', 1,0,0, 0,1,0, 0,0,1, 0,0,0, -1, 0)) + ch(0x03, ch(0x253F2FE, b'testmodel')))
    geos = [
        geometry(1, 300, 0x02 | 0x04 | 0x08 | 0x20, 120, 2, False, 30.0, extra=ch(0x253F2F9, struct.pack('<I', 1) + b'\x10' * 4 * 300)),
        geometry(2, 200, 0x01 | 0x02 | 0x04 | 0x10 | 0x20, 150, 1, True, 200.0),
        skinned(3, 1200, 2, 0, 1.5, 0x02 | 0x04 | 0x10 | 0x20, cap=True),   # (16 bit normals: scale 2)
        geometry(4, 40, 0x02 | 0x08, 10, 1, False, 1.0, morphs=2),
        skinned(5, 300, 1, 0, 0.8, 0x02 | 0x08 | 0x10 | 0x20, nbones=12),
    ]
    gl = ch(0x1A, ch(0x01, struct.pack('<i', len(geos))) + b''.join(geos))
    atoms = b''.join(ch(0x14, ch(0x01, struct.pack('<4i', 0, i, 5, 0)) + ch(0x03, b'')) for i in range(len(geos)))
    clump = ch(0x10, ch(0x01, struct.pack('<3i', len(geos), 0, 0)) + frames + gl + atoms + ch(0x03, b''))
    return ch(0x2B, ch(0x01, struct.pack('<i', 0))) + clump     # (a UV animation dictionary first, as some files have)

def colmodel(name, seed, big=False):
    # a PC collision model: spheres, lines (the game drops them), boxes,
    # vertices (fractions, negatives; big: one beyond 16 bits), triangles
    r = random.Random(seed)
    f = lambda: r.uniform(-200, 200)
    d = struct.pack('<4f', 50, 1, 2, 3) + struct.pack('<6f', -60, -60, -10, 60, 60, 40)
    ns, nl, nb, nv, nt = 2, 3, 2, 40 + seed, 60 + seed
    d += struct.pack('<hh', ns, 0)
    for i in range(ns):
        d += struct.pack('<4f4B', r.uniform(1, 5), f(), f(), f(), i, 7, 0, 0)
    d += struct.pack('<hh', nl, 0) + b''.join(struct.pack('<6f', *[f() for _ in range(6)]) for _ in range(nl))
    d += struct.pack('<hh', nb, 0)
    for i in range(nb):
        d += struct.pack('<6f4B', f(), f(), f(), f(), f(), f(), 3, i, 0, 0)
    vs = [f() for _ in range(nv * 3)]
    vs[1] = -255.99; vs[2] = 0.004; vs[3] = -0.004
    if big:
        vs[5] = 300.0
    d += struct.pack('<hh', nv, 0) + struct.pack('<%df' % len(vs), *vs)
    d += struct.pack('<hh', nt, 0)
    for i in range(nt):
        d += struct.pack('<3i4B', r.randrange(nv), r.randrange(nv), r.randrange(nv), r.randrange(30), r.randrange(4), 0, 0)
    body = name.encode().ljust(24, b'\0') + d
    return b'COLL' + struct.pack('<I', len(body)) + body

# models: gta3.img with textures, animations and a model
img('models/gta3.dir', 'models/gta3.img', [
    ('generic.txd', txd('generic.txd')),
    ('baseball.ifp', ifp(3)),
    ('cutobj01.dff', b'DFF' * 1000),         # (not a model: copied)
    ('testmodel.dff', model()),
    ('particle.txd', txd('particle.txd')),
    ('radar12.txd', txd('particle.txd')),     # (a map tile: like the fonts, at most 2x smaller)
    ('colt45.txd', txd('particle.txd')),      # (a weapon: at most 2x smaller, 256 colours)
    ('colt45.ifp', ifp(4)),
    ('downtown.col', colmodel('doontoon03', 1) + colmodel('hogans_alley', 2, big=True) + colmodel('test_track', 3)),
])
put('models/Fonts.txd', txd('fonts_r.txd'))          # (another spelling than gamefiles')
put('models/generic/wheels.TXD', txd('generic.txd'))
put('models/coll/peds.col', b'COLL' * 100)                # (not a collision file: copied)
put('models/coll/weapons.col', colmodel('colt45', 4) + colmodel('uzi', 5))
put('models/generic/arrow.DFF', model())              # a loose model

def bmp(w, h, seed):
    # 24-bit, bottom-up rows padded to 4 bytes
    row = (w*3 + 3) & ~3
    px = bytearray()
    for y in range(h):
        r = bytearray()
        for x in range(w):
            r += bytes(((x*7+seed) & 255, (y*5+seed*3) & 255, ((x^y)+seed) & 255))
        px += r + b'\0'*(row - len(r))
    hdr = b'BM' + struct.pack('<IHHI', 54 + len(px), 0, 0, 54)
    info = struct.pack('<IiiHHIIiiII', 40, w, h, 1, 24, 0, len(px), 2835, 2835, 0, 0)
    return hdr + info + bytes(px)
put('models/generic/player.bmp', bmp(64, 64, 1))      # the player's skin
put('txd/LOADSC0.TXD', txd('particle.txd'))
put('txd/news.txd', txd('particle.txd'))            # (newspapers: 2x at most, like the menus)
put('models/HUD.TXD', txd('particle.txd'))          # (the HUD: the same)
# anim: ped.ifp and the cutscenes
put('anim/ped.ifp', ifp(5))
img('anim/cuts.dir', 'anim/cuts.img', [
    ('COL_1.IFP', ifp(6)),
    ('COL_1.DAT', b'camera data' * 50),
    ('CSPROP.DFF', model()),                 # a model in cuts.img
])
img('models/other.dir', 'models/other.img', [  # any other archive
    ('extra.dff', model()),
])
# data, text, sound, and things the PSP doesn't use
put('data/main.scm', open(scm, 'rb').read() if scm else b'\x02\x00\x01\x00\x00\x00\x00' * 4)
put('data/default.ide', b'objs\n172, colt45, colt45, 1, 30, 0\n173, lamppost1, generic, 1, 300, 0\nend\n')
put('Text/american.gxt', b'old text')                # gamefiles' replaces it
# sound effects: a tone, a loud start (a gunshot), noise, an empty one, a
# 1-sample one; lengths not whole 128-sample blocks
def sfxbank():
    rnd = random.Random(7)
    waves = [
        [int(9000 * math.sin(i * 0.0627)) for i in range(1000)],
        [int(30000 * math.exp(-i / 60.0) * (1 if (i // 9) % 2 else -1)) for i in range(700)],
        [rnd.randint(-12000, 12000) for i in range(257)],
        [],
        [1234],
    ]
    raw, sdt = b'', b''
    raw += b'\0' * 6   # (samples don't have to start at 0)
    for w in waves:
        sdt += struct.pack('<IIIIi', len(raw), 2 * len(w), 22050, 0, -1)
        raw += struct.pack('<%dh' % len(w), *w)
    return raw, sdt
sfxraw, sfxsdt = sfxbank()
put('audio/SFX.RAW', sfxraw)
put('audio/SFX.SDT', sfxsdt)
put('audio/HEAD.WAV', b'RIFF' + b'f' * 7000)
put('movies/Logo.mpg', b'm' * 100)
put('gta3.exe', b'MZ')
put('mp3/readme.txt', b'user tracks')
