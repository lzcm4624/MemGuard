#!/usr/bin/env python3
"""生成 MemGuard 应用图标（无第三方依赖，直接写 PNG）。"""
import os
import struct
import zlib

S = 192          # 输出尺寸
SS = 3           # 超采样倍数
W = S * SS
RADIUS = 44 * SS


def lerp(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


TOP = (63, 123, 247)      # #3f7bf7
BOTTOM = (22, 38, 78)     # #16264e


def in_round_rect(x, y, x0, y0, x1, y1, r):
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    dx = x - cx
    dy = y - cy
    return dx * dx + dy * dy <= r * r


def bar_cov(x, y, x0, y0, x1, y1, r):
    return 1 if in_round_rect(x, y, x0, y0, x1, y1, r) else 0


def render():
    px = bytearray(W * W * 4)
    for y in range(W):
        t = y / (W - 1)
        base = lerp(TOP, BOTTOM, t * t)
        for x in range(W):
            i = (y * W + x) * 4
            if not in_round_rect(x, y, 0, 0, W - 1, W - 1, RADIUS):
                continue
            px[i:i + 4] = bytes((base[0], base[1], base[2], 255))

    # 三条使用量条，代表"占用的运存"
    bars = [
        (44 * SS, 62 * SS, 148 * SS, 81 * SS, 9 * SS, 0.96),
        (44 * SS, 90 * SS, 126 * SS, 109 * SS, 9 * SS, 0.80),
        (44 * SS, 118 * SS, 98 * SS, 137 * SS, 9 * SS, 0.60),
    ]
    for (x0, y0, x1, y1, r, alpha) in bars:
        for y in range(max(0, y0 - 2), min(W, y1 + 2)):
            for x in range(max(0, x0 - 2), min(W, x1 + 2)):
                if not bar_cov(x, y, x0, y0, x1, y1, r):
                    continue
                i = (y * W + x) * 4
                if px[i + 3] == 0:
                    continue
                a = alpha
                px[i] = round(px[i] * (1 - a) + 255 * a)
                px[i + 1] = round(px[i + 1] * (1 - a) + 255 * a)
                px[i + 2] = round(px[i + 2] * (1 - a) + 255 * a)

    # 缩回目标尺寸
    out = bytearray(S * S * 4)
    n = SS * SS
    for y in range(S):
        for x in range(S):
            r = g = b = a = 0
            for dy in range(SS):
                for dx in range(SS):
                    i = ((y * SS + dy) * W + (x * SS + dx)) * 4
                    r += px[i]
                    g += px[i + 1]
                    b += px[i + 2]
                    a += px[i + 3]
            o = (y * S + x) * 4
            out[o] = r // n
            out[o + 1] = g // n
            out[o + 2] = b // n
            out[o + 3] = a // n
    return bytes(out)


def chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))


def write_png(path, w, h, rgba):
    raw = bytearray()
    stride = w * 4
    for y in range(h):
        raw.append(0)
        raw += rgba[y * stride:(y + 1) * stride]
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    data = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(data)


if __name__ == "__main__":
    here = os.path.dirname(os.path.abspath(__file__))
    outdir = os.path.join(here, "..", "app", "res", "mipmap")
    os.makedirs(outdir, exist_ok=True)
    path = os.path.join(outdir, "ic_launcher.png")
    write_png(path, S, S, render())
    print(path, os.path.getsize(path), "bytes")
