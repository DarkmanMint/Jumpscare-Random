#!/usr/bin/env python3
"""Convert a green/blue-screen clip into the mod's frame file and an mp3.

usage: make_jsc.py <input video> <output.jsc> [width=360] [fps=24] [--mp3 out.mp3]

.jsc format (little endian):
  "JSC1" | u32 width | u32 height | u32 frames | u32 fps | frames * (width*height*4 bytes RGBA, straight alpha)
The background colour is detected from the corners of the first frame and keyed out (made transparent).
"""
import struct, subprocess, sys
import numpy as np


KEY_NEAR = 45.0   # closer than this to the key colour = fully transparent
KEY_FAR = 120.0   # further than this = fully opaque (in between = soft edge)


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw).stdout


def probe_size(path):
    out = run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height", "-of", "csv=p=0", path]).decode().strip()
    w, h = out.split(",")[:2]
    return int(w), int(h)


def detect_key(path, w, h):
    """Return ('green'|'blue'|None, 0xRRGGBB) from the four corners of the first frame."""
    raw = run(["ffmpeg", "-v", "error", "-i", path, "-frames:v", "1", "-vf", f"scale={w}:{h}", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"])
    img = np.frombuffer(raw, dtype=np.uint8).reshape(h, w, 3).astype(int)
    p = 8
    patches = [img[:p, :p], img[:p, -p:], img[-p:, :p], img[-p:, -p:]]
    meds = [np.median(x.reshape(-1, 3), axis=0) for x in patches]
    # keep the corners that agree with the most common one (a corner may be covered by the character)
    best = max(meds, key=lambda m: sum(np.abs(m - o).sum() < 40 for o in meds))
    r, g, b = [int(v) for v in best]
    if g > 150 and r < 140 and b < 140:
        return "green", (r << 16) | (g << 8) | b
    if b > 150 and r < 110 and g < 140:
        return "blue", (r << 16) | (g << 8) | b
    return None, 0


def main():
    args = [a for a in sys.argv[1:]]
    mp3 = None
    if "--mp3" in args:
        i = args.index("--mp3")
        mp3 = args[i + 1]
        del args[i:i + 2]
    src, dst = args[0], args[1]
    width = int(args[2]) if len(args) > 2 else 360
    fps = int(args[3]) if len(args) > 3 else 24
    sw, sh = probe_size(src)
    width -= width % 2
    height = int(round(width * sh / sw / 2.0)) * 2

    kind, color = detect_key(src, width, height)
    vf = f"fps={fps},scale={width}:{height}:flags=lanczos"
    raw = run(["ffmpeg", "-v", "error", "-i", src, "-an", "-vf", vf, "-f", "rawvideo", "-pix_fmt", "rgb24", "-"])
    fsize = width * height * 3
    frames = len(raw) // fsize
    rgb = np.frombuffer(raw[: frames * fsize], dtype=np.uint8).reshape(frames, height, width, 3)
    out = np.empty((frames, height, width, 4), dtype=np.uint8)
    if kind:
        keyc = np.array([(color >> 16) & 255, (color >> 8) & 255, color & 255], dtype=np.float32)
        for i in range(frames):
            px = rgb[i].astype(np.float32)
            dist = np.sqrt(((px - keyc) ** 2).sum(axis=-1))          # colour distance from the key colour (0..441)
            alpha = np.clip((dist - KEY_NEAR) / (KEY_FAR - KEY_NEAR), 0.0, 1.0)
            # edge pixels are a mix of character and key colour: remove the key colour from them
            a3 = np.maximum(alpha, 0.05)[..., None]
            fg = np.clip((px - (1.0 - alpha)[..., None] * keyc) / a3, 0, 255)
            # near the outline, also pull the key channel down to the other two (removes the thin green/blue rim)
            edge = alpha < 0.999
            for _ in range(2):                                         # grow the edge zone by 2 pixels
                grown = edge.copy()
                grown[1:, :] |= edge[:-1, :]; grown[:-1, :] |= edge[1:, :]
                grown[:, 1:] |= edge[:, :-1]; grown[:, :-1] |= edge[:, 1:]
                edge = grown
            ch = 1 if kind == "green" else 2
            others = [c for c in range(3) if c != ch]
            cap = np.maximum(fg[..., others[0]], fg[..., others[1]])
            fg[..., ch] = np.where(edge, np.minimum(fg[..., ch], cap), fg[..., ch])
            alpha = np.clip((alpha - 0.25) / 0.75, 0.0, 1.0)           # trim the half-transparent rim a little
            fg[alpha <= 0.0] = 0                                      # fully transparent: black, no coloured fringe
            out[i, ..., :3] = fg.astype(np.uint8)
            out[i, ..., 3] = (alpha * 255.0 + 0.5).astype(np.uint8)
    else:
        out[..., :3] = rgb
        out[..., 3] = 255
    buf = out
    with open(dst, "wb") as f:
        f.write(b"JSC1" + struct.pack("<IIII", width, height, frames, fps))
        f.write(buf.tobytes())
    print(f"{src}: key={kind or 'none'} {'#%06X' % color if kind else ''} -> {dst}: {width}x{height}, {frames} frames @ {fps} fps, {frames * width * height * 4 / 1e6:.1f} MB raw")
    if mp3:
        try:
            run(["ffmpeg", "-v", "error", "-y", "-i", src, "-vn", "-ac", "2", "-b:a", "96k", mp3])
        except subprocess.CalledProcessError:
            print("no audio track in", src)


if __name__ == "__main__":
    main()
