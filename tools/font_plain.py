"""Turn an lv_font_conv font (compressed glyphs) into a plain one the panel draws without unpacking.

LVGL unpacks a compressed glyph bit by bit every time it draws it, one glyph at a time (the unpacker has one shared
state, so only one draw thread could use it). A plain glyph is read as it is: at 8 bits per pixel LVGL blends it
straight from flash, with no copy at all. The flash cost is a few hundred KB for the text fonts.

    python tools/font_plain.py --bpp 8 esp/main/ui/fonts/fq_dejavu_20.c [...]
    python tools/font_plain.py --bpp 4 esp/main/ui/fonts/deck_lucide_60.c

The file is rewritten in place. A plain 4 bpp input is accepted too (re-packed to the asked bpp). The pixels are the
same as before: a 4 bpp value v is drawn at opacity v * 17 either way, and that is what the 8 bpp file stores.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

BITMAP_RE = re.compile(r"(static\s+LV_ATTRIBUTE_LARGE_CONST\s+const\s+uint8_t\s+glyph_bitmap\[\]\s*=\s*\{)(.*?)(\n\};)", re.S)
GLYPH_RE = re.compile(r"\{\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), \.ofs_x = (-?\d+), \.ofs_y = (-?\d+)\}")


class Rle:
    """lv_font_fmt_txt.c's rle_next(), bit for bit."""

    def __init__(self, data: bytes, bpp: int):
        self.data = data + b"\0\0"
        self.bpp = bpp
        self.state = "single"
        self.rdp = 0
        self.prev = 0
        self.count = 0

    def bits(self, pos: int, n: int) -> int:
        byte, bit = pos >> 3, pos & 7
        value = (self.data[byte] << 8) | self.data[byte + 1]
        return (value >> (16 - bit - n)) & ((1 << n) - 1)

    def next(self) -> int:
        if self.state == "single":
            ret = self.bits(self.rdp, self.bpp)
            if self.rdp != 0 and self.prev == ret:
                self.count = 0
                self.state = "repeated"
            self.prev = ret
            self.rdp += self.bpp
            return ret
        if self.state == "repeated":
            v = self.bits(self.rdp, 1)
            self.count += 1
            self.rdp += 1
            if v == 1:
                ret = self.prev
                if self.count == 11:
                    self.count = self.bits(self.rdp, 6)
                    self.rdp += 6
                    if self.count != 0:
                        self.state = "counter"
                    else:
                        ret = self.bits(self.rdp, self.bpp)
                        self.prev = ret
                        self.rdp += self.bpp
                        self.state = "single"
                return ret
            ret = self.bits(self.rdp, self.bpp)
            self.prev = ret
            self.rdp += self.bpp
            self.state = "single"
            return ret
        ret = self.prev  # counter
        self.count -= 1
        if self.count == 0:
            ret = self.bits(self.rdp, self.bpp)
            self.prev = ret
            self.rdp += self.bpp
            self.state = "single"
        return ret


def unpack_compressed(data: bytes, w: int, h: int, bpp: int, prefilter: bool) -> list[int]:
    rle = Rle(data, bpp)
    out: list[int] = []
    line = [rle.next() for _ in range(w)]
    out += line
    for _ in range(1, h):
        nxt = [rle.next() for _ in range(w)]
        line = [a ^ b for a, b in zip(nxt, line, strict=True)] if prefilter else nxt
        out += line
    return out


def unpack_plain(data: bytes, w: int, h: int, bpp: int) -> list[int]:
    """Rows packed back to back with no padding, as lv_font_conv writes them."""
    out = []
    pos = 0
    for _ in range(w * h):
        byte, bit = pos >> 3, pos & 7
        out.append((data[byte] >> (8 - bit - bpp)) & ((1 << bpp) - 1))
        pos += bpp
    return out


def pack(values: list[int], src_bpp: int, bpp: int) -> bytes:
    if bpp == 8:
        scale = 255 // ((1 << src_bpp) - 1)  # 17 for 4 bpp, as LVGL's opa4_table
        return bytes(v * scale for v in values)
    if bpp != src_bpp:
        raise SystemExit("only 8 bpp or the source bpp are supported")
    out = bytearray()
    acc = n = 0
    for v in values:
        acc = (acc << bpp) | v
        n += bpp
        while n >= 8:
            n -= 8
            out.append((acc >> n) & 0xFF)
    if n:
        out.append((acc << (8 - n)) & 0xFF)
    return bytes(out)


def convert(path: Path, bpp: int) -> tuple[int, int]:
    text = path.read_text(encoding="utf-8")
    m = BITMAP_RE.search(text)
    fmt = re.search(r"\.bitmap_format = (\d+),", text)
    src_bpp = re.search(r"\n\s*\.bpp = (\d+),", text)
    if not (m and fmt and src_bpp):
        raise SystemExit(f"{path}: not an lv_font_conv font")
    fmt_v, src = int(fmt.group(1)), int(src_bpp.group(1))
    body = re.sub(r"/\*.*?\*/", "", m.group(2), flags=re.S)  # the glyph names may hold anything
    data = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{1,2})\b", body))
    glyphs = [tuple(int(v) for v in g.groups()) for g in GLYPH_RE.finditer(text)]
    if not glyphs:
        raise SystemExit(f"{path}: no glyphs")
    starts = sorted({g[0] for g in glyphs} | {len(data)})
    end_of = {s: e for s, e in zip(starts, starts[1:], strict=False)}

    out = bytearray()
    lines = []
    for g in glyphs:
        index, adv, w, h, ox, oy = g
        if w * h == 0:
            new = 0
        else:
            # The unpacker may look a little past a glyph's end, as LVGL does: give it the rest of the array.
            raw = data[index:] if fmt_v else data[index:end_of[index]]
            if fmt_v == 0:
                values = unpack_plain(raw, w, h, src)
            else:
                values = unpack_compressed(raw, w, h, src, prefilter=fmt_v == 1)
            new = len(out)
            out += pack(values, src, bpp)
        lines.append((g, new))

    def glyph_sub(match: re.Match) -> str:
        g = tuple(int(v) for v in match.groups())
        new = glyph_sub.map.pop(0)
        assert new[0] == g
        return (f"{{.bitmap_index = {new[1]}, .adv_w = {g[1]}, .box_w = {g[2]}, .box_h = {g[3]}, "
                f".ofs_x = {g[4]}, .ofs_y = {g[5]}}}")
    glyph_sub.map = list(lines)

    rows = []
    for i in range(0, len(out), 16):
        rows.append("    " + ", ".join(f"0x{b:02x}" for b in out[i:i + 16]) + ",")
    body = "\n" + "\n".join(rows)
    text = text[:m.start(2)] + body + text[m.end(2):]
    text = GLYPH_RE.sub(glyph_sub, text)
    text = re.sub(r"\.bitmap_format = \d+,", ".bitmap_format = 0,", text)
    text = re.sub(r"(\n\s*)\.bpp = \d+,", rf"\1.bpp = {bpp},", text, count=1)
    if ".static_bitmap" not in text:
        # Plain glyphs live in flash for good: LVGL may blend an 8 bpp one straight from there.
        text = re.sub(r"(\n(\s*)\.user_data = NULL,)",
                      r"\1\n#if LVGL_VERSION_MAJOR >= 9\n\2.static_bitmap = 1,\n#endif", text, count=1)
    path.write_text(text, encoding="utf-8")
    return len(data), len(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--bpp", type=int, choices=(4, 8), required=True)
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.files:
        before, after = convert(path, args.bpp)
        print(f"{path}: {before / 1024:.0f} KB -> {after / 1024:.0f} KB plain at {args.bpp} bpp")
    return 0


if __name__ == "__main__":
    sys.exit(main())
