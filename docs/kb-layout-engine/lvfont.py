"""Read the firmware's LVGL 1-bpp bitmap fonts (main/frixos_*.c, main/graph_tiny5.c) and draw text with them."""
import re
from pathlib import Path


class LvFont:
    def __init__(self, c_file: Path):
        src = c_file.read_text(encoding="utf-8", errors="replace")
        bm = src[src.index("glyph_bitmap[] = {"):]
        bm = bm[:bm.index("};")]
        bm = re.sub(r"/\*.*?\*/", "", bm, flags=re.S)
        self.bitmap = [int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]+", bm)]
        dsc = src[src.index("glyph_dsc[] = {"):]
        dsc = dsc[:dsc.index("};")]
        self.glyphs = [
            {k: int(v) for k, v in re.findall(r"\.(\w+) = (-?\d+)", g)}
            for g in re.findall(r"\{(\.bitmap_index[^}]*)\}", dsc)
        ]
        self.cmap = {}
        lists = {name: [int(x, 16) if x.startswith("0x") else int(x) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", body)]
                 for name, body in re.findall(r"uint16_t (unicode_list_\d+)\[\] = \{(.*?)\};", src, re.S)}
        for m in re.finditer(r"\.range_start = (\d+), \.range_length = (\d+), \.glyph_id_start = (\d+),\s*"
                             r"\.unicode_list = (\w+).*?\.type = (\w+)", src, re.S):
            start, length, gid, ulist, typ = int(m[1]), int(m[2]), int(m[3]), m[4], m[5]
            if "SPARSE" in typ:
                for i, ofs in enumerate(lists[ulist]):
                    self.cmap[start + ofs] = gid + i
            else:
                for i in range(length):
                    self.cmap[start + i] = gid + i
        self.line_height = int(re.search(r"\.line_height = (\d+)", src)[1])
        self.base_line = int(re.search(r"\.base_line = (\d+)", src)[1])

    def glyph(self, ch):
        gid = self.cmap.get(ord(ch))
        return self.glyphs[gid] if gid is not None else None

    def advance(self, ch):
        g = self.glyph(ch)
        return (g["adv_w"] + 8) // 16 if g else 0

    def width(self, text):
        return sum(self.advance(c) for c in text)

    def draw(self, put, text, x, y):
        """put(px, py) for each ink pixel; (x, y) is the top-left of the line box."""
        for ch in text:
            g = self.glyph(ch)
            if not g:
                continue
            w, h = g["box_w"], g["box_h"]
            top = y + (self.line_height - self.base_line) - h - g["ofs_y"]
            bit = g["bitmap_index"] * 8
            for r in range(h):
                for c in range(w):
                    if (self.bitmap[bit >> 3] >> (7 - (bit & 7))) & 1:
                        put(x + g["ofs_x"] + c, top + r)
                    bit += 1
            x += (g["adv_w"] + 8) // 16
