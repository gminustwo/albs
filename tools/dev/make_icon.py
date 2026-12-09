"""Generates the program's icon (requires Pillow): native/runtime/win/alinkbetweenscreens.ico (the exe and its window),
tools/package/alinkbetweenscreens.png (the AppImage and the macOS app) and the Android launcher icon
(native/android/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png).

An original, simple emblem: a green leaf, lit from the upper left, with its midrib and veins, on a sky-blue disc in a
white and deep blue ring. Run from the repository root: python tools/dev/make_icon.py [--preview <png>]
"""
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFilter

SIZE = 1024  # drawn large, then downsampled for clean edges


def lerp(a, b, t):
    return tuple(int(round(x + (y - x) * t)) for x, y in zip(a, b))


def radial_disc(size, inner, outer):
    """A disc filled with a vertical gradient (light at the top), as RGBA."""
    disc = Image.new('RGBA', (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(disc)
    for y in range(size):
        d.line([(0, y), (size, y)], fill=lerp(inner, outer, y / (size - 1)) + (255,))
    mask = Image.new('L', (size, size), 0)
    ImageDraw.Draw(mask).ellipse([0, 0, size - 1, size - 1], fill=255)
    disc.putalpha(mask)
    return disc


def leaf_outline(c, length, width, angle, samples=240):
    """The leaf's two edges from base to tip, turned by angle (radians, 0 = pointing right), centered on c."""
    ca, sa = math.cos(angle), math.sin(angle)
    left, right = [], []
    for i in range(samples + 1):
        t = i / samples
        # along the axis from -length/2 (base) to +length/2 (tip); the widest part a little below the middle
        along = (t - 0.5) * length
        half = width / 2 * (math.sin(math.pi * t) ** 0.85) * (1.0 - 0.22 * t)
        # a slight curve of the whole leaf (its axis bends up toward the tip)
        bend = 0.06 * length * math.sin(math.pi * t) - 0.04 * length * t * t
        for side, out in ((1, left), (-1, right)):
            x, y = along, bend + side * half
            out.append((c[0] + x * ca - y * sa, c[1] + x * sa + y * ca))
    midrib = []
    for i in range(samples + 1):
        t = i / samples
        along = (t - 0.5) * length
        bend = 0.06 * length * math.sin(math.pi * t) - 0.04 * length * t * t
        midrib.append((c[0] + along * ca - bend * sa, c[1] + along * sa + bend * ca))
    return left, right, midrib


def draw():
    image = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
    c = (SIZE // 2, SIZE // 2)

    # The disc: a deep blue rim, a white ring, a sky-blue face lighter at the top
    d = ImageDraw.Draw(image)
    d.ellipse([20, 20, SIZE - 20, SIZE - 20], fill=(22, 74, 150, 255))
    d.ellipse([58, 58, SIZE - 58, SIZE - 58], fill=(250, 252, 255, 255))
    face = radial_disc(SIZE - 2 * 88, (122, 206, 255), (46, 132, 222))
    image.alpha_composite(face, (88, 88))

    # A few soft clouds low on the face
    clouds = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
    cd = ImageDraw.Draw(clouds)
    for x, y, r in ((300, 760, 70), (390, 735, 88), (480, 770, 62), (640, 790, 58), (720, 768, 76), (800, 800, 48)):
        cd.ellipse([x - r, y - r, x + r, y + r], fill=(255, 255, 255, 150))
    mask = Image.new('L', (SIZE, SIZE), 0)
    ImageDraw.Draw(mask).ellipse([92, 92, SIZE - 92, SIZE - 92], fill=255)
    clouds.putalpha(Image.composite(clouds.getchannel('A'), Image.new('L', (SIZE, SIZE), 0), mask))
    image.alpha_composite(clouds.filter(ImageFilter.GaussianBlur(6)))

    # The leaf: pointing up and to the right
    angle = math.radians(-38)
    length, width = 700, 380
    left, right, midrib = leaf_outline((c[0] + 10, c[1] + 6), length, width, angle)
    outline = left + right[::-1]

    # its shadow on the disc
    shadow = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).polygon([(x + 22, y + 30) for x, y in outline], fill=(10, 40, 90, 120))
    image.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(18)))

    # the stem from the base, curving down and to the left
    base = midrib[0]
    stem = []
    for i in range(41):
        t = i / 40
        stem.append((base[0] - 120 * t - 20 * t * t, base[1] + 95 * t + 40 * t * t))
    ld = ImageDraw.Draw(image)
    ld.line(stem, fill=(54, 112, 30, 255), width=34, joint='curve')
    ld.ellipse([stem[-1][0] - 17, stem[-1][1] - 17, stem[-1][0] + 17, stem[-1][1] + 17], fill=(54, 112, 30, 255))

    # the two halves: the upper one in light, the lower one in shade
    ld.polygon(left + midrib[::-1], fill=(120, 214, 64, 255))
    ld.polygon(right + midrib[::-1], fill=(64, 166, 44, 255))
    # a soft highlight inside the lit half
    glow = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
    inner = [(m[0] + (l[0] - m[0]) * 0.55, m[1] + (l[1] - m[1]) * 0.55) for l, m in zip(left, midrib)]
    ImageDraw.Draw(glow).polygon(inner[20:200] + midrib[20:200][::-1], fill=(200, 250, 150, 110))
    image.alpha_composite(glow.filter(ImageFilter.GaussianBlur(20)))
    # the edge
    ld = ImageDraw.Draw(image)
    ld.line(outline + [outline[0]], fill=(34, 96, 26, 255), width=16, joint='curve')

    # the midrib and the veins, each leaving it toward the tip
    ld.line(midrib[6:-10], fill=(226, 246, 170, 255), width=14, joint='curve')
    for k in range(1, 7):
        i = int(len(midrib) * (0.12 + k * 0.115))
        if i >= len(midrib) - 12:
            break
        m = midrib[i]
        for edge, shade in ((left, (200, 238, 150, 235)), (right, (170, 222, 120, 220))):
            j = min(i + 26, len(edge) - 1)
            e = edge[j]
            end = (m[0] + (e[0] - m[0]) * 0.8, m[1] + (e[1] - m[1]) * 0.8)
            mid = ((m[0] + end[0]) / 2 + (e[0] - m[0]) * 0.04, (m[1] + end[1]) / 2 + (e[1] - m[1]) * 0.04)
            ld.line([m, mid, end], fill=shade, width=8, joint='curve')
    return image


def main():
    image = draw()
    if '--preview' in sys.argv:
        path = sys.argv[sys.argv.index('--preview') + 1]
        sheet = Image.new('RGBA', (256 + 64 + 32 + 16 + 40, 256), (40, 40, 40, 255))
        x = 0
        for s in (256, 64, 32, 16):
            sheet.alpha_composite(image.resize((s, s), Image.LANCZOS), (x, 0))
            x += s + 10
        sheet.save(path)
        print('wrote', path)
        return
    out = os.path.join('native', 'runtime', 'win', 'alinkbetweenscreens.ico')
    sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    image.resize((256, 256), Image.LANCZOS).save(out, sizes=sizes)
    png = os.path.join('tools', 'package', 'alinkbetweenscreens.png')
    image.resize((512, 512), Image.LANCZOS).save(png)
    android = os.path.join('native', 'android', 'app', 'src', 'main', 'res', 'mipmap-xxxhdpi', 'ic_launcher.png')
    image.resize((512, 512), Image.LANCZOS).save(android)
    print('wrote', out, png, 'and', android)


if __name__ == '__main__':
    main()
