# SFX.ADP (utils/pspconv/sfxconv.cpp) against the SFX.SDT and SFX.RAW it was
# made from: the header, every sample where the game expects it (SDT order,
# sfxaBytes each), and decoded the way the game's mixer does
# (src/audio/sfxadpcm.h) close to the original.
# usage: checksfx.py SFX.SDT SFX.RAW SFX.ADP
import math, struct, sys

BLOCK, BYTES = 128, 68
STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
         50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
         253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
         1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
         3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
         12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]

def nbytes(n):
    return (n + BLOCK - 1) // BLOCK * BYTES

def decode(blk):
    pred = struct.unpack_from('<h', blk, 0)[0]
    idx = min(blk[2], 88)
    out = [pred]
    for i in range(1, BLOCK):
        k = i - 1
        nib = (blk[4 + (k >> 1)] >> ((k & 1) * 4)) & 15
        step = STEPS[idx]
        diff = step >> 3
        if nib & 1: diff += step >> 2
        if nib & 2: diff += step >> 1
        if nib & 4: diff += step
        pred = pred - diff if nib & 8 else pred + diff
        pred = max(-32768, min(32767, pred))
        idx = max(0, min(88, idx + INDEX[nib]))
        out.append(pred)
    return out

sdt, raw, adp = (open(p, 'rb').read() for p in sys.argv[1:4])
fail = []
magic, ver, bs, bb, n, sdtsize, rawsize, datasize = struct.unpack_from('<8I', adp, 0)
if (magic, ver, bs, bb) != (0x41584653, 1, BLOCK, BYTES): fail.append('header %x %d %d %d' % (magic, ver, bs, bb))
if n != len(sdt) // 20 or sdtsize != len(sdt) or rawsize != len(raw) or datasize != len(adp) - 32:
    fail.append('sizes in the header: %d samples, %d %d %d' % (n, sdtsize, rawsize, datasize))
at = 32
for i in range(len(sdt) // 20):
    off, size = struct.unpack_from('<II', sdt, i * 20)
    m = size // 2
    pcm = struct.unpack_from('<%dh' % m, raw, off)
    dec = []
    for b in range(nbytes(m) // BYTES):
        dec += decode(adp[at + b * BYTES: at + (b + 1) * BYTES])
    dec = dec[:m]
    if m:
        sig = sum(x * x for x in pcm) or 1
        err = sum((a - b) ** 2 for a, b in zip(pcm, dec))
        snr = 10 * math.log10(sig / err) if err else 99
        if snr < 10 or dec[0] != pcm[0]:
            fail.append('sample %d: %.1f dB, first %d vs %d' % (i, snr, dec[0], pcm[0]))
    at += nbytes(m)
if at != len(adp): fail.append('%d bytes of samples, file has %d' % (at, len(adp)))
if fail:
    print('; '.join(fail)); sys.exit(1)
print('ok: %d samples' % n)
