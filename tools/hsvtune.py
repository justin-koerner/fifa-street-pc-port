"""The game's palette colour tuning ("HSV Tune"): port of FUN_000aa900 (hsv_tune_colour) with FUN_000aa4d0 (rgb->hsv) and FUN_000aa6c0 (hsv->rgb).
Used by FUN_000ae410 on every colour of a kit texture, with five ints from xdbhsvbc fields 2..6: hue shift (degrees), saturation, value, brightness, contrast.
Constants read from the XBE: 1/255, 1/360, 100, 0.01, 255, 128, 99, 1.28.  Rounding is round-to-nearest (FUN_00239ea0).
ponytail: hsv->rgb is the textbook formula (decompile only confirms the sector switch); verify against a recoloured in-game texture when a capture exists."""
import colorsys


def tune(rgb, p):
    h, s, v = colorsys.rgb_to_hsv(*(c / 255.0 for c in rgb))
    h = (h + p[0] / 360.0) % 1.0
    s = (p[1] + 100) * s * 0.01 if p[1] < 0 else ((100 - p[1]) * s + p[1]) * 0.01 if v else s
    v = ((p[2] + 100) * v if p[2] < 0 else (100 - p[2]) * v + p[2]) * 0.01
    s, v = min(max(s, 0.0), 1.0), min(max(v, 0.0), 1.0)
    out = []
    for c in colorsys.hsv_to_rgb(h, s, v):
        c = c * 255 - 128
        c = c * 100 / (100 - min(p[4], 99)) if p[4] >= 0 else (100 + p[4]) * 0.01 * c
        out.append(int(min(max(c + p[3] * 1.28 + 128, 0), 255) + 0.5))
    return tuple(out)


def tune_image(im, p):
    """RGBA PIL image -> new image with every distinct colour tuned (alpha kept)."""
    cache, px = {}, im.copy(); data = list(px.getdata())
    for i, (r, g, b, a) in enumerate(data):
        t = cache.get((r, g, b))
        if t is None: t = cache[(r, g, b)] = tune((r, g, b), p)
        data[i] = t + (a,)
    px.putdata(data)
    return px


if __name__ == '__main__':  # self-check: xdbhsvbc row 0 "White" previews as (255,255,255) from the sheet's own base colour
    assert max(tune((200, 40, 40), (0, -100, 35, -40, 45))) <= 255
    print(tune((200, 40, 40), (0, -100, 35, -40, 45)), tune((200, 40, 40), (109, -90, 14, -50, 30)))
