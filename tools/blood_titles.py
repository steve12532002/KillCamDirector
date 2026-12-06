# Animated blood titles: a sprite sheet of frames in which the drips run down the letters and drops fall.
import sys, numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage as nd

def noise(h, w, scale, rng, octaves=4):
    out = np.zeros((h, w), np.float32); amp = 1.0; tot = 0
    for o in range(octaves):
        s = max(2, int(scale / (2 ** o)))
        small = rng.random((h // s + 2, w // s + 2)).astype(np.float32)
        big = np.array(Image.fromarray((small * 255).astype(np.uint8)).resize((w + s * 2, h + s * 2), Image.BICUBIC), np.float32)[:h, :w] / 255
        out += big * amp; tot += amp; amp *= 0.5
    return out / tot

def build(text, font_path, font_index, W, H, size, seed, tracking=0, yoff=0, rate=0.035, wscale=1.0, clusters=14, clear=40, zone=1.0, rough=1.0):
    rng = np.random.default_rng(seed)
    f = ImageFont.truetype(font_path, size, index=font_index)
    m = Image.new('L', (W, H), 0); d = ImageDraw.Draw(m)
    widths = [d.textbbox((0, 0), ch, font=f) for ch in text]
    total = sum(b[2] - b[0] for b in widths) + tracking * (len(text) - 1)
    bb = d.textbbox((0, 0), text, font=f)
    x = (W - total) / 2; y = (H - (bb[3] - bb[1])) / 2 - bb[1] + yoff
    for ch, b in zip(text, widths):
        d.text((x - b[0], y), ch, font=f, fill=255); x += (b[2] - b[0]) + tracking
    mask = np.array(m, np.float32) / 255
    dx = (noise(H, W, 40, rng) - 0.5) * 10 * rough; dy = (noise(H, W, 40, rng) - 0.5) * 10 * rough
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    mask = nd.map_coordinates(mask, [yy + dy, xx + dx], order=1)
    grunge = noise(H, W, 12, rng, 3)
    edge = np.clip(nd.uniform_filter(mask, 9) * (1 - nd.uniform_filter(mask, 9)) * 4, 0, 1)
    mask = np.clip(mask - edge * (grunge > 0.62) * 0.9 * rough, 0, 1)
    solid = mask > 0.5
    below = np.zeros_like(solid); below[:-1] = solid[:-1] & ~solid[1:]
    under = np.zeros_like(solid)
    for k in range(1, clear):
        under[:-k] |= solid[k:]
    below &= ~under
    rows = np.nonzero(solid.any(axis=1))[0]; top, bot = rows[0], rows[-1]
    below[: int(bot - (bot - top) * zone)] = False
    ys, xs = np.nonzero(below)
    drips = []
    for i in rng.choice(len(xs), size=min(int(len(xs) * rate), len(xs)), replace=False):
        x0, y0 = xs[i], ys[i]
        wdt = rng.uniform(2.5, 7.5) * size / 300 * wscale
        L = min(rng.gamma(1.6, H * 0.06), H - y0 - wdt * 3 - 4)
        if L < 6: continue
        delay = rng.uniform(0.0, 0.35); dur = rng.uniform(0.45, 0.9)
        falls = rng.random() < 0.35  # a drop lets go at the end and falls
        drips.append((x0, y0, wdt, L, delay, dur, falls, i))
    ys2, xs2 = np.nonzero(solid); spl = []
    for c in range(clusters):
        k = rng.integers(len(xs2)); cx, cy = xs2[k], ys2[k]
        ang = rng.uniform(0, 2 * np.pi); spread = rng.uniform(0.3, 0.9)
        for j in range(rng.integers(15, 45)):
            a = ang + rng.normal(0, spread); dist = rng.gamma(2.0, size * 0.12)
            r = max(0.8, rng.gamma(1.3, 2.2) * size / 300 * (1 - min(dist / (size * 1.2), 0.85)))
            spl.append((cx, cy, np.cos(a) * dist, np.sin(a) * dist, r, rng.uniform(1, 2.2)))
    tex = noise(H, W, 6, rng, 3)
    return dict(W=W, H=H, size=size, mask=mask, drips=drips, spl=spl, tex=tex)

def frame(g, p):
    W, H, size = g['W'], g['H'], g['size']
    drip = Image.new('L', (W, H), 0); dd = ImageDraw.Draw(drip)
    for (x0, y0, wdt, L, delay, dur, falls, i) in g['drips']:
        q = np.clip((p - delay) / dur, 0, 1)
        q = 1 - (1 - q) ** 2  # runs fast, then slows
        Lq = L * q
        if Lq < 1: continue
        for k in range(int(Lq)):
            t = k / max(1, L)
            r = wdt * (1 - 0.45 * t) + 0.6
            xk = x0 + np.sin(k * 0.05 + i) * 1.2
            dd.ellipse([xk - r, y0 + k - r, xk + r, y0 + k + r], fill=255)
        rb = wdt * (0.9 + 0.45 * q)
        dd.ellipse([x0 - rb, y0 + Lq - rb, x0 + rb, y0 + Lq + rb * 1.25], fill=255)
        if falls and p > delay + dur:
            # a drop falls away, accelerating, and leaves the picture
            ft = (p - delay - dur)
            fy = y0 + L + rb * 2 + 900 * ft * ft * (size / 300)
            rr = rb * 0.8
            if fy < H - rr:
                dd.ellipse([x0 - rr, fy - rr * 1.3, x0 + rr, fy + rr], fill=255)
    sp = Image.new('L', (W, H), 0); sd = ImageDraw.Draw(sp)
    burst = 1 - (1 - np.clip(p / 0.12, 0, 1)) ** 3  # splatter flies out in the first moment
    for (cx, cy, ox, oy, r, el) in g['spl']:
        px, py = cx + ox * burst, cy + oy * burst
        if 0 < px < W and 0 < py < H:
            sd.ellipse([px - r * el, py - r, px + r * el, py + r], fill=255)
    mask = g['mask']
    blood = np.maximum(mask, np.maximum(np.array(drip, np.float32) / 255, np.array(sp, np.float32) / 255 * 0.95))
    blood = nd.gaussian_filter(blood, 0.7)
    blood = np.clip((blood - 0.35) * 3.0, 0, 1)
    blood = np.maximum(blood, (mask > 0.5) * 1.0)
    hgt = nd.gaussian_filter(blood, 3.0)
    gy, gx = np.gradient(hgt)
    light = np.array([-0.5, -0.8, 0.6]); light /= np.linalg.norm(light)
    nx, ny, nz = -gx * 18, -gy * 18, np.ones_like(gx)
    nl = np.sqrt(nx ** 2 + ny ** 2 + nz ** 2)
    diff = np.clip((nx * light[0] + ny * light[1] + nz * light[2]) / nl, 0, 1)
    hx, hy, hz = light[0], light[1], light[2] + 1; hn = np.sqrt(hx ** 2 + hy ** 2 + hz ** 2)
    spec = np.clip((nx * hx + ny * hy + nz * hz) / (nl * hn), 0, 1) ** 40
    depth = np.clip(nd.distance_transform_edt(blood > 0.5) / (size * 0.05), 0, 1)
    base_dark = np.array([45, 0, 2], np.float32); base_mid = np.array([140, 4, 6], np.float32); base_hi = np.array([205, 20, 14], np.float32)
    k = np.clip(diff * 0.8 + g['tex'] * 0.25 - 0.1, 0, 1)[..., None]
    col = base_dark * (1 - k) + base_mid * k
    col = col + (base_hi - base_mid) * (np.clip(depth * diff - 0.5, 0, 1) * 1.2)[..., None]
    col = np.clip(col + np.array([255, 190, 180], np.float32) * (spec * 0.85)[..., None], 0, 255)
    sh = nd.gaussian_filter(nd.shift(blood, (size * 0.02, size * 0.015), order=0), size * 0.025)
    a = blood + np.clip(sh * 0.85, 0, 1) * (1 - blood)
    rgb = (col * blood[..., None]) / np.maximum(a, 1e-4)[..., None]
    return Image.fromarray(np.dstack([rgb, a * 255]).astype(np.uint8), 'RGBA')

def sheet(g, out, frames, cols, fw, fh, preview=None):
    rows = (frames + cols - 1) // cols
    S = Image.new('RGBA', (cols * fw, rows * fh), (0, 0, 0, 0))
    for n in range(frames):
        p = n / (frames - 1) * 1.15  # the last frames: drips done, drops falling
        im = frame(g, p).resize((fw, fh), Image.LANCZOS)
        S.paste(im, ((n % cols) * fw, (n // cols) * fh))
        if preview is not None and n in preview:
            im.save(f'{out[:-4]}_f{n:02d}.png')
    S.save(out, optimize=True)

if __name__ == '__main__':
    if sys.argv[1] == 'fatality':
        g = build('FATALITY', '/usr/share/fonts/truetype/google-fonts/ofl/anton/Anton-Regular.ttf', 0, 2048, 720, 330, 7,
                  tracking=14, yoff=-60, rate=0.08)
        sheet(g, 'Fatality.png', 32, 4, 1024, 360, preview={0, 4, 12, 31})
    else:
        g = build('斬', '/usr/share/fonts/opentype/noto/NotoSerifCJK-Bold.ttc', 3, 1024, 1024, 680, 11, yoff=-90,
                  rate=0.10, wscale=0.5, clusters=8, clear=60, zone=0.35, rough=0.4)
        sheet(g, 'Zan.png', 32, 8, 512, 512, preview={0, 4, 12, 31})
