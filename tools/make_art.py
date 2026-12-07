#!/usr/bin/env python3
"""Draws art/icon.png and art/wallpaper.png: the RGB triangle every GL program starts with, and a wireframe cube.
Original artwork, standard library only: python3 tools/make_art.py"""
import math, os, struct, zlib

class Canvas:
    def __init__(self, w, h, top, bottom):
        self.w, self.h = w, h
        self.p = bytearray()
        for y in range(h):
            t = y / (h - 1)
            self.p += bytes(int(a + (b - a) * t + 0.5) for a, b in zip(top, bottom)) * w

    def blend(self, x, y, colour, a):
        i = (y * self.w + x) * 3
        for k in range(3):
            self.p[i + k] = int(self.p[i + k] + (colour[k] - self.p[i + k]) * a + 0.5)

    def line(self, a, b, width, colour, alpha=1.0, glow=0.0):
        (x0, y0), (x1, y1) = a, b
        dx, dy = x1 - x0, y1 - y0
        length = dx * dx + dy * dy or 1.0
        r = width / 2 + max(glow, 1)
        for y in range(max(0, int(min(y0, y1) - r)), min(self.h, int(max(y0, y1) + r) + 2)):
            # only the stretch of this row near the line
            if abs(dy) > 1e-6:
                cx = x0 + dx * (y - y0) / dy
                span = r * math.sqrt(length) / abs(dy) + 1
                lo, hi = max(min(x0, x1) - r, cx - span), min(max(x0, x1) + r, cx + span)
            else:
                lo, hi = min(x0, x1) - r, max(x0, x1) + r
            for x in range(max(0, int(lo)), min(self.w, int(hi) + 2)):
                t = max(0.0, min(1.0, ((x - x0) * dx + (y - y0) * dy) / length))
                d = math.hypot(x - x0 - t * dx, y - y0 - t * dy) - width / 2
                c = max(0.0, min(1.0, 0.5 - d))
                if glow and 0 < d < glow:
                    c = max(c, 0.35 * (1 - d / glow) ** 2)
                if c:
                    self.blend(x, y, colour, c * alpha)

    def triangle(self, points, colours):
        (ax, ay), (bx, by), (cx, cy) = points
        area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
        sides = [math.hypot(cx - bx, cy - by), math.hypot(ax - cx, ay - cy), math.hypot(bx - ax, by - ay)]
        for y in range(max(0, int(min(ay, by, cy))), min(self.h, int(max(ay, by, cy)) + 2)):
            for x in range(max(0, int(min(ax, bx, cx))), min(self.w, int(max(ax, bx, cx)) + 2)):
                u = ((bx - x) * (cy - y) - (by - y) * (cx - x)) / area
                v = ((cx - x) * (ay - y) - (cy - y) * (ax - x)) / area
                w = 1 - u - v
                edge = min(u * abs(area) / sides[0], v * abs(area) / sides[1], w * abs(area) / sides[2])
                cover = max(0.0, min(1.0, edge + 0.5))
                if cover:
                    mix = [max(0.0, min(255.0, u * colours[0][k] + v * colours[1][k] + w * colours[2][k])) for k in range(3)]
                    self.blend(x, y, mix, cover)

    def rect(self, x0, y0, x1, y1, colour):
        for y in range(int(y0), int(y1)):
            for x in range(int(x0), int(x1)):
                self.blend(x, y, colour, 1.0)

    def save(self, path):
        raw = b"".join(b"\0" + bytes(self.p[y * self.w * 3:(y + 1) * self.w * 3]) for y in range(self.h))
        def chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 2, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

FONT = {"G": ("01110", "10001", "10000", "10111", "10001", "10001", "01110"),
        "L": ("10000", "10000", "10000", "10000", "10000", "10000", "11111"),
        "E": ("11111", "10000", "10000", "11110", "10000", "10000", "11111"),
        "S": ("01111", "10000", "10000", "01110", "00001", "00001", "11110")}

def text(c, word, cx, y, cell, colour):
    width = sum(6 if ch in FONT else 3 for ch in word) - 1
    x = cx - width * cell / 2
    for ch in word:
        for row, bits in enumerate(FONT.get(ch, ())):
            for col, bit in enumerate(bits):
                if bit == "1":
                    c.rect(x + col * cell, y + row * cell, x + (col + 1) * cell, y + (row + 1) * cell, colour)
        x += (6 if ch in FONT else 3) * cell

def cube(c, cx, cy, size, width, colour, alpha):
    a, b = 0.65, 0.45
    pts = []
    for i in range(8):
        x, y, z = (1 if i & 1 else -1), (1 if i & 2 else -1), (1 if i & 4 else -1)
        x, z = x * math.cos(a) - z * math.sin(a), x * math.sin(a) + z * math.cos(a)
        y, z = y * math.cos(b) - z * math.sin(b), y * math.sin(b) + z * math.cos(b)
        s = size * 4.5 / (4.5 + z)
        pts.append((cx + x * s, cy - y * s))
    for i in range(8):
        for bit in (1, 2, 4):
            if not i & bit:
                c.line(pts[i], pts[i | bit], width, colour, alpha, width * 4)
    for p in pts:
        c.line(p, p, width * 3.5, colour, alpha)

def grid(c, horizon, colour):
    for i in range(1, 13):
        y = horizon + (c.h - horizon) * (i / 12) ** 2
        c.line((0, y), (c.w, y), c.h / 900, colour, 0.15 + 0.4 * i / 12)
    for i in range(-14, 15):
        c.line((c.w / 2 + i * c.w * 0.012, horizon), (c.w / 2 + i * c.w * 0.16, c.h), c.h / 900, colour, 0.35)

RGB = [(255, 60, 60), (60, 230, 90), (70, 110, 255)]
TOP, BOTTOM, LINE = (10, 14, 30), (26, 34, 66), (120, 170, 255)

def main():
    art = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "art")
    os.makedirs(art, exist_ok=True)
    icon = Canvas(1024, 1024, TOP, BOTTOM)
    cube(icon, 512, 420, 235, 7, LINE, 0.55)
    icon.triangle([(512, 150), (190, 680), (834, 680)], RGB)
    text(icon, "GL ES", 512, 760, 30, (240, 244, 255))
    icon.save(os.path.join(art, "icon.png"))
    wall = Canvas(3840, 2160, TOP, BOTTOM)
    grid(wall, 1400, (80, 110, 200))
    cube(wall, 2780, 970, 510, 10, LINE, 0.6)
    # the home screen writes over the left side, so the picture sits on the right
    wall.triangle([(2780, 520), (2230, 1380), (3330, 1380)], RGB)
    wall.save(os.path.join(art, "wallpaper.png"))

if __name__ == "__main__":
    main()
