"""EA sound bank (.abk, also the RAM*.mus music pieces: a 0x100-byte id header, then BNKl): `abk.py <file>` lists names
and sounds, `abk.py <file> <outprefix>` writes each sound as <outprefix>_NN.wav.
ABKC header (dwords, engine reader snd_bank_load 0x173e90): [8]/[9] offset/size of the BNKl sound block, [12]/[13]/[14]
the three relocation tables; table 3 = u32 n + n x {u32, u32 file offset of a name record, u32 kind}, name record =
u32 hash + 16-byte zero-padded (truncated) name.
BNKl: 'BNKl', u16 5, u16 n, u32 data start, u32 data size, then n self-relative u32 offsets at 0x14 (0 = empty slot)
to 'PT' headers: tag, length, big-endian value; 0x80 3, 0x82 channels (default 1), 0x84 rate (rarely present; without
it the engine plays the sound at 24000 Hz, seen in the port's sound log), 0x85 samples, 0x86/0x87 loop start/end,
0x88 offset of channel 0 data, 0x89 of channel 1 (channels are stored one after the other), 0xa0 codec: 0x14 Xbox ADPCM (36-byte blocks, 64 samples), 0x0a EA-XA (15-byte frames of 28
samples; a frame with header byte 0xee is 28 raw big-endian PCM samples after two history words).
Every Xbox ADPCM sound fills exactly the space up to the next one (135 of 140, the 5 others end the block)."""
import struct, sys, wave

STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
        118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
        1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
        6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
XA = [(0, 0), (240, 0), (460, -208), (392, -220)]
clip = lambda v: max(-32768, min(32767, v))


def xbox_adpcm(d, o, n):
    """Xbox ADPCM (as src/runtime/sound.c adpcm_block): per 36-byte block sample 0, step index, then 63 IMA codes."""
    out = []
    while len(out) < n:
        s, idx = struct.unpack_from('<hB', d, o)
        out.append(s)
        for i in range(63):
            code = d[o + 4 + i // 2] >> (4 * (i & 1)) & 15
            st = STEP[idx]; v = st >> 3
            if code & 1: v += st >> 2
            if code & 2: v += st >> 1
            if code & 4: v += st
            s = clip(s - v if code & 8 else s + v)
            idx = max(0, min(88, idx + (-1, -1, -1, -1, 2, 4, 6, 8)[code & 7]))
            out.append(s)
        o += 36
    return out[:n]


def ea_xa(d, o, n):
    out, h1, h2 = [], 0, 0
    while len(out) < n:
        b = d[o]
        if b == 0xee:
            out += [struct.unpack_from('>h', d, o + 5 + 2 * i)[0] for i in range(28)]; o += 61
            h1, h2 = out[-1], out[-2]
            continue
        c1, c2 = XA[b >> 4]; sh = 20 - (b & 15)
        for i in range(28):
            v = d[o + 1 + i // 2] >> (0 if i & 1 else 4) & 15
            s = clip(((v - 16 if v > 7 else v) << sh) + h1 * c1 + h2 * c2 + 0x80 >> 8)
            h2, h1 = h1, s; out.append(s)
        o += 15
    return out[:n]


def pt(b, o):
    h, p = {}, o + 4
    while b[p] != 0xff:
        if b[p] == 0xfd: p += 1; continue
        h[b[p]] = int.from_bytes(b[p + 2:p + 2 + b[p + 1]], 'big'); p += 2 + b[p + 1]
    return h


def names(d):
    t = struct.unpack_from('<I', d, 0x38)[0]
    recs = [struct.unpack_from('<3I', d, t + 4 + 12 * i) for i in range(struct.unpack_from('<I', d, t)[0])]
    return [(d[p + 4:p + 20].split(b'\0')[0].decode('latin-1'), k) for _, p, k in recs]


def sounds(d):
    """Yield (header dict, list of channels of samples) for each sound of the file's BNKl block."""
    a, size = (0x100, len(d) - 0x100) if d[0x100:0x104] == b'BNKl' else struct.unpack_from('<II', d, 0x20)
    if not size: return
    b = d[a:a + size]
    assert b[:4] == b'BNKl', 'no BNKl block'
    for i in range(struct.unpack_from('<H', b, 6)[0]):
        o = struct.unpack_from('<I', b, 0x14 + 4 * i)[0]
        if not o: continue
        h = pt(b, 0x14 + 4 * i + o)
        dec = xbox_adpcm if h[0xa0] == 0x14 else ea_xa
        yield h, [dec(b, h[0x88 + c], h[0x85]) for c in range(h.get(0x82, 1))]


if __name__ == '__main__':
    d = open(sys.argv[1], 'rb').read()
    if d[:4] == b'ABKC':
        for name, kind in names(d): print('name', kind & 0xff, name)
    for n, (h, chans) in enumerate(sounds(d)):
        rate = h.get(0x84, 24000)
        print('sound %d: %s, %d ch, %d samples, rate %s' % (n, 'xbox-adpcm' if h[0xa0] == 0x14 else 'ea-xa', len(chans), h[0x85], h.get(0x84, '-')))
        if len(sys.argv) > 2:
            w = wave.open('%s_%02d.wav' % (sys.argv[2], n), 'wb'); w.setnchannels(len(chans)); w.setsampwidth(2); w.setframerate(rate)
            w.writeframes(b''.join(struct.pack('<%dh' % len(chans), *f) for f in zip(*chans))); w.close()
