#!/usr/bin/env python3
"""Write a synthetic GTA VC .ifp (ANPK) animation block plus the expected
decoded keyframes, to test the PSP port's delta-compressed animations.

Layout follows what CAnimManager::LoadAnimFile reads: ANPK, INFO (numAnims +
block name), then per animation NAME, DGAN, INFO (numSequences), and per
sequence CPAN, ANIM (44 bytes: name[28], numFrames at +28, boneTag at +40)
and a KR00 / KRT0 / KRTS keyframe chunk. Quaternions in the file are the
inverse of what the game uses (the loader inverts them).

usage: mkifp.py out.ifp expected.txt [seed]
expected.txt: one line per sequence "S <anim> <seq> <numFrames> <hasTrans>",
then one line per frame "F t qx qy qz qw tx ty tz" in game convention,
with quaternion flips already removed (as the loaders do).
"""
import math, random, struct, sys

def chunk(ident, payload):
    pad = (-len(payload)) % 4
    return ident + struct.pack('<I', len(payload)) + payload + b'\0' * pad

def qmul(a, b):
    ax, ay, az, aw = a; bx, by, bz, bw = b
    return (aw*bx + ax*bw + ay*bz - az*by,
            aw*by - ax*bz + ay*bw + az*bx,
            aw*bz + ax*by - ay*bx + az*bw,
            aw*bw - ax*bx - ay*by - az*bz)

def axis_angle(ax, ang):
    n = math.sqrt(sum(c*c for c in ax)) or 1.0
    s = math.sin(ang/2)
    return (ax[0]/n*s, ax[1]/n*s, ax[2]/n*s, math.cos(ang/2))

def norm(q):
    n = math.sqrt(sum(c*c for c in q))
    return tuple(c/n for c in q)

def make_seq(rng, kind, n):
    """kind: rot (KR00), trans (KRT0), big (KRT0, translations > 127 m),
    scale (KRTS), still (constant), jump (sudden 170 degree turn)"""
    times, rots, trans = [], [], []
    t = 0.0
    q = norm(axis_angle((rng.uniform(-1,1), rng.uniform(-1,1), rng.uniform(-1,1)), rng.uniform(0, 2*math.pi)))
    axis = (rng.uniform(-1,1), rng.uniform(-1,1), rng.uniform(-1,1))
    speed = rng.uniform(0.5, 6.0)		# rad/s
    p = [rng.uniform(-3,3) for _ in range(3)]
    if kind == 'big':
        p = [rng.uniform(150, 900), rng.uniform(-900, -150), rng.uniform(0, 40)]
    v = [rng.uniform(-6,6) for _ in range(3)]
    for i in range(n):
        times.append(t)
        rots.append(q)
        trans.append(tuple(p))
        dt = 1/30.0
        if rng.random() < 0.08: dt = rng.uniform(0.2, 1.2)	# long gaps (>= 127/256 s)
        if rng.random() < 0.03: dt = 0.0					# duplicate time
        t += dt
        if kind != 'still':
            ang = speed*dt
            if kind == 'jump' and i == n//2: ang = math.radians(170)
            q = norm(qmul(axis_angle(axis, ang), q))
            if rng.random() < 0.2: q = tuple(-c for c in q)	# sign flip in the source data
            p = [p[k] + v[k]*dt for k in range(3)]
            if kind == 'big' and i == n//3: p[0] += 300		# teleport (> 128 m delta)
    return times, rots, trans

def main():
    out, exp = sys.argv[1], sys.argv[2]
    rng = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
    kinds = ['rot', 'trans', 'big', 'scale', 'still', 'jump']
    anims = []
    for a in range(5):
        seqs = []
        for s in range(6):
            kind = kinds[(a + s) % len(kinds)]
            n = rng.choice([1, 2, 3, 17, 60, 240])
            seqs.append(('seq%d_%s' % (s, kind), kind, rng.randint(0, 300)) + make_seq(rng, kind, n))
        anims.append(('anim%d' % a, seqs))

    body = b''
    for aname, seqs in anims:
        a = chunk(b'NAME', aname.encode() + b'\0')
        sbody = b''
        for sname, kind, bone, times, rots, trans in seqs:
            n = len(times)
            anim = sname.encode().ljust(28, b'\0') + struct.pack('<iiii', n, 0, n-1, bone)
            frames = b''
            for i in range(n):
                fq = (-rots[i][0], -rots[i][1], -rots[i][2], rots[i][3])	# file stores the inverse
                if kind in ('rot', 'still', 'jump'):
                    frames += struct.pack('<5f', *fq, times[i])
                elif kind == 'scale':
                    frames += struct.pack('<11f', *fq, *trans[i], 1.0, 1.0, 1.0, times[i])
                else:
                    frames += struct.pack('<8f', *fq, *trans[i], times[i])
            ident = b'KR00' if kind in ('rot', 'still', 'jump') else (b'KRTS' if kind == 'scale' else b'KRT0')
            sbody += chunk(b'CPAN', b'') + chunk(b'ANIM', anim) + ident + struct.pack('<I', len(frames)) + frames
        dgan_payload = chunk(b'INFO', struct.pack('<ii', len(seqs), 0)) + sbody
        a += b'DGAN' + struct.pack('<I', len(dgan_payload)) + dgan_payload
        body += a
    info = chunk(b'INFO', struct.pack('<i', len(anims)) + b'testblock\0')
    data = b'ANPK' + struct.pack('<I', len(info) + len(body)) + info + body
    open(out, 'wb').write(data)

    with open(exp, 'w') as f:
        for aname, seqs in anims:
            for sname, kind, bone, times, rots, trans in seqs:
                has_t = kind not in ('rot', 'still', 'jump')
                f.write('S %s %s %d %d %d\n' % (aname, sname, len(times), int(has_t), bone))
                last = None
                for i in range(len(times)):
                    q = rots[i]
                    if last is not None and sum(x*y for x, y in zip(last, q)) < 0:
                        q = tuple(-c for c in q)	# what RemoveQuaternionFlips does
                    last = q
                    f.write('F %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n' % ((times[i],) + q + trans[i]))

main()
