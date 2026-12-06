"""Build spiffs/ (what goes on the device) from spiffs_plain/ (what you edit).

Web files are stored as <name>.gz, everything else is copied as is. push.py publishes
this tree as the gzip file set (fw >= 75), so a USB-flashed device holds the same
files an OTA-updated one does. The web server serves foo.js.gz for foo.js;
the device never opens these files itself.

spiffs/ is generated on every build and wiped first: edit spiffs_plain/ only.

Usage: compress_spiffs.py [<spiffs_plain dir> <spiffs dir>]
"""
import gzip
import shutil
import sys
from pathlib import Path

GZ_EXT = {".js", ".css", ".html", ".json"}
REPO = Path(__file__).resolve().parent.parent


def main():
    src_root = Path(sys.argv[1]) if len(sys.argv) > 2 else REPO / "spiffs_plain"
    dst_root = Path(sys.argv[2]) if len(sys.argv) > 2 else REPO / "spiffs"
    shutil.rmtree(dst_root, ignore_errors=True)
    for src in sorted(p for p in src_root.rglob("*") if p.is_file()):
        rel = src.relative_to(src_root)
        if src.suffix in GZ_EXT:
            dst = dst_root / rel.with_name(rel.name + ".gz")
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(gzip.compress(src.read_bytes(), compresslevel=9, mtime=0))
        else:
            dst = dst_root / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)


if __name__ == "__main__":
    main()
