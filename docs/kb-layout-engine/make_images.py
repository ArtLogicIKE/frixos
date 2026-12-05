"""Every image in the layout-engine KB article. Run: python make_images.py"""
import copy

from PIL import Image

from render import SPIFFS, OUT, Screen, lcd_look, load, save

BUILT_IN = ["Default", "Weather", "Diabetic", "HomeAssistant", "HAGraph"]
THEMES = sorted(p.name[:-9] for p in SPIFFS.glob("*-font.jpg") if not p.name.startswith("default"))


def layout_with(base, elements, profile="day", **top):
    """A copy of a built-in layout with only `elements` enabled (id -> dict of overrides)."""
    L = copy.deepcopy(load(f"{base}.layout"))
    L.update(top)
    for prof in ("day", "night"):  # one theme per screen: the second digit display follows the first
        L[f"{prof}_aux_font"] = L[f"{prof}_font"]
    P = L["profiles"][profile]
    have = {e["id"] for e in P["elements"]}
    for e in P["elements"]:
        e["enabled"] = 0
    for id_, over in elements.items():
        if id_ not in have:
            P["elements"].append({"id": id_, "x": 0, "y": 0, "z": 1})
        for e in P["elements"]:
            if e["id"] == id_:
                texts = over.pop("text", None)
                if texts is not None:
                    P.setdefault("static_texts", {})[id_] = texts
                scroll = over.pop("scroll", None)
                if scroll is not None:
                    P["scroll_text"] = scroll
                e.update({"enabled": 1, **over})
    return L


def built_ins():
    for name in BUILT_IN:
        s = Screen(load(f"{name}.layout"))
        s.cgm = name == "Diabetic"
        save(s.render(), f"builtin-{name.lower()}")
    s = Screen(load("Diabetic.layout"), "night")
    s.cgm = True
    save(s.render(), "builtin-diabetic-night")


def themes():
    """The Default layout in every digit theme, as one strip."""
    tiles = []
    for t in THEMES:
        L = load("Default.layout")
        L["day_font"] = t
        tiles.append((t, Screen(L).render()))
    for t, im in tiles:
        save(im, f"theme-{t}")
    return [t for t, _ in tiles]


def showcases():
    # 1. Clock and glucose at a glance: two digit displays, same theme.
    L = layout_with("Diabetic", {
        "time": {"x": 25, "y": 6, "z": 1},
        "ampm": {"x": 105, "y": 12, "z": 2},
        "time_aux": {"x": 25, "y": 52, "z": 1},
        "glucose_trend": {"x": 10, "y": 63, "z": 4},
        "message": {"x": 0, "y": 100, "z": 0, "options": {"font": 0, "color": "#ffffff", "bg_color": "#000000", "width": 0, "align": 1},
                    "scroll": "[CGM:glucose]"},
    })
    s = Screen(L)
    s.cgm = True
    s.digits["time_aux"] = "glucose"
    save(s.render(), "showcase-clock-glucose")

    # 2. Weather station: clock, then the outside temperature on the second display.
    L = layout_with("Weather", {
        "weather": {"x": 48, "y": 8, "z": 3},
        "time": {"x": 25, "y": 32, "z": 1},
        "time_aux": {"x": 25, "y": 72, "z": 1},
        "text_1": {"x": 0, "y": 110, "z": 1, "options": {"font": 0, "color": "#7fd4ff", "bg_color": "#000000", "width": 128, "align": 1},
                   "text": "[high] / [low]  [hum]"},
    }, day_font="lcd")
    s = Screen(L)
    s.digits["time_aux"] = "temp"
    save(s.render(), "showcase-weather-station")

    # 3. Bedside at night: light digits, red colour filter, nothing else.
    L = layout_with("Default", {
        "time": {"x": 25, "y": 40, "z": 1},
        "moon": {"x": 57, "y": 20, "z": 3},
    }, profile="night", night_font="light", night_color_filter=1)
    save(Screen(L, "night").render(), "showcase-night-red")

    # 4. Big text: the 16 pt font, centred, coloured.
    L = layout_with("Default", {
        "time": {"x": 25, "y": 14, "z": 1},
        "text_1": {"x": 0, "y": 58, "z": 1, "options": {"font": 4, "color": "#ffd34d", "bg_color": "#000000", "width": 128, "align": 1},
                   "text": "[day]"},
        "text_2": {"x": 0, "y": 80, "z": 1, "options": {"font": 2, "color": "#ffffff", "bg_color": "#000000", "width": 128, "align": 1},
                   "text": "[date] [mon]"},
        "text_3": {"x": 0, "y": 100, "z": 1, "options": {"font": 0, "color": "#9be39b", "bg_color": "#000000", "width": 128, "align": 1},
                   "text": "Sun [rise] - [set]"},
    }, day_font="nixie")
    save(Screen(L).render(), "showcase-calendar")

    # 5. Your own picture: the Frixos logo uploaded as Icon 1, next to the clock.
    L = layout_with("Default", {
        "icon_1": {"x": 6, "y": 44, "z": 2},
        "time": {"x": 52, "y": 50, "z": 1},
        "message": {"x": 0, "y": 96, "z": 0, "options": {"font": 1, "color": "#ffffff", "bg_color": "#000000", "width": 0, "align": 1},
                    "scroll": "[greeting]"},
    })
    # the time is 4 digits wide (78 px); move it so it fits right of the logo
    for e in L["profiles"]["day"]["elements"]:
        if e["id"] == "time":
            e["x"] = 50
    s = Screen(L)
    s.icons["icon_1"] = SPIFFS / "logo.jpg"
    save(s.render(), "showcase-icon")


def colour_filters():
    for f, name in [(0, "none"), (1, "red"), (2, "green"), (3, "blue"), (4, "bw")]:
        L = load("Default.layout")
        L["day_color_filter"] = f
        save(Screen(L).render(), f"filter-{name}")


def elements():
    """One crop per element, from the Default screen, with the same dot look."""
    def crop(name, L, box, setup=None):
        s = Screen(L)
        if setup:
            setup(s)
        lcd_look(s.render().crop(box)).save(OUT / f"el-{name}.webp", "WEBP", quality=82, method=6)
        print("wrote el", name)

    D = lambda **els: layout_with("Default", els)
    crop("time", D(time={"x": 4, "y": 4}), (0, 0, 88, 44))
    crop("glucose-digits", D(time={"x": 4, "y": 4}), (0, 0, 88, 44), lambda s: (setattr(s, "cgm", True), s.digits.update(time="glucose")))
    crop("temp-digits", D(time={"x": 4, "y": 4}), (0, 0, 88, 44), lambda s: s.digits.update(time="temp"))
    crop("ampm", D(ampm={"x": 4, "y": 4}), (0, 0, 18, 32))
    crop("ampm-text", D(ampm={"x": 4, "y": 4, "options": {"font": 1}}), (0, 0, 18, 32))
    crop("weather", D(weather={"x": 4, "y": 4}), (0, 0, 40, 30))
    crop("moon", D(moon={"x": 4, "y": 4}), (0, 0, 22, 22))
    crop("glucose", D(glucose_level={"x": 4, "y": 4}, glucose_trend={"x": 22, "y": 7}), (0, 0, 38, 28), lambda s: setattr(s, "cgm", True))
    crop("message", D(message={"x": 0, "y": 4, "options": {"font": 0, "color": "#ffffff", "bg_color": "#000000"}}), (0, 0, 128, 18))
    crop("text-fonts", layout_with("Default", {
        f"text_{i + 1}": {"x": 2, "y": y, "options": {"font": f, "color": "#ffffff", "bg_color": "#000000", "width": 124, "align": 0},
                          "text": f"{label} [temp] [hum]"}
        for i, (f, label, y) in enumerate([(5, "5pt", 2), (0, "8pt", 10), (1, "10pt", 22), (2, "12pt", 38), (3, "14pt", 54), (4, "16pt", 71)])
    }), (0, 0, 128, 94))
    crop("text-colours", layout_with("Default", {
        "text_1": {"x": 4, "y": 2, "options": {"font": 1, "color": "#ffffff", "bg_color": "#c00000", "width": 120, "align": 1}, "text": "UV [uv]"},
        "text_2": {"x": 4, "y": 20, "options": {"font": 1, "color": "#000000", "bg_color": "#ffd34d", "width": 120, "align": 1}, "text": "Rain [precip]"},
    }), (0, 0, 128, 38))
    crop("digit-label", D(time={"x": 4, "y": 2}, digit_label={"x": 4, "y": 40, "options": {"font": 0, "color": "#ffd34d", "bg_color": "#000000", "width": 78, "align": 1}, "text": "Kitchen"}),
         (0, 0, 88, 54))
    crop("graph-glucose", load("Diabetic.layout"), (20, 78, 104, 118))
    crop("graph-power", load("HAGraph.layout"), (20, 78, 104, 118))
    crop("icon", D(icon_1={"x": 4, "y": 4}), (0, 0, 53, 56), lambda s: s.icons.update(icon_1=SPIFFS / "logo.jpg"))
    crop("wifi-off", D(), (0, 0, 28, 28), lambda s: s.img.paste(Image.open(SPIFFS / "default-wifi-off.jpg").convert("RGB"), (4, 4)))


if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    built_ins()
    print("themes:", themes())
    showcases()
    colour_filters()
    elements()
