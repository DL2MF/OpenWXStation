#!/usr/bin/env python3
"""
Embed web/index.html and web/screen.html into OpenWXStation/src/webpage.h (gzip-compressed byte arrays).

- PlatformIO runs this automatically before every build (extra_scripts = pre:tools/embed_web.py).
- Arduino IDE users: run  python tools/embed_web.py  after editing a file in web/.
"""
import gzip
import os

try:
    Import("env")  # noqa: F821  (PlatformIO / SCons)
    ROOT = env.subst("$PROJECT_DIR")  # noqa: F821
except NameError:
    ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# web source file -> C array name in webpage.h
PAGES = [("index.html", "WEB_PAGE"), ("screen.html", "SCREEN_PAGE")]
SRC_DIR = os.path.join(ROOT, "web")
DST = os.path.join(ROOT, "OpenWXStation", "src", "webpage.h")


def embed():
    srcs = [os.path.join(SRC_DIR, f) for f, _ in PAGES]
    if not all(os.path.exists(f) for f in srcs):
        return
    if os.path.exists(DST) and os.path.getmtime(DST) >= max(os.path.getmtime(f) for f in srcs):
        return  # up to date
    out = ["#pragma once",
           "// ---------------------------------------------------------------",
           "//  webpage.h - GENERATED from web/*.html by tools/embed_web.py",
           "//  Do not edit here: edit web/index.html / web/screen.html (PlatformIO regenerates it on build).",
           "// ---------------------------------------------------------------",
           "#include <pgmspace.h>", "#include <stddef.h>", ""]
    for (fname, name), path in zip(PAGES, srcs):
        with open(path, encoding="utf-8") as f:
            html = f.read()
        # light minify: drop indentation and blank lines (line breaks stay, so JS keeps its semantics)
        html = "\n".join(line.strip() for line in html.splitlines() if line.strip())
        raw = html.encode("utf-8")
        gz = gzip.compress(raw, 9, mtime=0)
        out.append("// %s: %d bytes, %d bytes gzip" % (fname, len(raw), len(gz)))
        out.append("static const size_t %s_GZ_LEN = %d;" % (name, len(gz)))
        out.append("static const unsigned char %s_GZ[] PROGMEM = {" % name)
        for i in range(0, len(gz), 20):
            out.append("  " + ", ".join("0x%02x" % b for b in gz[i:i + 20]) + ",")
        out.append("};")
        out.append("")
        print("embed_web: web/%s -> %s (%d -> %d bytes gzip)" % (fname, name, len(raw), len(gz)))
    with open(DST, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))


embed()
