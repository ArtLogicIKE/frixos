"""Synthetic Frixos screen renders for the layout-engine KB article.

Draws a .layout profile the way the firmware does (main/f-display.c): the device's own JPG
sprites from spiffs/ (downloaded from the bench device), the firmware's bitmap fonts, element
positions and z-order, then the RGB565 panel and its colour filter. Every render uses the same
fixed values (FIXED) so the images can be compared.

    python render.py            # writes img/*.webp
"""
import json
import math
from pathlib import Path

from PIL import Image, ImageChops, ImageFilter

from lvfont import LvFont

HERE = Path(__file__).parent
SPIFFS = HERE / "spiffs"
OUT = HERE / "img"
MAIN = HERE.parents[1] / "main"
SCALE = 6  # article images are 768x768, one dot per screen pixel

FONTS = {i: LvFont(MAIN / f"frixos_{n}.c") for i, n in enumerate([8, 10, 12, 14, 16, 5])}
TINY = LvFont(MAIN / "graph_tiny5.c")
LABEL_BG_TOP_TRIM = 2

# The same moment and readings in every image.
FIXED = {
    "hour": 10, "minute": 23, "pm": False,
    "weather_icon": 2,   # sun behind cloud
    "moon_icon": 3,      # waxing gibbous
    "glucose": 112, "glucose_icon": 1, "trend_icon": 2,  # in range, steady
    "tokens": {
        "[device]": "frixos", "[greeting]": "Good Morning", "[day]": "Saturday", "[date]": "6",
        "[mon]": "June", "[time]": "10:23am", "[hour12]": "10", "[hour24]": "10", "[min]": "23",
        "[ampm]": "am", "[temp]": "18°C", "[hum]": "62%", "[high]": "21°C", "[low]": "12°C",
        "[rise]": "6:02am", "[set]": "8:51pm", "[wind]": "3.4 m/s NW", "[gust]": "6.1 m/s NW",
        "[precip]": "0.4 mm (30%)", "[uv]": "6.2", "[pressure]": "1016 hPa ↑", "[3high]": "24°C",
        "[3low]": "11°C", "[CGM:reading]": "112", "[CGM:glucose]": "112 mg/dl (+1 @ 10:21)",
        "[CGM:time]": "10:21am",
    },
    "ha": {  # Home Assistant values used by the built-in layouts
        "sensor.ground_power": "1240", "sensor.living_kitchen_power": "865",
        "sensor.2nd_rooms_power": "312", "sensor.ground_voltage": "231",
        "climate.playroom:current_temperature": "21.5", "climate.living_room:current_temperature": "22.0",
        "climate.master:current_temperature": "20.5", "climate.attic:current_temperature": "19.0", "sensor.ground_power.0": "1.2",
        "sensor.living_kitchen_power.0": "0.9", "sensor.2nd_rooms_power.0": "0.3",
    },
}


def hex_rgb(s, default=(255, 255, 255)):
    if not s:
        return default
    s = s.lstrip("#")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def sub_tokens(text):
    for k, v in FIXED["tokens"].items():
        text = text.replace(k, v)
    for k, v in FIXED["ha"].items():
        text = text.replace(f"[HA:{k}]", v)
    return text


def series(kind, n):
    """Deterministic graph history, oldest first."""
    if kind == "glucose":  # breakfast bump, back in range by 10:23
        return [round(105 + 85 * math.exp(-((i - 30) / 9) ** 2) - 10 * math.sin(i / 7), 1) for i in range(n - 1)] + [112]
    return [round(600 + 500 * abs(math.sin(i / 6)) + (900 if 20 <= i < 26 else 0) + 150 * math.sin(i * 1.7), 0)
            for i in range(n - 1)] + [1240]


class Screen:
    def __init__(self, layout, profile="day", fixed_overrides=None):
        self.L = layout
        self.profile_name = profile
        self.P = layout["profiles"][profile]
        self.theme = layout[f"{profile}_font"]
        self.filter = layout.get(f"{profile}_color_filter", 0)
        self.img = Image.new("RGB", (128, 128))
        self.px = self.img.load()
        self.cgm = False  # glucose icons only appear with a CGM integration
        self.icons = {}  # icon_N -> path of the uploaded JPG
        self.digits = {"time": "clock", "time_aux": "clock"}  # what each digit display's schedule shows now
        self.slot_names = {}  # digit_label id -> current schedule slot name

    # ---- assets -------------------------------------------------------------------------------
    def asset(self, item):
        """find_file(): <theme>-<item>.jpg, else default-<item>.jpg, else logo.jpg."""
        for name in (f"{self.theme}-{item}.jpg", f"default-{item}.jpg", "logo.jpg"):
            if (SPIFFS / name).exists():
                return Image.open(SPIFFS / name).convert("RGB")

    def blit(self, im, x, y, sx=0, w=None, h=None):
        w = w or im.width
        h = h or im.height
        self.img.paste(im.crop((sx, 0, sx + w, h)), (x, y))

    def put(self, x, y, c):
        if 0 <= x < 128 and 0 <= y < 128:
            self.px[x, y] = c

    def rect(self, x0, y0, x1, y1, c):
        for yy in range(y0, y1 + 1):
            for xx in range(x0, x1 + 1):
                self.put(xx, yy, c)

    # ---- elements -----------------------------------------------------------------------------
    def el_time(self, e, aux=False):
        """The four digit slots: clock, glucose (mg/dL) or outside temperature, as f-display.c lays them out."""
        x, y = e["x"], e["y"]
        theme = self.L.get(f"{self.profile_name}_aux_font", "bold") if aux else self.theme
        font = Image.open(SPIFFS / f"{theme}-font.jpg").convert("RGB")
        dot = Image.open(SPIFFS / (f"{theme}-dot.jpg" if (SPIFFS / f"{theme}-dot.jpg").exists() else "default-dot.jpg")).convert("RGB")
        mode = self.digits.get(e["id"], "clock")
        glyph = lambda d, gx: self.blit(font, gx, y, d * 18, 18, 36)
        if mode == "clock":
            h, m = FIXED["hour"], FIXED["minute"]
            for i, d in enumerate([h // 10, h % 10, m // 10, m % 10]):
                if i == 0 and d == 0 and not e.get("options", {}).get("leading_zero"):
                    continue
                glyph(d, x + i * 18 + (6 if i > 1 else 0))
            self.blit(dot, x + 37, y + 10)
            self.blit(dot, x + 37, y + 26)
        elif mode == "glucose":  # align_glucose_mgdl_digits + the mg/dl unit sprite
            v = FIXED["glucose"]
            r = x + 65
            for d, gx in zip([v // 100, (v // 10) % 10, v % 10], [r - 54, r - 36, r - 18]):
                glyph(d, gx)
            self.blit(self.asset("units"), x + 66, y + 5, 0, 12, 24)
        elif mode == "temp":  # align_value_with_label_digits with the degree glyph
            t = int(FIXED["tokens"]["[temp]"].rstrip("°C"))
            ds = [int(c) for c in str(t)]
            x0 = x + (78 - (len(ds) + 1) * 18) // 2
            for i, d in enumerate(ds):
                glyph(d, x0 + i * 18)
            glyph(11, x0 + len(ds) * 18)  # 11 = °C

    def el_ampm(self, e):
        im = self.asset("ampmtext" if e.get("options", {}).get("font") else "ampm")
        self.blit(im, e["x"], e["y"], 10 if FIXED["pm"] else 0, 10, 24)

    def el_weather(self, e):
        self.blit(self.asset("weather"), e["x"], e["y"], FIXED["weather_icon"] * 32, 32, 22)

    def el_moon(self, e):
        self.blit(self.asset("moon"), e["x"], e["y"], FIXED["moon_icon"] * 14, 14, 14)

    def el_glucose_level(self, e):
        if self.cgm:
            self.blit(self.asset("glucose"), e["x"], e["y"], FIXED["glucose_icon"] * 14, 14, 20)

    def el_glucose_trend(self, e):
        if self.cgm:
            self.blit(self.asset("trend"), e["x"], e["y"], FIXED["trend_icon"] * 12, 12, 14)

    def el_wifi_off(self, e):
        pass  # only shown while WiFi is off by schedule

    def el_icon(self, e):
        path = self.icons.get(e["id"])
        if path:
            im = Image.open(path).convert("RGB")
            self.blit(im, e["x"], e["y"])

    def label(self, e, text, width=None):
        """apply_static_text_widget(): clipped label, trimmed background, alignment."""
        o = e.get("options", {})
        f = FONTS.get(o.get("font", 0) or 0, FONTS[0])
        x, y = e["x"], e["y"]
        w = width if width is not None else (o.get("width") or (128 - x))
        fg, bg = hex_rgb(o.get("color")), hex_rgb(o.get("bg_color"), (0, 0, 0))
        h = f.line_height
        self.rect(x, y + LABEL_BG_TOP_TRIM, x + w - 1, y + h - 1, bg)
        tw = f.width(text)
        align = o.get("align", 0)
        start = x + ((w - tw) // 2 if align == 1 and tw <= w else (w - tw if align == 2 and tw <= w else 0))
        f.draw(lambda px, py: self.put(px, py, fg) if x <= px < x + w and y <= py < y + h else None, text, start, y)

    def el_text(self, e):
        text = self.P.get("static_texts", {}).get(e["id"], "")
        if text:
            self.label(e, sub_tokens(text))

    def el_digit_label(self, e):
        text = self.slot_names.get(e["id"]) or self.P.get("static_texts", {}).get(e["id"], "")
        if text:
            self.label(e, sub_tokens(text))

    def el_message(self, e):
        # The scroller frozen at the start of its text (left-aligned when it scrolls).
        text = sub_tokens(self.P.get("scroll_text", ""))
        o = e.get("options", {})
        w = min(o.get("width") or 128, 128 - e["x"])
        f = FONTS.get(o.get("font", 0) or 0, FONTS[0])
        if f.width(text) > w:
            e = {**e, "options": {**o, "align": 0}}
        self.label(e, text, w)

    def el_graph(self, e):
        o = e.get("options", {})
        gw, gh = o.get("gwidth", 80), o.get("gheight", 36)
        ox, oy = e["x"], e["y"]
        line, bg = hex_rgb(o.get("color")), hex_rgb(o.get("bg_color"), (0, 0, 0))
        band_c, warn_c, axis_c = hex_rgb(o.get("band_color")), hex_rgb(o.get("warn_color")), hex_rgb(o.get("axis_color"))
        n = o.get("points", 60)
        vals = [v * 10 for v in series("glucose" if "CGM" in o.get("token", "") else "power", n)]
        P = lambda x, y, c: self.put(ox + x, oy + y, c) if 0 <= x < gw and 0 <= y < gh else None
        for yy in range(gh):
            for xx in range(gw):
                P(xx, yy, bg)
        left_m = 17 if o.get("show_axis") else 1
        bot_m = 8 if o.get("show_xaxis") else 1
        px1, px2, py1, py2 = left_m, gw - 2, 1, gh - bot_m - 1
        pw, ph = px2 - px1 + 1, py2 - py1 + 1
        lo, hi = o.get("band_low"), o.get("band_high")
        band = o.get("band_on") and lo is not None and hi is not None and hi > lo
        if o.get("y_min") is not None and o.get("y_max") is not None and not o.get("autoscale"):
            ymin, ymax = o["y_min"] * 10, o["y_max"] * 10
        else:
            ymin, ymax = min(vals), max(vals)
            if band:
                ymin, ymax = min(ymin, lo * 10), max(ymax, hi * 10)
        ymax = math.ceil(ymax / 10) * 10
        ymin = math.floor(ymin / 10) * 10
        yr = ymax - ymin or 1
        slots = max(n - 1, 1)
        pps = (pw - 1) / slots
        cm = 2 if ph > 10 else 0
        cy1, cy2 = py1 + cm, py2 - cm
        cph = cy2 - cy1 + 1
        V2Y = lambda v: cy2 - int((v - ymin) / yr * (cph - 1))
        CY = lambda y: min(max(y, py1), py2)
        I2X = lambda i: px2 - int(((n - 1) - i) * pps)
        if band:
            yh, yl = CY(V2Y(hi * 10)), CY(V2Y(lo * 10))
            for yy in range(yh, yl + 1):
                for xx in range(px1, px2 + 1):
                    P(xx, yy, band_c)
            for xx in range(px1, px2 + 1):
                P(xx, yh, axis_c)
                P(xx, yl, axis_c)

        def tiny(text, x0, y0, x1, align_right):
            tw = TINY.width(text)
            sx = x1 - tw + 1 if align_right else x0
            TINY.draw(lambda x, y: P(x, y, col), text, sx, y0)

        col = axis_c
        if o.get("show_axis"):
            for yy in range(py1, py2 + 2):
                P(px1 - 1, yy, axis_c)
            tiny(str(round(ymax / 10)), 0, py1, px1 - 2, True)
            tiny(str(round(ymin / 10)), 0, py2, px1 - 2, True)
        if o.get("show_xaxis"):
            for xx in range(px1 - 1, px2 + 1):
                P(xx, py2 + 1, axis_c)
            tiny("now", px2 - 24, py2 + 1, px2 - 2, True)
            span = n * o.get("interval_min", 1)
            tiny(f"-{span // 60}h" if span >= 60 else f"-{span}m", px1, py2 + 2, px1 + 22, False)
        if o.get("show_value"):
            last = vals[-1]
            col = line
            txt = f"{last / 10:.1f}" if yr < 200 else str(round(last / 10))
            vy = CY(V2Y(last))
            vtop = py2 - 8 if (vy - py1) < (py2 - py1) / 2 else py1
            vtop = max(py1, min(vtop, py2 - 8))
            tiny(txt, px1, vtop, px2, True)
        thick = 1 if o.get("thick") else 0

        def seg(x0, y0, x1, y1, c):
            dx, sx = abs(x1 - x0), 1 if x0 < x1 else -1
            dy, sy = -abs(y1 - y0), 1 if y0 < y1 else -1
            err = dx + dy
            while True:
                for a in range(thick + 1):
                    for b in range(thick + 1):
                        P(x0 + a, y0 + b, c)
                if x0 == x1 and y0 == y1:
                    break
                e2 = 2 * err
                if e2 >= dy:
                    err += dy
                    x0 += sx
                if e2 <= dx:
                    err += dx
                    y0 += sy

        for i in range(1, n):
            v1, v2 = vals[i - 1], vals[i]
            x1, x2, y1, y2 = I2X(i - 1), I2X(i), CY(V2Y(v1)), CY(V2Y(v2))
            if not band:
                seg(x1, y1, x2, y2, line)
                continue
            lo10, hi10, dv = lo * 10, hi * 10, v2 - v1
            ts = sorted(t for t in ((c - v1) / dv for c in (lo10, hi10)) if 0 < t < 1) if abs(dv) > 1e-6 else []
            pt, ax, ay = 0.0, x1, y1
            for ct in ts + [1.0]:
                mid = v1 + dv * (pt + ct) / 2
                c = warn_c if (mid < lo10 or mid > hi10) else line
                bx, by = x1 + round((x2 - x1) * ct), y1 + round((y2 - y1) * ct)
                seg(ax, ay, bx, by, c)
                ax, ay, pt = bx, by, ct

    # ---- whole screen -------------------------------------------------------------------------
    def render(self):
        order = sorted(self.P["elements"], key=lambda e: (e.get("z", 0), ELEM_INDEX.get(e["id"], 99)))
        for e in order:
            if not e.get("enabled"):
                continue
            i = e["id"]
            if i == "time":
                self.el_time(e)
            elif i == "time_aux":
                self.el_time(e, aux=True)
            elif i.startswith("text_"):
                self.el_text(e)
            elif i.startswith("icon_"):
                self.el_icon(e)
            elif i.startswith("digit_label"):
                self.el_digit_label(e)
            else:
                getattr(self, f"el_{i}")(e)
        return self.panel()

    def panel(self):
        """RGB565 quantisation and the ST7735 colour filter (rgb565_to_brightness_channel)."""
        out = self.img.copy()
        p = out.load()
        for y in range(128):
            for x in range(128):
                r, g, b = p[x, y]
                r5, g6, b5 = r >> 3, g >> 2, b >> 3
                if self.filter:
                    luma = ((r5 << 1) * 19 + g6 * 37 + (b5 << 1) * 7) >> 6
                    r5, g6, b5 = {1: (luma >> 1, 0, 0), 2: (0, luma, 0), 3: (0, 0, luma >> 1)}.get(
                        self.filter, (luma >> 1, luma, luma >> 1))
                p[x, y] = (r5 * 255 // 31, g6 * 255 // 63, b5 * 255 // 31)
        return out


# Element enum order in the firmware (ties in z are broken by it).
ELEM_INDEX = {k: i for i, k in enumerate([
    "glucose_level", "glucose_trend", "wifi_off", "weather", "moon", "time", "message",
    "text_1", "text_2", "text_3", "text_4", "text_5", "text_6", "text_7", "text_8",
    "ampm", "time_aux", "digit_label", "digit_label_aux", "graph",
    "icon_1", "icon_2", "icon_3", "icon_4", "icon_5", "icon_6", "icon_7", "icon_8"])}


def load(name):
    return json.loads((SPIFFS / name).read_text(encoding="utf-8"))


def lcd_look(im, scale=SCALE):
    """The website's projection look (frixos-site tools/font-screens.py): every screen pixel a
    separate rounded dot with dark gaps, slightly soft, with a faint glow around bright areas."""
    big = im.resize((im.width * scale, im.height * scale), Image.NEAREST)
    cell = Image.new("L", (scale, scale), 0)
    c, r = cell.load(), scale / 2
    for y in range(scale):
        for x in range(scale):
            d = max(abs(x + .5 - r), abs(y + .5 - r)) * .6 + ((x + .5 - r) ** 2 + (y + .5 - r) ** 2) ** .5 * .4
            c[x, y] = int(255 * max(0, min(1, (r * .82 - d) / (1.2 * scale / 8))))
    mask = Image.new("L", big.size)
    for y in range(0, big.height, scale):
        for x in range(0, big.width, scale):
            mask.paste(cell, (x, y))
    dots = ImageChops.multiply(big, Image.merge("RGB", (mask, mask, mask))).filter(ImageFilter.GaussianBlur(.6 * scale / 8))
    glow = big.filter(ImageFilter.GaussianBlur(scale * 1.2)).point(lambda v: int(v * .35))
    return ImageChops.add(dots, glow)


def save(im, name, scale=SCALE):
    OUT.mkdir(exist_ok=True)
    lcd_look(im, scale).save(OUT / f"{name}.webp", "WEBP", quality=82, method=6)
    print("wrote", name)


if __name__ == "__main__":
    import sys
    for f in sys.argv[1:] or ["Default.layout"]:
        s = Screen(load(f))
        save(s.render(), Path(f).stem.lower())
