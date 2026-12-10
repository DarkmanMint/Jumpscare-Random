#!/usr/bin/env python3
"""Turns the pictures for DarkmanMint's pop-ups into small .pop files the mod can load.

usage: make_popups.py <folder with pictures> <output folder>
Every picture (png / jpg / jpeg / webp / gif / bmp) is shrunk to fit inside 320 x 320 and saved as
popup_0.pop, popup_1.pop, ... (up to 8, in file-name order).
File format: 'POP1', width (u32), height (u32), then width*height*4 bytes of RGBA.
"""
import os, struct, subprocess, sys

src, out = sys.argv[1], sys.argv[2]
EXTS = (".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp")
MAX_SIDE = 320
MAX_FILES = 8

def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

files = sorted(f for f in os.listdir(src) if f.lower().endswith(EXTS) and not f.startswith(".")) if os.path.isdir(src) else []
print("pop-up pictures found:", files or "none")
os.makedirs(out, exist_ok=True)
index = 0
for name in files:
    if index >= MAX_FILES and os.path.splitext(name)[0].lower() != "apple":
        continue
    path = os.path.join(src, name)
    probe = run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height",
                 "-of", "csv=p=0:s=x", path]).stdout.decode().strip()
    try:
        w, h = [int(v) for v in probe.split("x")]
    except ValueError:
        print("  skipped (cannot read):", name)
        continue
    k = min(1.0, MAX_SIDE / w, MAX_SIDE / h)
    tw, th = max(1, int(round(w * k))), max(1, int(round(h * k)))
    r = run(["ffmpeg", "-v", "error", "-i", path, "-frames:v", "1", "-vf",
             "scale=%d:%d:flags=lanczos,format=rgba" % (tw, th), "-f", "rawvideo", "-pix_fmt", "rgba", "-"])
    if len(r.stdout) < tw * th * 4:
        print("  skipped (conversion failed):", name, r.stderr.decode()[-200:])
        continue
    is_apple = os.path.splitext(name)[0].lower() == "apple"   # the picture for the Bad Apple apple window
    target = "apple.pop" if is_apple else "popup_%d.pop" % index
    with open(os.path.join(out, target), "wb") as f:
        f.write(b"POP1" + struct.pack("<II", tw, th) + r.stdout[:tw * th * 4])
    print("  %s <- %s  (%dx%d)" % (target, name, tw, th))
    if not is_apple:
        index += 1
