#!/usr/bin/env python3
"""Render packaging/icons/libkeeper.svg to PNGs (1024/512/256/128/64/48/32/16) with PyQt6.

Re-run after editing the SVG; the PNGs are committed so packaging does not need PyQt6.
Alternatives: `rsvg-convert -w N -h N libkeeper.svg -o libkeeper-N.png` or ImageMagick
`magick -background none -resize NxN libkeeper.svg libkeeper-N.png`.
"""
import sys
from pathlib import Path

from PyQt6.QtCore import QRectF, Qt
from PyQt6.QtGui import QGuiApplication, QImage, QPainter
from PyQt6.QtSvg import QSvgRenderer

here = Path(__file__).resolve().parent
app = QGuiApplication(sys.argv[:1] + ["-platform", "offscreen"])
renderer = QSvgRenderer(str(here / "libkeeper.svg"))
if not renderer.isValid():
    sys.exit("invalid SVG")
for size in (1024, 512, 256, 128, 64, 48, 32, 16):
    image = QImage(size, size, QImage.Format.Format_ARGB32_Premultiplied)
    image.fill(Qt.GlobalColor.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.RenderHint.Antialiasing)
    renderer.render(painter, QRectF(0, 0, size, size))
    painter.end()
    out = here / f"libkeeper-{size}.png"
    image.save(str(out))
    print(out)

# Windows icon: an ICO container with PNG-compressed entries (valid since Vista).
import struct

sizes = (256, 128, 64, 48, 32, 16)
blobs = [(here / f"libkeeper-{s}.png").read_bytes() for s in sizes]
header = struct.pack("<HHH", 0, 1, len(sizes))
offset = 6 + 16 * len(sizes)
entries = b""
for s, blob in zip(sizes, blobs):
    dim = 0 if s >= 256 else s
    entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(blob), offset)
    offset += len(blob)
(here / "libkeeper.ico").write_bytes(header + entries + b"".join(blobs))
print(here / "libkeeper.ico")
