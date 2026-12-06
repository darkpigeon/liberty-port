#!/usr/bin/env python3
# Checks a model converted for the PSP's GE (utils/pspconv/modelconv.cpp,
# format in vendor/librw/src/psp/pspmodel.h) against the original .dff:
# every chunk but the geometries unchanged; each converted geometry's
# struct, mesh list and GE copy (vertices decoded and compared with the PC
# arrays, indices, per-mesh ranges and vertex alpha).
#   usage: checkdff.py original.dff converted.dff   (prints a summary, exit 1 on a problem)
import math, struct, sys

NATIVE = 0x01000000
PRELIT, NORMALS, TEXTURED, TEXTURED2 = 0x08, 0x10, 0x04, 0x80
GU_TRIANGLES, GU_TRIANGLE_STRIP = 3, 4

def chunks(d, p, end):
    out = []
    while p + 12 <= end:
        t, s, v = struct.unpack_from('<III', d, p)
        if t == 0 and s == 0:
            break
        out.append((t, p + 12, s, v))
        p += 12 + s
    return out

def find(cs, t):
    for c in cs:
        if c[0] == t:
            return c
    return None

def geometries(d):
    res, rest = [], []
    for t, p, s, v in chunks(d, 0, len(d)):
        if t != 0x10:
            rest.append(d[p - 12:p + s]); continue
        for t2, p2, s2, v2 in chunks(d, p, p + s):
            if t2 != 0x1A:
                rest.append(d[p2 - 12:p2 + s2]); continue
            for t3, p3, s3, v3 in chunks(d, p2, p2 + s2):
                if t3 == 0x0F:
                    res.append((p3, s3))
                else:
                    rest.append(d[p3 - 12:p3 + s3])
    return res, rest

def read_pc(d, p, s):
    cs = chunks(d, p, p + s)
    st = find(cs, 1)
    flags, ntri, nv, nmt = struct.unpack_from('<IIII', d, st[1])
    ver = st[3]
    q = st[1] + 16 + (12 if ((ver >> 14 & 0x3FF00) + 0x30000 | (ver >> 16 & 0x3F)) < 0x34000 else 0)
    nts = (flags >> 16) & 0xFF or (2 if flags & TEXTURED2 else 1 if flags & TEXTURED else 0)
    g = {'flags': flags, 'nv': nv, 'ntri': ntri, 'nmt': nmt, 'nts': nts}
    if not flags & NATIVE:
        if flags & PRELIT:
            g['col'] = [d[q + 4 * i:q + 4 * i + 4] for i in range(nv)]; q += 4 * nv
        g['uv'] = [struct.unpack_from('<ff', d, q + 8 * i) for i in range(nv)] if nts else None
        q += 8 * nv * nts + 8 * ntri
    g['spheres'] = []
    for m in range(nmt):
        g['spheres'].append(d[q:q + 16])
        hv, hn = struct.unpack_from('<II', d, q + 16); q += 24
        if hv:
            if m == 0: g['pos'] = [struct.unpack_from('<fff', d, q + 12 * i) for i in range(nv)]
            q += 12 * nv
        if hn:
            if m == 0: g['nrm'] = [struct.unpack_from('<fff', d, q + 12 * i) for i in range(nv)]
            q += 12 * nv
    g['matlist'] = d[find(cs, 8)[1] - 12:find(cs, 8)[1] + find(cs, 8)[2]]
    ext = find(cs, 3)
    g['ext'] = chunks(d, ext[1], ext[1] + ext[2])
    bm = find(g['ext'], 0x50E)
    mflags, nmesh, tot = struct.unpack_from('<III', d, bm[1])
    q, meshes = bm[1] + 12, []
    for i in range(nmesh):
        ni, mi = struct.unpack_from('<II', d, q); q += 8
        if not flags & NATIVE:
            idx = list(struct.unpack_from('<%dI' % ni, d, q)); q += 4 * ni
        else:
            idx = None
        meshes.append((ni, mi, idx))
    g['mesh'] = (mflags, nmesh, tot, meshes)
    return g

def pc_skin(d, c, nv):
    t, p, s, v = c
    nb, nu, mw = d[p], d[p + 1], d[p + 2]
    q = p + 4 + nu
    used = d[p + 4:p + 4 + nu]
    idx = [d[q + 4 * i:q + 4 * i + 4] for i in range(nv)]; q += 4 * nv
    w = [struct.unpack_from('<4f', d, q + 16 * i) for i in range(nv)]; q += 16 * nv
    inv = d[q:q + 64 * nb]
    return nb, nu, mw, used, idx, w, inv

def triangles(mesh_flags, idx):
    # the triangles the GE draws, in order (strips: degenerates skipped)
    out = []
    if mesh_flags == 1:
        for i in range(len(idx) - 2):
            a, b, c = idx[i], idx[i + 1], idx[i + 2]
            if a == b or b == c or a == c:
                continue
            out.append((b, a, c) if i & 1 else (a, b, c))
    else:
        out = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
    return out

def check_skinned(A, b, q, end, B, w, expect, worst):
    # NativeSkinHead, meshes, batches, indices, vertices (pspmodel.h)
    nm, nbt, ib, vb, ntv = struct.unpack_from('<5I', b, q); q += 20
    cpos, cuv, n16 = struct.unpack_from('<3B', b, q); q += 4
    step, cx, cy, cz, uo0, uo1, ur0, ur1 = struct.unpack_from('<8f', b, q); q += 32
    meshes = [struct.unpack_from('<4I', b, q + 16 * i) for i in range(nm)]; q += 16 * nm
    batches = []
    for i in range(nbt):
        bones = b[q:q + 8]
        nbones, strip = b[q + 8], b[q + 9]
        vt, voff, ioff, nidx = struct.unpack_from('<4I', b, q + 12)
        batches.append((bones, nbones, vt, voff, ioff, nidx, strip)); q += 28
    ibuf = b[q:q + ib]; q += ib
    vbuf = b[q:q + vb]; q += vb
    expect(q == end and ib % 4 == 0 and vb % 4 == 0, w + 'skinned sizes')
    # what the game's loader accepts (psppipe.cpp, readNativeSkinned): 8 bit
    # weights, as many as the bones (a batch of one bone has a weight count
    # of 0 in its vertex type: the PSP once refused those), the offsets
    for i, (bones, nbones, vt, voff, ioff, nidx, strip) in enumerate(batches):
        isz = 1 if (vt >> 11) & 3 == 1 else 2
        expect(1 <= nbones <= 8 and strip <= 1 and (vt >> 9) & 3 == 1 and ((vt >> 14) & 7) + 1 == nbones and
               ioff + nidx * isz <= ib and voff < vb and voff % 4 == 0 and ioff % 2 == 0,
               w + 'batch %d: the game would refuse it' % i)
    sk = find(A['ext'], 0x116)
    nb, nu, mw, used, sidx, sw, inv = pc_skin(A['raw'], sk, A['nv'])
    # the new skin chunk: platform, counts, used bones, the same matrices
    bs = find(B['ext'], 0x116)
    st = chunks(B['raw'], bs[1], bs[1] + bs[2])[0]
    plat2, b0, b1, b2 = struct.unpack_from('<I3B', B['raw'], st[1])
    up = (b1 + 3) // 4 * 4
    expect(plat2 == 10 and (b0, b1, b2) == (nb, nu, mw) and B['raw'][st[1] + 8:st[1] + 8 + b1] == used and
           B['raw'][st[1] + 8 + up:st[1] + 8 + up + 64 * nb] == inv and st[2] == 8 + up + 64 * nb, w + 'skin chunk')
    scale = step * 32768 if cpos else 1.0
    ma = A['mesh']
    ntri_total = 0
    strips_used = [0, 0, sum(1 for x in batches if x[1] == 1)]
    vdecoded = 0
    for mi, (mat, first, count, valpha) in enumerate(meshes):
        expect(mat == ma[3][mi][1], w + 'mesh %d material' % mi)
        # (triangles with two corners in the same place draw nothing: left out on both sides)
        def flat(ps):
            return ps[0] == ps[1] or ps[1] == ps[2] or ps[0] == ps[2]
        want = [t for t in triangles(ma[0], ma[3][mi][2]) if not flat([A['pos'][v] for v in t])]
        got = []
        alpha = False
        for bi in range(first, first + count):
            bones, nbones, vt, voff, ioff, nidx, strip = batches[bi]
            expect(strip in (0, 1), w + 'batch %d strip flag' % bi)
            strips_used[0] += strip; strips_used[1] += 1
            expect(1 <= nbones <= 8 and ((vt >> 14) & 7) + 1 == nbones, w + 'batch %d weights' % bi)
            expect((vt >> 11 & 3) == 1, w + 'batch %d 8 bit indices' % bi)
            expect((vt >> 7 & 3) == (2 if cpos else 3) and (vt & 3) == ((2 if cuv else 3) if A['nts'] else 0), w + 'batch %d formats' % bi)
            expect((vt >> 5 & 3) == ((2 if n16 else 1) if A['flags'] & NORMALS else 0), w + 'batch %d normal format' % bi)
            # the layout the GE works out from the vertex type
            off = nbones; big = 1; offUV = offC = offN = -1
            if vt & 3:
                sz = 2 if (vt & 3) == 2 else 4; off = (off + sz - 1) // sz * sz; offUV = off; off += 2 * sz; big = max(big, sz)
            if (vt >> 2 & 7) == 7:
                off = (off + 3) // 4 * 4; offC = off; off += 4; big = 4
            if (vt >> 5 & 3) == 1:
                offN = off; off += 3
            elif (vt >> 5 & 3) == 2:
                off = (off + 1) // 2 * 2; offN = off; off += 6; big = max(big, 2)
            psz = 2 if (vt >> 7 & 3) == 2 else 4
            off = (off + psz - 1) // psz * psz; offP = off; off += 3 * psz; big = max(big, psz)
            stride = (off + big - 1) // big * big
            loc = list(ibuf[ioff:ioff + nidx])
            expect((strip or nidx % 3 == 0) and max(loc) < 256, w + 'batch %d indices' % bi)
            nverts = max(loc) + 1
            expect(voff % 4 == 0 and voff + nverts * stride <= vb, w + 'batch %d vertices' % bi)
            vdecoded += nverts
            def vert(li):
                v = vbuf[voff + li * stride:voff + (li + 1) * stride]
                wts = {}
                tot = 0
                for k in range(nbones):
                    if v[k]:
                        wts[bones[k]] = wts.get(bones[k], 0) + v[k] / 128.0; tot += v[k]
                expect(tot == 128, w + 'batch %d weights add up to %d' % (bi, tot))
                if cpos:
                    p = tuple(c + qv * step for c, qv in zip((cx, cy, cz), struct.unpack_from('<3h', v, offP)))
                else:
                    p = struct.unpack_from('<3f', v, offP)
                d = {'p': p, 'w': wts}
                if offUV >= 0:
                    if cuv:
                        qu, qv = struct.unpack_from('<2H', v, offUV)
                        d['uv'] = (uo0 + qu / 32767.0 * ur0, uo1 + qv / 32767.0 * ur1)
                    else:
                        d['uv'] = struct.unpack_from('<2f', v, offUV)
                if offC >= 0:
                    d['c'] = v[offC:offC + 4]
                if offN >= 0:
                    if n16:
                        d['n'] = tuple(x / 32767.0 * scale for x in struct.unpack_from('<3h', v, offN))
                    else:
                        d['n'] = tuple(x / 127.0 * scale for x in struct.unpack_from('<3b', v, offN))
                return d
            for t in triangles(1 if strip else 0, loc):
                tv = tuple(vert(li) for li in t)
                if not flat([gv['p'] for gv in tv]):
                    got.append(tv)
        expect(len(got) == len(want), w + 'mesh %d: %d triangles, wanted %d' % (mi, len(got), len(want)))
        ntri_total += len(got)
        # the converter sorts a mesh's triangles by their bones: each one
        # drawn is matched with one of the PC model's with the same corners
        def qpos(p):
            return tuple(math.floor(x * 64 + 0.5) for x in p)	# (coarse: a miss is searched for below)
        def problems(gv, ov, wst):
            out = []
            e = max(abs(x - y) for x, y in zip(gv['p'], A['pos'][ov])); wst[0] = max(wst[0], e)
            if e > (step * 0.5001 + 1e-6 if cpos else 0): out.append('position off by %g' % e)
            if 'uv' in gv:
                e = max(abs(x - y) for x, y in zip(gv['uv'], A['uv'][ov])); wst[1] = max(wst[1], e)
                if e > (max(ur0, ur1) / 32767.0 * 0.5001 + 1e-6 if cuv else 0): out.append('UV off by %g' % e)
            if 'c' in gv and gv['c'] != A['col'][ov]:
                out.append('colour')
            if 'n' in gv:
                e = max(abs(x - y) for x, y in zip(gv['n'], A['nrm'][ov])); wst[2] = max(wst[2], e)
                if e > scale * (1.0 / 32767 if n16 else 1.0 / 127) * 1.01 + 1e-6: out.append('normal off by %g' % e)
            # the weights: the PC's, added up per bone and made to add up to 1
            ws, ib4 = sw[ov], sidx[ov]
            tot = sum(x for x in ws if x > 0) or 1
            pcw = {}
            for k in range(4):
                if ws[k] > 0:
                    pcw[ib4[k]] = pcw.get(ib4[k], 0) + ws[k] / tot
            e = max(abs(gv['w'].get(k, 0) - pcw.get(k, 0)) for k in set(pcw) | set(gv['w'])); wst[3] = max(wst[3], e)
            if e > 3.0 / 128: out.append('weights off by %g' % e)
            return out
        # (a strip may start a triangle at another corner: same triangle, same winding)
        def rkey(ps):
            k = [qpos(p) for p in ps]
            return min(tuple(k[r:] + k[:r]) for r in range(3))
        pool = {}
        for t in want:
            pool.setdefault(rkey([A['pos'][v] for v in t]), []).append(t)
        for ti, gt in enumerate(got):
            def search(cands):
                for ci, t0 in enumerate(cands):
                    for r in range(3):
                        t = t0[r:] + t0[:r]
                        wst = [0, 0, 0, 0]
                        errs = [x for gv, ov in zip(gt, t) for x in problems(gv, ov, wst)]
                        if not errs:
                            for k in range(4): worst[k] = max(worst[k], wst[k])
                            return ci, None
                        first = errs
                return None, (first if cands else None)
            cands = pool.get(rkey([gv['p'] for gv in gt]), [])
            found, first = search(cands)
            if found is None:
                # a corner by a rounding edge, or tiny triangles whose corners
                # round alike: the PC ones with these corners, wherever they went
                for l in pool.values():
                    if l is cands or not any(any(all(max(abs(a - b) for a, b in zip(gv['p'], A['pos'][v])) < 0.001
                                               for gv, v in zip(gt, t[r:] + t[:r])) for r in range(3)) for t in l):
                        continue
                    f, e = search(l)
                    if f is not None:
                        cands, found = l, f
                        break
                    first = first or e
            if found is None:
                expect(False, w + 'mesh %d tri %d: %s' % (mi, ti, '; '.join(first) if first else 'no PC triangle with these corners'))
            else:
                if 'c' in gt[0]:
                    alpha = alpha or any(gv['c'][3] != 255 for gv in gt)
                cands.pop(found)
        expect(bool(valpha) == alpha or not got, w + 'mesh %d vertex alpha' % mi)
    return ntri_total, vdecoded, strips_used

def main(orig_path, conv_path):
    a, b = open(orig_path, 'rb').read(), open(conv_path, 'rb').read()
    ga, ra = geometries(a)
    gb, rb = geometries(b)
    bad = []
    def expect(c, w):
        if not c: bad.append(w)
    expect(ra == rb, 'chunks other than the geometries changed')
    expect(len(ga) == len(gb), 'geometry count %d -> %d' % (len(ga), len(gb)))
    conv = kept = 0
    skinned_info = []
    for gi, ((pa, sa), (pb, sb)) in enumerate(zip(ga, gb)):
        A, B = read_pc(a, pa, sa), read_pc(b, pb, sb)
        A['raw'], B['raw'] = a, b
        if not B['flags'] & NATIVE:
            expect(a[pa:pa + sa] == b[pb:pb + sb], 'geometry %d kept but changed' % gi)
            kept += 1; continue
        conv += 1
        w = 'geometry %d: ' % gi
        expect(B['flags'] == A['flags'] | NATIVE and B['nv'] == A['nv'] and B['nmt'] == A['nmt'], w + 'struct counts/flags')
        expect(B['spheres'] == A['spheres'], w + 'bounding spheres')
        expect(B['matlist'] == A['matlist'], w + 'material list changed')
        other_a = [a[p - 12:p + s] for t, p, s, v in A['ext'] if t not in (0x50E, 0x253F2F9, 0x116)]
        other_b = [b[p - 12:p + s] for t, p, s, v in B['ext'] if t not in (0x50E, 0x510, 0x116)]
        expect((find(A['ext'], 0x116) is None) == (find(B['ext'], 0x116) is None), w + 'skin chunk')
        expect(other_a == other_b, w + 'other extension chunks changed')
        ma, mb = A['mesh'], B['mesh']
        expect(ma[:3] == mb[:3] and [(n, m) for n, m, _ in ma[3]] == [(n, m) for n, m, _ in mb[3]], w + 'mesh list')
        nd = find(B['ext'], 0x510)
        st = chunks(b, nd[1], nd[1] + nd[2])[0]
        q = st[1]
        plat, ver = struct.unpack_from('<II', b, q); q += 8
        if find(A['ext'], 0x116):
            expect(plat == 10 and ver == 2, w + 'platform/version (skinned)')
            worst = [0, 0, 0, 0]
            nt, nvd, su = check_skinned(A, b, q, st[1] + st[2], B, w, expect, worst)
            skinned_info.append('%d triangles, %d->%d vertices, %d of %d batches strips (%d of one bone), worst pos %.4g uv %.4g normal %.4g weight %.4g' % (nt, A['nv'], nvd, su[0], su[1], su[2], *worst))
            continue
        prim, vtype, stride, nv, ni, nm = struct.unpack_from('<6I', b, q); q += 24
        offUV, offCol, offNrm, offPos, cpos, cuv = struct.unpack_from('<4b2B', b, q); q += 8
        step, cx, cy, cz, uo0, uo1, ur0, ur1 = struct.unpack_from('<8f', b, q); q += 32
        expect(plat == 10 and ver == 1, w + 'platform/version')
        expect(prim == (GU_TRIANGLE_STRIP if ma[0] == 1 else GU_TRIANGLES), w + 'primitive type')
        expect(nv == A['nv'] and ni == ma[2] and nm == ma[1], w + 'native counts')
        meshes = [struct.unpack_from('<6I', b, q + 24 * i) for i in range(nm)]; q += 24 * nm
        idx = list(struct.unpack_from('<%dH' % ni, b, q)); q += (ni * 2 + 3) // 4 * 4
        verts = b[q:q + nv * stride]
        expect(len(verts) == nv * stride and q + nv * stride == st[1] + st[2], w + 'sizes')
        off = 0
        for i, (mat, mn, mcount, mni, mio, valpha) in enumerate(meshes):
            orig = ma[3][i][2]
            expect(mat == ma[3][i][1] and mni == len(orig) and mio == off, w + 'mesh %d info' % i)
            expect(idx[mio:mio + mni] == orig, w + 'mesh %d indices' % i)
            if orig:
                expect(mn == min(orig) and mcount == max(orig) - min(orig) + 1, w + 'mesh %d range' % i)
                if 'col' in A:
                    va = any(A['col'][mn + j][3] != 255 for j in range(mcount))
                    expect(bool(valpha) == va, w + 'mesh %d vertex alpha' % i)
            off += mni
        # layout: what the GE reads
        expect((vtype & (3 << 7)) == ((2 if cpos else 3) << 7), w + 'position format bits')
        expect(not cpos or not (A['flags'] & NORMALS), w + 'compact positions with normals')
        worst = [0, 0, 0, 0]
        for i in range(nv):
            v = verts[i * stride:(i + 1) * stride]
            if cpos:
                p = [c + qv * step for c, qv in zip((cx, cy, cz), struct.unpack_from('<3h', v, offPos))]
                tol = step * 0.5001 + 1e-6
            else:
                p = struct.unpack_from('<3f', v, offPos); tol = 0
            e = max(abs(x - y) for x, y in zip(p, A['pos'][i]))
            worst[0] = max(worst[0], e)
            expect(e <= tol, w + 'vertex %d position off by %g' % (i, e))
            if offUV >= 0:
                if cuv:
                    qu, qv = struct.unpack_from('<2H', v, offUV)
                    uv = (uo0 + qu / 32767.0 * ur0, uo1 + qv / 32767.0 * ur1)
                    tu = max(ur0, ur1) / 32767.0 * 0.5001 + 1e-6
                else:
                    uv = struct.unpack_from('<2f', v, offUV); tu = 0
                e = max(abs(uv[0] - A['uv'][i][0]), abs(uv[1] - A['uv'][i][1]))
                worst[1] = max(worst[1], e)
                expect(e <= tu, w + 'vertex %d UV off by %g' % (i, e))
            if offCol >= 0:
                expect(v[offCol:offCol + 4] == A['col'][i], w + 'vertex %d colour' % i)
            if offNrm >= 0:
                n = struct.unpack_from('<3b', v, offNrm)
                e = max(abs(qn - f * 127) for qn, f in zip(n, A['nrm'][i]))
                worst[2] = max(worst[2], e)
                expect(e < 1.0001, w + 'vertex %d normal' % i)
        if len(bad) > 20:
            break
    print('%s: %d -> %d bytes (%d%%), %d geometries converted, %d kept%s' % (
        conv_path.split('/')[-1], len(a), len(b), 100 * len(b) // max(len(a), 1), conv, kept,
        '' if bad else ', all checks passed'))
    for x in skinned_info:
        print('  skinned: ' + x)
    for x in bad[:20]:
        print('  FAIL ' + x)
    return 1 if bad else 0

sys.exit(main(sys.argv[1], sys.argv[2]))
