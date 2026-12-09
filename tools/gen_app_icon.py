#!/usr/bin/env python3
"""Pack the KernAmp application icon from the render_knob_icon renders.

The icon is the amp's GAIN knob with its LED ring, drawn by the panel's own knob code
(tools/render_knob_icon.cpp -- a verbatim port of RackPanel::DrawKnob for the GAIN knob
definition).  That tool renders the knob twice, over pure black and pure white; with
straight-alpha compositing each pixel satisfies

    P_bg = a * F + (1 - a) * bg          (per channel)

so the exact alpha `a` and un-premultiplied colour `F` are recovered from the two PPMs --
a real transparent background, no background-colour guessing, no screenshot cropping.

Sizes are resampled in the premultiplied domain (LANCZOS on premultiplied RGB + alpha,
then un-premultiply) so the transparent margin and the LED blooms do not develop fringes.
Packs the Windows .ico (16..256, PNG-compressed entries, the modern format) and the macOS
.icns from the same master, plus preview images.

usage: gen_app_icon.py <knob_black.ppm> <knob_white.ppm> --resources <dir> --preview <dir>
"""
import argparse
import io
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 48, 64, 128, 256]


def read_ppm(path):
    """Read a binary PPM (P6) written by render_knob_icon.cpp; returns an RGB uint8 array."""
    with open(path, "rb") as f:
        data = f.read()
    if not data.startswith(b"P6"):
        raise ValueError(f"{path}: not a binary PPM")
    off = 2
    vals = []
    while len(vals) < 3:  # width, height, maxval -- whitespace-separated, no comments in our writer
        while off < len(data) and data[off : off + 1].isspace():
            off += 1
        start = off
        while off < len(data) and not data[off : off + 1].isspace():
            off += 1
        vals.append(int(data[start:off]))
    off += 1  # the single whitespace before the raster
    w, h, maxval = vals
    if maxval != 255:
        raise ValueError(f"{path}: unexpected maxval {maxval}")
    raster = np.frombuffer(data[off : off + w * h * 3], dtype=np.uint8)
    if raster.size != w * h * 3:
        raise ValueError(f"{path}: short raster ({raster.size} of {w * h * 3})")
    return raster.reshape(h, w, 3)


def merge_alpha(black, white):
    """Exact per-pixel RGBA from the black- and white-background renders."""
    pb = black.astype(np.float32)     # P_black  = a * F * 255
    pw = white.astype(np.float32)     # P_white  = a * F * 255 + (1 - a) * 255
    a = 1.0 - (pw - pb).mean(axis=2) / 255.0
    a = np.clip(a, 0.0, 1.0)
    rgb = np.zeros_like(pb)
    solid = a > 1.0 / 255.0
    rgb[solid] = np.clip(pb[solid] / (a[solid, None] * 255.0), 0.0, 1.0) * 255.0
    return rgb.astype(np.uint8), np.round(a * 255.0).astype(np.uint8)


def build_masters(rgb, a):
    """The 1024 master: straight RGBA (for previews) and premultiplied RGBA (for resizing)."""
    h, w = a.shape
    straight = np.dstack([rgb, a])
    premul = np.round(rgb.astype(np.float32) * (a.astype(np.float32)[:, :, None] / 255.0)).astype(np.uint8)
    return (Image.fromarray(straight), Image.fromarray(np.dstack([premul, a])))


def shrink(premul, size):
    """LANCZOS in the premultiplied domain, then un-premultiply: no fringe, no halo."""
    small = premul.resize((size, size), Image.LANCZOS)
    px = np.asarray(small).astype(np.float32)
    a = px[:, :, 3] / 255.0
    rgb = np.zeros((size, size, 3), dtype=np.float32)
    solid = a > 1.0 / 255.0
    rgb[solid] = np.clip(px[solid][:, :3] / np.maximum(a[solid][:, None], 1e-6), 0.0, 255.0)
    return Image.fromarray(np.dstack([np.round(rgb).astype(np.uint8),
                                      np.round(a * 255.0).astype(np.uint8)]))


def tiny_knob(size=16):
    """The pixel-hinted tiny variant (16/20 px): the same knob and LED ring flattened to
    hard-edged shapes (the gradients and the bloom that make 24 px+ rich only turn to mush
    here). Drawn at an 8x supersample, box-filtered down: clean AA, exact pixel placement."""
    import math
    SS = 8
    W = size * SS
    im = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    s = W / 99.0
    cx = cy = W / 2
    r, rs, ring_r = 26 * s, 33.8 * s, 38 * s
    d.ellipse([cx - rs, cy - rs, cx + rs, cy + rs], fill=(10, 10, 12, 255))   # the skirt
    cap_grey, cap_line = (160, 163, 167, 255), max(1, int(0.35 * s))
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=cap_grey,
              outline=(40, 42, 44, 255), width=cap_line)                       # the cap
    d.arc([cx - r * 0.94, cy - r * 0.94, cx + r * 0.94, cy + r * 0.94], 200, 340,
          fill=(232, 236, 239, 255), width=max(1, int(0.4 * s)))             # the light rim
    a = math.radians(37.8)                                                    # the mark, just right of 12
    d.line([cx + r * 0.35 * math.sin(a), cy - r * 0.35 * math.cos(a),
            cx + r * 0.85 * math.sin(a), cy - r * 0.85 * math.cos(a)],
           fill=(25, 25, 28, 255), width=max(4, int(r * 0.18)))
    lit, unlit = (52, 235, 125, 255), (123, 127, 126, 255)
    for i in range(11):                                                       # the eleven-LED ring, 7 lit
        aa = math.radians(-135 + 27.0 * i)
        lx, ly = cx + ring_r * math.sin(aa), cy - ring_r * math.cos(aa)
        rr = 3.4 * s * 1.25
        d.ellipse([lx - rr, ly - rr, lx + rr, ly + rr], fill=lit if i <= 6 else unlit)
    return im.resize((size, size), Image.LANCZOS)


def pack_ico(pngs, path):
    """ICO container with PNG-compressed entries (Vista+; the standard modern format)."""
    entries = []
    for png in pngs:
        b = io.BytesIO()
        png.save(b, format="PNG")
        entries.append((png.size[0], b.getvalue()))
    with open(path, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(entries)))
        off = 6 + 16 * len(entries)
        for size, data in entries:
            f.write(struct.pack("<BBBBHHII", size if size < 256 else 0, 0, 0, 0, 1, 32, len(data), off))
            off += len(data)
        for _, data in entries:
            f.write(data)


def pack_icns(premul, path):
    """icns: the standard set, every size through the premultiplied resampler (no fringe)."""
    sizes = {16: b"icp4", 32: b"icp5", 128: b"ic07", 256: b"ic08", 512: b"ic09", 1024: b"ic10"}
    out = b""
    for sz, code in sizes.items():
        im2 = shrink(premul, sz)
        b = io.BytesIO()
        im2.save(b, format="PNG")
        data = b.getvalue()
        out += code + struct.pack(">I", len(data) + 8) + data
    with open(path, "wb") as f:
        f.write(b"icns" + struct.pack(">I", len(out) + 8) + out)


def checkerboard(w, square=16):
    yy, xx = np.mgrid[0:w, 0:w]
    board = ((xx // square + yy // square) % 2) * 40 + 118
    return Image.fromarray(np.stack([board] * 3, axis=-1).astype(np.uint8)).convert("RGBA")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("black", help="the 1024 master, rendered over black")
    ap.add_argument("white", help="the 1024 master, rendered over white")
    ap.add_argument("--resources", required=True, help="the plug-in resources dir (KernAmp.ico / KernAmp.icns)")
    ap.add_argument("--preview", required=True, help="where to drop the PNG previews")
    ap.add_argument("--native", action="append", default=[],
                    metavar="SIZE:BLACK,WHITE",
                    help="a size rendered natively at that pixel size by render_knob_icon "
                         "(with its size-aware --led / --glow knobs); replaces the downsampled one")
    ap.add_argument("--shadow", action="store_true", help="the renders used the skirt drop shadow")
    args = ap.parse_args()

    rgb, a = merge_alpha(read_ppm(args.black), read_ppm(args.white))
    straight, premul = build_masters(rgb, a)
    tag = "-shadow" if args.shadow else ""

    native = {}   # size -> RGBA PNG (merged directly, no resize)
    for spec in args.native:
        size, pair = spec.split(":", 1)
        b, w = pair.split(",")
        nrgb, na = merge_alpha(read_ppm(b), read_ppm(w))
        native[int(size)] = Image.fromarray(np.dstack([nrgb, na]))

    pngs = {s: native.get(s) or shrink(premul, s) for s in SIZES}
    for t in (16, 20):   # the pixel-hinted tiny variant beats any downscale / native render here
        pngs[t] = tiny_knob(t)
    for s in SIZES:
        pngs[s].save(f"{args.preview}/kernamp-knob-icon-{s}{tag}.png")
    straight.save(f"{args.preview}/kernamp-knob-icon-1024{tag}.png")

    pack_ico([pngs[s] for s in SIZES], f"{args.resources}/KernAmp.ico")
    pack_icns(premul, f"{args.resources}/KernAmp.icns")

    # ---- previews: light, dark and checkerboard tiles (at 256), and a taskbar-like strip ----
    W = 256
    icon256 = shrink(premul, W)   # premultiplied resample, so the previews show the true 256 too
    tile = checkerboard(W)
    for name, bg in [("light", (242, 242, 246, 255)), ("dark", (24, 24, 26, 255))]:
        im = Image.new("RGBA", (W, W), bg)
        im.alpha_composite(icon256)
        im.save(f"{args.preview}/kernamp-knob-icon-256-{name}{tag}.png")
    tile.alpha_composite(icon256)
    tile.save(f"{args.preview}/kernamp-knob-icon-256-transparency{tag}.png")

    strip = Image.new("RGBA", (1200, 128), (24, 24, 26, 255))
    for i, s in enumerate([16, 24, 32, 48]):
        strip.alpha_composite(pngs[s].resize((64, 64), Image.LANCZOS), (40 + i * 120, 32))
    strip.save(f"{args.preview}/kernamp-knob-icon-taskbar-preview{tag}.png")

    print(f"packed KernAmp.ico / KernAmp.icns into {args.resources}")
    print(f"previews in {args.preview}")


if __name__ == "__main__":
    sys.exit(main())
