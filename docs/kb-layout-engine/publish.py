"""Publish the article to buyfrixos.com: upload img/*.webp (once; ids kept in uploaded.json),
point the image src at the uploads, then create or update the post by slug.

    python make_images.py && python build_preview.py && python publish.py
Images that changed since their upload are uploaded again (compared by size).
"""
import base64
import json
import re
import urllib.request
from pathlib import Path

from render import HERE, OUT

SITE = "https://buyfrixos.com/wp-json"
SLUG = "frixos-layout-engine"
TITLE = "Make it yours: the Frixos layout engine"
EXCERPT = ("Every Frixos can show its own screen. Built-in layouts, ideas to try, the 14 digit themes, "
           "the layout editor step by step and every item explained.")
KB_CATEGORY = 90
AUTH = base64.b64encode((Path("S:/source/.secrets/wp-buyfrixos").read_text().strip()).encode()).decode()
CACHE = HERE / "uploaded.json"


def call(route, data=None, method=None, headers=None):
    req = urllib.request.Request(SITE + route, data=data, method=method,
                                 headers={"Authorization": "Basic " + AUTH, **(headers or {})})
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.loads(r.read())


def post_json(route, body):
    return call(route, json.dumps(body).encode(), "POST", {"Content-Type": "application/json"})


def upload(path, alt):
    m = call("/wp/v2/media", path.read_bytes(), "POST", {
        "Content-Type": "image/webp",
        "Content-Disposition": f'attachment; filename="kb-layout-{path.name}"'})
    post_json(f"/wp/v2/media/{m['id']}", {"alt_text": alt})
    print("uploaded", path.name, m["id"])
    return {"id": m["id"], "url": m["source_url"], "size": path.stat().st_size}


def main():
    body = (HERE / "article.wp.html").read_text(encoding="utf-8")
    cache = json.loads(CACHE.read_text()) if CACHE.exists() else {}
    alts = dict(re.findall(r'<img src="img/([^"]+)" alt="([^"]*)"', body))
    alts["featured.webp"] = "Three Frixos screens: a weather station, a glucose monitor and a Home Assistant panel"
    for name, alt in alts.items():
        p = OUT / name
        if name not in cache or cache[name]["size"] != p.stat().st_size:
            cache[name] = upload(p, alt)
            CACHE.write_text(json.dumps(cache, indent=1))
    body = re.sub(r'src="img/([^"]+)"', lambda m: f'src="{cache[m[1]]["url"]}"', body)
    post = {"title": TITLE, "content": body, "excerpt": EXCERPT, "status": "publish",
            "categories": [KB_CATEGORY], "featured_media": cache["featured.webp"]["id"]}
    found = call(f"/wp/v2/posts?slug={SLUG}&status=publish,draft,private&_fields=id")
    r = post_json(f"/wp/v2/posts/{found[0]['id']}" if found else "/wp/v2/posts", {**post, "slug": SLUG})
    post_json(f"/frixos/v1/seo-meta/{r['id']}", {"rank_math_title": "Frixos layout engine: make your projection clock yours",
                                                  "rank_math_description": EXCERPT})
    print("post", r["id"], r["link"])


if __name__ == "__main__":
    main()
