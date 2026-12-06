"""Decode an EA 'SCHl' stream (.ast, Xbox) to WAV: schl.py <in.ast> <out.wav> [rate].
Layout (verified on fe_sfx/cctrl/eng_pl headers): 'SCHl' u32 size (LE), 'PT' 07 00 platform tag, then tag/len/value elements
(0x82 channels, 0x84 sample rate, 0x85 sample count?; others unknown), then 'SCCl', then 'SCDl' blocks {tag, u32 size, u32 samples, s16 c1, s16 c2, pieces}.
Pieces are EA-XA ADPCM (15 bytes = 28 mono samples; stereo pieces 30 bytes, unverified). Rate defaults to 22050 when the header has none (unverified)."""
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
                if ch == 1:
                    b = d[q]; q += 1
                    # ponytail: mono piece layout is the best-fitting guess (smoothest output), not proven; upgrade by checking against a known-good decode
                    c1, c2, sh = T[b & 15], T[(b & 15) + 4], 12 + (b >> 4)
                    for i in range(28):
                        v = d[q + i // 2]; v = s4(v >> 4 if i % 2 == 0 else v & 15)
                        s = clip(((v << sh) + cur[0] * c1 + prev[0] * c2 + 0x80) >> 8)
                        prev[0], cur[0] = cur[0], s; out[0].append(s)
                    q += 14
                else:
                    b, sb = d[q], d[q + 1]; q += 2
                    co = [(T[b >> 4], T[(b >> 4) + 4]), (T[b & 15], T[(b & 15) + 4])]
                    sh = [20 - (sb >> 4), 20 - (sb & 15)]
                    for i in range(28):
                        v = d[q + i]
                        for c, nib in ((0, v >> 4), (1, v & 15)):
                            s = clip(((s4(nib) << sh[c]) + cur[c] * co[c][0] + prev[c] * co[c][1] + 0x80) >> 8)
                            prev[c], cur[c] = cur[c], s; out[c].append(s)
                    q += 28
        p += size
    return h, out

if __name__ == '__main__':
    d = open(sys.argv[1], 'rb').read()
    h, out = decode(d)
    rate = int(sys.argv[3]) if len(sys.argv) > 3 else h.get(0x84, 22050)
    w = wave.open(sys.argv[2], 'wb'); w.setnchannels(len(out)); w.setsampwidth(2); w.setframerate(rate)
    w.writeframes(b''.join(struct.pack('<' + 'h' * len(out), *fr) for fr in zip(*out))); w.close()
    print(h, len(out[0]), 'samples/channel at', rate)
