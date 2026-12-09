"""Generates the program's icon (requires Pillow): native/runtime/win/alinkbetweenscreens.ico (the exe and its window),
tools/package/alinkbetweenscreens.png (the AppImage and the macOS app) and the Android launcher icon
(native/android/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png).

A gold triangle (2026-12-08, the user: "make the games icon a gold triangle"): one upright triangle of beveled gold, its
three edges' facets lit from the upper left, its face a warm gradient with a soft sheen, inside a thin dark rim so it
reads at 16 pixels on any background. Transparent around it. Run from the repository root:
python tools/dev/make_icon.py [--preview <png>]
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter

SIZE = 1024  # drawn large, then downsampled for clean edges


def lerp(a, b, t):
    return tuple(int(round(x + (y - x) * t)) for x, y in zip(a, b))


def inset(points, d):
    """The triangle `points` moved in by `d` toward its center (along each vertex's bisector, scaled for an equilateral
    triangle: 2d from each vertex keeps every edge d away)."""
    cx = sum(p[0] for p in points) / 3.0
    cy = sum(p[1] for p in points) / 3.0
    out = []
    for x, y in points:
        vx, vy = cx - x, cy - y
        n = (vx * vx + vy * vy) ** 0.5
        out.append((x + vx / n * 2.0 * d, y + vy / n * 2.0 * d))
    return out


def gradient(size, top, bottom):
    """A vertical gradient, light at the top, as RGBA."""
    img = Image.new('RGBA', (size, size))
    d = ImageDraw.Draw(img)
    for y in range(size):
        d.line([(0, y), (size, y)], fill=lerp(top, bottom, y / (size - 1)) + (255,))
    return img


def draw():
    img = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
    w = 900.0
    h = w * 0.8660254
    top_y = (SIZE - h) / 2.0 - 10.0
    outer = [(SIZE / 2.0, top_y), (SIZE / 2.0 - w / 2.0, top_y + h), (SIZE / 2.0 + w / 2.0, top_y + h)]

    # the rim: dark, a little outside the gold, with a soft shadow under it
    shadow = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
    ImageDraw.Draw(shadow).polygon([(x, y + 18) for x, y in inset(outer, -26)], fill=(20, 10, 0, 150))
    img.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(14)))
    ImageDraw.Draw(img).polygon(inset(outer, -24), fill=(58, 34, 8, 255))

    # the bevel: each edge's facet between the outer triangle and one moved in, lit from the upper left
    bevel = inset(outer, 74)
    d = ImageDraw.Draw(img)
    apex, left, right = outer
    iapex, ileft, iright = bevel
    d.polygon([apex, left, ileft, iapex], fill=(255, 232, 140, 255))    # the left edge: toward the light
    d.polygon([apex, right, iright, iapex], fill=(214, 156, 44, 255))   # the right edge
    d.polygon([left, right, iright, ileft], fill=(160, 104, 20, 255))   # the bottom edge: away from it

    # the face: a warm gradient, a sheen across its upper left
    face = gradient(SIZE, (255, 224, 112), (206, 140, 30))
    sheen = Image.new('L', (SIZE, SIZE), 0)
    ImageDraw.Draw(sheen).polygon([(0, 380), (SIZE, -120), (SIZE, 40), (0, 540)], fill=70)
    sheen = sheen.filter(ImageFilter.GaussianBlur(40))
    face = Image.composite(Image.new('RGBA', (SIZE, SIZE), (255, 248, 214, 255)), face, sheen)
    mask = Image.new('L', (SIZE, SIZE), 0)
    ImageDraw.Draw(mask).polygon(bevel, fill=255)
    img.paste(face, (0, 0), mask)

    # a fine line where the facets meet the face
    ImageDraw.Draw(img).line(bevel + [bevel[0]], fill=(120, 76, 12, 200), width=6, joint='curve')
    return img


def main():
    image = draw()
    if '--preview' in sys.argv:
        path = sys.argv[sys.argv.index('--preview') + 1]
        sheet = Image.new('RGBA', (16 + 32 + 64 + 256 + 50, 256), (52, 32, 20, 255))
        x = 10
        for s in (16, 32, 64, 256):
            sheet.alpha_composite(image.resize((s, s), Image.LANCZOS), (x, (256 - s) // 2))
            x += s + 10
        sheet.save(path)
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
