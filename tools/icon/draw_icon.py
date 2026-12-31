#!/usr/bin/env python3
"""Draw the app icon (.ico, .png, .svg) from plain shapes: no logo, cover or other game art goes in.

An ordinary radiation sign with a green glow on a dark rounded square. The game's own logo and art are not used.
The script reads no image. It writes:

  OUT/psxrecomp.ico   16, 24, 32, 48, 64, 128, 256 px; 16 and 24 px use a larger sign without the ring
  OUT/psxrecomp.png   512 px PNG with alpha (window icon; linuxdeploy rejects larger AppImage icons)
  OUT/psxrecomp.svg   wraps a 256 px PNG (the artwork is raster)
  --preview FILE      every shipped ICO size, decoded back, on a dark and a light strip

The output is the same on every run. The export code comes from make_icon.py of thypirate/psx-recomp-skills.

usage (needs Pillow):
  python -I tools/icon/draw_icon.py --out assets [--preview icon-preview.png]
"""
from __future__ import annotations

import argparse
import base64
import io
import struct

from PIL import Image, ImageChops, ImageDraw, ImageFilter

N = 1024        # master size
SS = 3          # supersampling for the shapes
R = 0.19        # corner radius as a fraction of the size

SIGN_TOP = (244, 232, 40)
SIGN_BOTTOM = (176, 190, 0)
GLOW = (60, 220, 20)
RIM = (96, 200, 40)
TINT = (20, 74, 12)
PLATE = (7, 13, 6)

# The sign: outer radius, inner radius of the blades, radius of the dot, and the ring (None = no ring). Lengths are
# fractions of the size. Each blade is 60 degrees wide: one points down, two point up to the sides, as on real signs.
LARGE = dict(outer=0.345, inner=0.105, dot=0.070, ring=(0.415, 0.022))
SMALL = dict(outer=0.430, inner=0.135, dot=0.090, ring=None)


def sign_mask(shape):
    """The sign as an L mask of N px."""
    size = N * SS
    mask = Image.new("L", (size, size), 0)
    dr = ImageDraw.Draw(mask)

    def box(radius):
        return (0.5 - radius) * size, (0.5 - radius) * size, (0.5 + radius) * size, (0.5 + radius) * size

    def circle(radius, fill):
        dr.ellipse(box(radius), fill=fill)

    if shape["ring"]:
        radius, width = shape["ring"]
        circle(radius + width / 2, 255)
        circle(radius - width / 2, 0)
    for start in (60, 180, 300):
        dr.pieslice(box(shape["outer"]), start, start + 60, fill=255)
    circle(shape["inner"], 0)
    circle(shape["dot"], 255)
    return mask.resize((N, N), Image.LANCZOS)


def shaded(mask):
    """The sign's yellow, lighter at the top."""
    ramp = Image.linear_gradient("L").resize((N, N))
    top, bottom = Image.new("RGB", (N, N), SIGN_TOP), Image.new("RGB", (N, N), SIGN_BOTTOM)
    img = Image.composite(bottom, top, ramp).convert("RGBA")
    img.putalpha(mask)
    return img


def solid(color, mask):
    img = Image.new("RGBA", mask.size, (*color, 0)); img.putalpha(mask); return img


def master(shape) -> Image.Image:
    img = Image.new("RGBA", (N, N), (*PLATE, 255))
    halo = Image.new("L", (N, N), 0)
    ImageDraw.Draw(halo).ellipse((N * .1, N * .1, N * .9, N * .9), fill=200)
    img.alpha_composite(solid(TINT, halo.filter(ImageFilter.GaussianBlur(N * .12))))
    sign = sign_mask(shape)
    img.alpha_composite(solid(GLOW, sign.filter(ImageFilter.GaussianBlur(N * .035))))
    img.alpha_composite(shaded(sign))
    rim = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    ImageDraw.Draw(rim).rounded_rectangle((6, 6, N - 7, N - 7), radius=int(N * R) - 6, outline=(*RIM, 200), width=12)
    img.alpha_composite(rim)
    rounded = Image.new("L", (N, N), 0)
    ImageDraw.Draw(rounded).rounded_rectangle((0, 0, N - 1, N - 1), radius=int(N * R), fill=255)
    img.putalpha(ImageChops.multiply(img.getchannel("A"), rounded))
    return img


def png_bytes(img):
    buf = io.BytesIO(); img.save(buf, "PNG", optimize=True, compress_level=9); return buf.getvalue()


def posterize(img, step=4):
    """Colour rounded to multiples of step (alpha untouched), so the large sizes compress better."""
    lut = [min(255, round(v / step) * step) for v in range(256)]
    r, g, b, al = img.split()
    return Image.merge("RGBA", (r.point(lut), g.point(lut), b.point(lut), al))


def bmp_entry(img):
    w, h = img.size
    hdr = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    px = b"".join(img.crop((0, y, w, y + 1)).tobytes("raw", "BGRA") for y in range(h - 1, -1, -1))
    alpha, rows = img.getchannel("A"), []
    for y in range(h - 1, -1, -1):
        bits = bytearray((w + 31) // 32 * 4)
        for x in range(w):
            if alpha.getpixel((x, y)) == 0:
                bits[x // 8] |= 0x80 >> (x % 8)
        rows.append(bytes(bits))
    return hdr + px + b"".join(rows)


def write_ico(path, entries):
    out, offset = struct.pack("<HHH", 0, 1, len(entries)), 6 + 16 * len(entries)
    for n, data in entries:
        out += struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    with open(path, "wb") as f:
        f.write(out + b"".join(data for _, data in entries))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True, help="folder for psxrecomp.ico/.png/.svg")
    ap.add_argument("--preview", help="PNG sheet of the shipped sizes")
    a = ap.parse_args()
    large, small = master(LARGE), master(SMALL)

    def at(n):
        return (small if n <= 24 else large).resize((n, n), Image.LANCZOS)

    with open(f"{a.out}/psxrecomp.png", "wb") as f:
        f.write(png_bytes(posterize(at(512))))
    entries = []
    for n in (16, 24, 32, 48, 64, 128, 256):
        img = posterize(at(n)) if n >= 128 else at(n)
        entries.append((n, min(png_bytes(img), bmp_entry(img), key=len)))
    write_ico(f"{a.out}/psxrecomp.ico", entries)
    b64 = base64.b64encode(png_bytes(posterize(at(256)))).decode()
    with open(f"{a.out}/psxrecomp.svg", "w", encoding="utf-8", newline="\n") as f:
        f.write('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" '
                'viewBox="0 0 512 512" role="img" aria-label="Duke Nukem: Land of the Babes Recompiled">\n'
                '  <!-- Raster icon drawn from plain shapes by tools/icon/draw_icon.py; see assets/ICON_SOURCE.md. -->\n'
                f'  <image width="512" height="512" xlink:href="data:image/png;base64,{b64}"/>\n</svg>\n')

    if a.preview:
        ico = Image.open(f"{a.out}/psxrecomp.ico")
        show, pad = (16, 24, 32, 48, 64, 128, 256), 24
        wd, ht = sum(show) + pad * (len(show) + 1), 256 + 2 * pad
        sheet = Image.new("RGBA", (wd, ht * 2), (0, 0, 0, 255))
        for row, bg in enumerate([(32, 34, 40, 255), (236, 236, 236, 255)]):
            strip = Image.new("RGBA", (wd, ht), bg); x = pad
            for n in show:
                ico.size = (n, n)
                strip.alpha_composite(ico.copy().convert("RGBA"), (x, pad + (256 - n) // 2)); x += n + pad
            sheet.alpha_composite(strip, (0, row * ht))
        sheet.save(a.preview)


if __name__ == "__main__":
    main()
