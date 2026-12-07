#!/usr/bin/env python3
# Checks the converter's output folder (tools/tests/converter/run.sh).
# usage: check.py <game> <output> lite|normal <audio: none|sfx|all> <shrink 1|2|4> <anpv tool> [low] [nomodels]
import os, struct, subprocess, sys

game, out, target, audio, shrink, anpv = sys.argv[1:7]
shrink = int(shrink)
low = 'low' in sys.argv[7:]
native = 'nomodels' not in sys.argv[7:]

def to_anpv(data):
    # (the converter's ANPV of an animation file: tools/tests/anim/anpv.cpp)
    tmp = os.path.join(out, '..', 'x.ifp')
    open(tmp, 'wb').write(data)
    subprocess.check_call([anpv, tmp, tmp + '.anpv'])
    return open(tmp + '.anpv', 'rb').read()
bad = []

def files(root):
    r = set()
    for d, _, fs in os.walk(root):
        for f in fs:
            r.add(os.path.relpath(os.path.join(d, f), root).replace(os.sep, '/'))
    return r

def readimg(dirp, imgp):
    d, body = open(dirp, 'rb').read(), open(imgp, 'rb').read()
    ents = {}
    for i in range(0, len(d), 32):
        off, n, name = struct.unpack_from('<II24s', d, i)
        ents[name.split(b'\0')[0].decode()] = body[off * 2048:(off + n) * 2048]
    return ents

def expect(cond, what):
    if not cond:
        bad.append(what)

def same_padded(got, want):
    # an IMG entry: the file, then zeros up to the next 2048 bytes
    return got[:len(want)] == want and got[len(want):].strip(b'\0') == b''

got = files(out)
for f in ['anim/ped.ifp', 'anim/cuts.img', 'anim/cuts.dir', 'models/other.img', 'models/other.dir', 'data/main.scm', 'data/default.ide',
          'models/gta3.img', 'models/gta3.dir', 'models/Fonts.txd', 'models/generic/wheels.TXD', 'models/generic/arrow.DFF',
          'models/coll/peds.col', 'txd/LOADSC0.TXD', 'TEXT/american.gxt', 'models/ps3btns.txd',
          'data/main_freeroam.scm']:
    expect(f in got, 'missing ' + f)
for f in got:
    expect(not f.startswith(('movies/', 'gta3.exe', 'mp3/', 'neo/')) and f != 'gamecontrollerdb.txt', 'should not be there: ' + f)
# (SFX.ADP instead of SFX.RAW, an old SFX.RAW in the folder deleted)
want_audio = {'none': set(), 'sfx': {'AUDIO/SFX.SDT', 'AUDIO/SFX.ADP'},
              'all': {'AUDIO/SFX.SDT', 'AUDIO/SFX.ADP', 'AUDIO/HEAD.WAV'}}[audio]
got_audio = {f for f in got if f.lower().startswith('audio/')}
expect(got_audio == want_audio, 'sound files: %s' % sorted(got_audio))
if audio != 'none':
    r = subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'checksfx.py'),
                        os.path.join(out, 'AUDIO/SFX.SDT'), os.path.join(game, 'audio/SFX.RAW'), os.path.join(out, 'AUDIO/SFX.ADP')],
                       capture_output=True, text=True)
    expect(r.returncode == 0, 'SFX.ADP: ' + (r.stdout + r.stderr).strip())

# gamefiles over the game's files
expect(open(os.path.join(out, 'TEXT/american.gxt'), 'rb').read() != b'old text', 'TEXT/american.gxt not from gamefiles')

# textures: every texture of the TXD is now a PSP one (platform 10 at the
# start of each native texture's struct)
def check_col(a, b, what, want):
    fa, fb = os.path.join(out, '..', 'a.col'), os.path.join(out, '..', 'b.col')
    open(fa, 'wb').write(a); open(fb, 'wb').write(b)
    r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'checkcol.py'), fa, fb], capture_output=True, text=True)
    expect(r.returncode == 0 and want in r.stdout, what + ': ' + (r.stdout + r.stderr).strip())


def is_psp_txd(data):
    if len(data) < 12 or struct.unpack_from('<I', data, 0)[0] != 0x16:
        return False
    end = 12 + struct.unpack_from('<I', data, 4)[0]
    p = 12 + 12 + struct.unpack_from('<I', data, 16)[0]   # past the TXD's own struct
    platforms = []
    while p + 12 <= min(end, len(data)):
        cid, size = struct.unpack_from('<II', data, p)
        if cid == 0x15:
            platforms.append(struct.unpack_from('<I', data, p + 24)[0])
        p += 12 + size
    return len(platforms) > 0 and all(x == 10 for x in platforms)
for f in ['models/Fonts.txd', 'models/generic/wheels.TXD', 'txd/LOADSC0.TXD', 'models/ps3btns.txd', 'txd/news.txd', 'models/HUD.TXD']:
    expect(is_psp_txd(open(os.path.join(out, f), 'rb').read()), f + ' not converted')

# the player's skin picture stays, with a PSP texture next to it
for f in ['models/generic/player.bmp']:
    expect(f in got, 'missing ' + f)
for f in ['models/generic/player.txd']:
    expect(f in got and is_psp_txd(open(os.path.join(out, f), 'rb').read()), f + ' not made')

# sizes: each texture its own size, halved or quartered (both sides), after
# the rounding to powers of two, and at most 512
def sizes(data, psp):
    out = []
    end = 12 + struct.unpack_from('<I', data, 4)[0]
    p = 12 + 12 + struct.unpack_from('<I', data, 16)[0]
    while p + 12 <= min(end, len(data)):
        cid, size = struct.unpack_from('<II', data, p)
        if cid == 0x15:
            st = p + 12 + 12      # the native texture's struct data
            out.append(struct.unpack_from('<HH', data, st + (76 if psp else 80)))
        p += 12 + size
    return out

def pow2(v):
    p = 1
    while p < v: p *= 2
    if p != v and p // 2 >= 1 and p // 2 >= v * 3 // 4: p //= 2
    return p

def is_ui(name):
    n = name.lower()
    return n.startswith(('loadsc', 'splash', 'mainsc', 'font', 'fronten', 'radar')) or 'btns' in n or \
        n in ('menu.txd', 'hud.txd', 'misc.txd', 'news.txd')

def expected(name, w, h):
    w, h = pow2(w), pow2(h)
    s = 2 if (is_ui(name) or name.lower() == 'colt45.txd') and shrink > 2 else shrink    # fonts, menus, the radar map, weapons (their icons): at most 2x smaller
    m = max(min(max(w, h) // s, 512), 1)
    while w > m or h > m:
        if w > 1: w //= 2
        if h > 1: h //= 2
    return (w, h)

# the GE format of each texture (4: 16 colours, 5: 256 colours)
def psms(data):
    out = []
    end = 12 + struct.unpack_from('<I', data, 4)[0]
    p = 12 + 12 + struct.unpack_from('<I', data, 16)[0]
    while p + 12 <= min(end, len(data)):
        cid, size = struct.unpack_from('<II', data, p)
        if cid == 0x15:
            out.append(data[p + 24 + 80])
        p += 12 + size
    return out

def check_sizes(src_data, out_data, what):
    name = what.split('/')[-1].split(' ')[-1]
    want = [expected(name, w, h) for w, h in sizes(src_data, False)]
    got = sizes(out_data, True)
    expect(got == want, '%s sizes %s, want %s' % (what, got[:4], want[:4]))

check_sizes(open(os.path.join(game, 'models/Fonts.txd'), 'rb').read(), open(os.path.join(out, 'models/Fonts.txd'), 'rb').read(), 'models/Fonts.txd')
check_sizes(open(os.path.join(game, 'txd/LOADSC0.TXD'), 'rb').read(), open(os.path.join(out, 'txd/LOADSC0.TXD'), 'rb').read(), 'txd/LOADSC0.TXD')
for f in ['txd/news.txd', 'models/HUD.TXD']:
    check_sizes(open(os.path.join(game, f), 'rb').read(), open(os.path.join(out, f), 'rb').read(), f)

src = readimg(os.path.join(game, 'models/gta3.dir'), os.path.join(game, 'models/gta3.img'))
dst = readimg(os.path.join(out, 'models/gta3.dir'), os.path.join(out, 'models/gta3.img'))
expect(list(src) == list(dst), 'gta3.img entries differ: %s' % list(dst))
for name in src:
    a, b = src[name], dst.get(name, b'')
    if name.endswith('.txd'):
        expect(is_psp_txd(b), 'gta3.img ' + name + ' not converted')
        check_sizes(a, b, 'gta3.img ' + name)
        if low and not is_ui(name) and name != 'colt45.txd':    # (the radar map's tiles keep 256, like the fonts; weapons too)
            expect(all(x == 4 for x in psms(b)), 'gta3.img ' + name + ' not all 16 colours: %s' % psms(b)[:8])
        else:
            expect(5 in psms(b), 'gta3.img ' + name + ' has no 256 colour texture: %s' % psms(b)[:8])
    elif name.endswith('.dff') and name != 'cutobj01.dff':
        if native:
            fa, fb = os.path.join(out, '..', 'a.dff'), os.path.join(out, '..', 'b.dff')
            open(fa, 'wb').write(a.rstrip(b'\0')); open(fb, 'wb').write(b)
            r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'checkdff.py'), fa, fb], capture_output=True, text=True)
            expect(r.returncode == 0 and '4 geometries converted, 1 kept' in r.stdout, 'gta3.img ' + name + ': ' + r.stdout.strip())
        else:
            expect(a == b, 'gta3.img ' + name + ' changed (models left as they were)')
    elif name.endswith('.col'):
        check_col(a.rstrip(b'\0'), b, 'gta3.img ' + name, '2 models compact, 1 kept')
    elif name.endswith('.ifp'):
        # (made ANPV)
        expect(same_padded(b, to_anpv(a)), 'gta3.img ' + name + ' not the ANPV of the original')
    else:
        expect(a == b, 'gta3.img ' + name + ' changed')

check_col(open(os.path.join(game, 'models/coll/weapons.col'), 'rb').read(),
          open(os.path.join(out, 'models/coll/weapons.col'), 'rb').read(), 'loose weapons.col', '2 models compact, 0 kept')
expect(open(os.path.join(game, 'models/coll/peds.col'), 'rb').read() == open(os.path.join(out, 'models/coll/peds.col'), 'rb').read(),
       'peds.col (not a collision file) changed')
la = open(os.path.join(game, 'models/generic/arrow.DFF'), 'rb').read()
lb = open(os.path.join(out, 'models/generic/arrow.DFF'), 'rb').read()
if native:
    r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'checkdff.py'),
                        os.path.join(game, 'models/generic/arrow.DFF'), os.path.join(out, 'models/generic/arrow.DFF')], capture_output=True, text=True)
    expect(r.returncode == 0 and '4 geometries converted, 1 kept' in r.stdout, 'loose arrow.DFF: ' + r.stdout.strip())
else:
    expect(la == lb, 'loose arrow.DFF changed (models left as they were)')

cs = readimg(os.path.join(game, 'anim/cuts.dir'), os.path.join(game, 'anim/cuts.img'))
cd = readimg(os.path.join(out, 'anim/cuts.dir'), os.path.join(out, 'anim/cuts.img'))
expect(cs['COL_1.DAT'] == cd['COL_1.DAT'], 'cuts.img COL_1.DAT changed')
def check_archived_dff(a, b, what):
    if native:
        fa, fb = os.path.join(out, '..', 'a.dff'), os.path.join(out, '..', 'b.dff')
        open(fa, 'wb').write(a.rstrip(b'\0')); open(fb, 'wb').write(b)
        r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'checkdff.py'), fa, fb], capture_output=True, text=True)
        expect(r.returncode == 0 and '4 geometries converted, 1 kept' in r.stdout, what + ': ' + r.stdout.strip())
    else:
        expect(a == b, what + ' changed (models left as they were)')
check_archived_dff(cs['CSPROP.DFF'], cd['CSPROP.DFF'], 'cuts.img CSPROP.DFF')
os_ = readimg(os.path.join(game, 'models/other.dir'), os.path.join(game, 'models/other.img'))
od = readimg(os.path.join(out, 'models/other.dir'), os.path.join(out, 'models/other.img'))
expect(list(os_) == list(od), 'other.img entries differ: %s' % list(od))
check_archived_dff(os_['extra.dff'], od['extra.dff'], 'other.img extra.dff')
ped_in = open(os.path.join(game, 'anim/ped.ifp'), 'rb').read()
ped_out = open(os.path.join(out, 'anim/ped.ifp'), 'rb').read()
expect(same_padded(cd['COL_1.IFP'], to_anpv(cs['COL_1.IFP'])), 'cuts.img COL_1.IFP not the ANPV of the original')
expect(ped_out == to_anpv(ped_in), 'anim/ped.ifp not the ANPV of the original')

# main.scm: copied as it is (the converter changes no script)
expect(open(os.path.join(out, 'data/main.scm'), 'rb').read() == open(os.path.join(game, 'data/main.scm'), 'rb').read(), 'main.scm changed')

if bad:
    print('FAIL (%s, textures 1/%d%s, sound %s):' % (target, shrink, ', 16 colours' if low else '', audio))
    for b in bad:
        print('  ' + b)
    sys.exit(1)
print('ok (%s, textures 1/%d%s, sound %s): %d files' % (target, shrink, ', 16 colours' if low else '', audio, len(got)))
