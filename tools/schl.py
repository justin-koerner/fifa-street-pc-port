"""Decode an EA 'SCHl' stream (.ast, Xbox) to WAV: schl.py <in.ast> <out.wav> [rate].
Layout (verified on fe_sfx/cctrl/eng_pl headers): 'SCHl' u32 size (LE), 'PT' 07 00 platform tag, then tag/len/value elements
(0x82 channels, 0x84 sample rate, 0x85 sample count?; others unknown), then 'SCCl', then 'SCDl' blocks {tag, u32 size, u32 samples, s16 c1, s16 c2, pieces}.
Pieces are EA-XA ADPCM: 15 bytes = 1 header byte (high nibble = filter index, low nibble = 20 - shift) + 14 nibble bytes = 28 samples, one piece per channel in turn. Chosen by smoothness against the alternatives (speech streams roughness 0.27 vs 0.44-0.49 for the other layouts, stereo channels symmetric); not compared with a reference decoder. Rate defaults to 22050 when the header has none (unverified)."""
import struct, sys, wave

T = [0, 240, 460, 392, 0, 0, -208, -220, 0, 1, 3, 4, 7, 8, 10, 11, 0, -1, -3, -4]
s4 = lambda v: v - 16 if v > 7 else v
clip = lambda v: max(-32768, min(32767, v))

def header(d):
    hdr = {}
    end = struct.unpack_from('<I', d, 4)[0]
    p = d.index(bytes([0xfd]), 8, end) + 1  # elements after the 0xfd marker: tag, length, big-endian value
    while p < end - 2 and d[p] != 0xff and d[p] >= 0x80 and d[p] < 0x9c:
        n = d[p + 1]
        hdr[d[p]] = int.from_bytes(d[p + 2:p + 2 + n], 'big'); p += 2 + n
    return hdr

def decode(d):
    h = header(d)
    ch = h.get(0x82, 1)
    out = [[] for _ in range(ch)]
    p = struct.unpack_from('<I', d, 4)[0]
    cur = [0] * ch; prev = [0] * ch
    while p + 8 <= len(d):
        tag, size = d[p:p + 4], struct.unpack_from('<I', d, p + 4)[0]
        if size < 8: break
        if tag == b'SCDl':
            n = struct.unpack_from('<I', d, p + 8)[0]
            q = p + 12
            for c in range(ch):
                cur[c], prev[c] = struct.unpack_from('<hh', d, q); q += 4
            for _ in range((n + 27) // 28):
                for c in range(ch):  # one 15-byte EA-XA piece per channel and 28 samples
                    b = d[q]; q += 1
                    c1, c2, sh = T[b >> 4], T[(b >> 4) + 4], 20 - (b & 15)
                    for i in range(28):
                        v = d[q + i // 2]; v = s4(v >> 4 if i % 2 == 0 else v & 15)
                        s = clip(((v << sh) + cur[c] * c1 + prev[c] * c2 + 0x80) >> 8)
                        prev[c], cur[c] = cur[c], s; out[c].append(s)
                    q += 14
        p += size
    return h, out

def split(d):
    """An .ast file concatenates several streams; yield the byte range of each (they start with 'SCHl' at 0x40-aligned... offsets found by scanning for the tag + 'PT')."""
    at = [i for i in range(0, len(d) - 10, 4) if d[i:i + 4] == b'SCHl' and d[i + 8:i + 10] == b'PT']
    return [d[a:b] for a, b in zip(at, at[1:] + [len(d)])]

if __name__ == '__main__':
    if len(sys.argv) > 3 and sys.argv[3] == 'split':  # schl.py in.ast outprefix split -> outprefix_NNN.wav per stream
        for n, sd in enumerate(split(open(sys.argv[1], 'rb').read())):
            h, out = decode(sd)
            w = wave.open('%s_%03d.wav' % (sys.argv[2], n), 'wb'); w.setnchannels(len(out)); w.setsampwidth(2); w.setframerate(h.get(0x84, 22050))
            w.writeframes(b''.join(struct.pack('<' + 'h' * len(out), *fr) for fr in zip(*out))); w.close()
        sys.exit()
    d = open(sys.argv[1], 'rb').read()
    h, out = decode(d)
    rate = int(sys.argv[3]) if len(sys.argv) > 3 else h.get(0x84, 22050)
    w = wave.open(sys.argv[2], 'wb'); w.setnchannels(len(out)); w.setsampwidth(2); w.setframerate(rate)
    w.writeframes(b''.join(struct.pack('<' + 'h' * len(out), *fr) for fr in zip(*out))); w.close()
    print(h, len(out[0]), 'samples/channel at', rate)
