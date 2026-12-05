"""Build the local preview: hero image, theme gallery, and preview.html around article.html.

    python make_images.py && python build_preview.py
Writes article.wp.html (block markup for WordPress, images still relative) and preview.html.
"""
from PIL import Image

from make_images import THEMES
from render import HERE, OUT

HERO = ["builtin-default", "showcase-weather-station", "builtin-diabetic", "builtin-homeassistant", "showcase-calendar"]

PAGE_CSS = """
body{margin:0;background:#f4f2ee;color:#222;font:17px/1.65 -apple-system,Segoe UI,Roboto,Helvetica,Arial,sans-serif}
main{max-width:820px;margin:0 auto;padding:32px 24px 80px;background:#fff}
h1{font-size:2.1em;line-height:1.2;margin:.2em 0 .6em}
h2{font-size:1.5em;margin:1.8em 0 .5em}
h3{font-size:1.15em;margin:1.2em 0 .3em}
code{background:#f0eee9;padding:1px 5px;border-radius:4px;font-size:.88em}
img{max-width:100%;height:auto}
figure{margin:0}
figcaption{font-size:.9em;color:#555;margin-top:.5em}
.wp-block-image{margin:1.5em 0;text-align:center}
table{border-collapse:collapse;width:100%;font-size:.92em}
th,td{border-bottom:1px solid #e6e3dc;padding:7px 8px;text-align:left;vertical-align:top}
th{background:#f7f5f0}
hr{border:0;border-top:1px solid #ddd;margin:2em 0}
"""

# Travels with the post (a Custom HTML block): the theme has no rules for these classes.
ARTICLE_CSS = """
.frixos-screens img{border-radius:10px}
.frixos-note{background:#f7f5f0;border-left:4px solid #e0a526;padding:12px 16px;font-size:.92em}
.frixos-layouts{display:grid;grid-template-columns:repeat(auto-fill,minmax(230px,1fr));gap:26px;margin:1.5em 0}
.frixos-layouts img,.frixos-pair img,.frixos-themes img{border-radius:10px;background:#000;display:block;width:100%}
.frixos-pair{display:grid;grid-template-columns:1fr 1fr;gap:20px;max-width:520px;margin:1.5em auto;text-align:center}
.frixos-themes{display:grid;grid-template-columns:repeat(auto-fill,minmax(130px,1fr));gap:14px;margin:1.5em 0;text-align:center}
.frixos-themes figcaption{margin-top:.25em}
.frixos-elements section{display:grid;grid-template-columns:200px 1fr;gap:22px;align-items:start;padding:18px 0;border-top:1px solid #eee}
.frixos-elements section>img,.frixos-el-stack img{max-width:200px;border-radius:6px;background:#000;display:block}
.frixos-el-stack{display:flex;flex-direction:column;gap:8px}
.frixos-elements h3{margin-top:0}
.frixos-elements p{margin:.3em 0 .6em}
@media(max-width:600px){.frixos-elements section{grid-template-columns:1fr}}
"""


def hero():
    S, gap = 384, 24
    out = Image.new("RGB", (len(HERO) * S + (len(HERO) - 1) * gap, S), (255, 255, 255))
    for i, name in enumerate(HERO):
        out.paste(Image.open(OUT / f"{name}.webp").resize((S, S), Image.LANCZOS), (i * (S + gap), 0))
    out.save(OUT / "hero.webp", "WEBP", quality=82, method=6)
    # featured image, 16:9: three screens on black
    feat = Image.new("RGB", (1600, 900))
    for i, name in enumerate(HERO[1:4]):
        feat.paste(Image.open(OUT / f"{name}.webp").resize((480, 480), Image.LANCZOS), (50 + i * 520, 210))
    feat.save(OUT / "featured.webp", "WEBP", quality=82, method=6)


def main():
    hero()
    gallery = "\n".join(f'<figure><img src="img/theme-{t}.webp" alt="Default layout in the {t} theme"/><figcaption>{t}</figcaption></figure>'
                        for t in THEMES)
    style = "<!-- wp:html -->\n<style>" + " ".join(ARTICLE_CSS.split()) + "</style>\n<!-- /wp:html -->\n\n"
    body = style + (HERE / "article.html").read_text(encoding="utf-8").replace("THEMES_GALLERY", gallery)
    (HERE / "article.wp.html").write_text(body, encoding="utf-8")
    (HERE / "preview.html").write_text(
        "<!doctype html><html lang=en><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        f"<title>Make it yours: the Frixos layout engine</title><style>{PAGE_CSS}</style></head>"
        "<body><main><h1>Make it yours: the Frixos layout engine</h1>\n" + body + "</main></body></html>",
        encoding="utf-8")
    print("wrote preview.html and article.wp.html")


if __name__ == "__main__":
    main()
