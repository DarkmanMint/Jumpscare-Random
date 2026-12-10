#!/usr/bin/env python3
"""Turns the Bad Apple!! video into the two files the mod needs.

usage: make_bad_apple.py <video.mp4> <out.bap> <out.mp3>

out.bap  black/white frames, 192x144 at 20 fps, in the BAP2 layout (2 levels):
         "BAP2", u16 width, u16 height, u16 fps, u16 levels (=2), u32 frameCount, then every frame as
         width*height/8 bytes, row by row, 8 pixels per byte, most significant bit first, 1 = white.
out.mp3  the sound of the whole video.
"""
import struct
import subprocess
import sys

W, H, FPS = 192, 144, 20


def main() -> int:
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    src, bap, mp3 = sys.argv[1], sys.argv[2], sys.argv[3]
    vf = (f"fps={FPS},scale={W}:{H}:flags=area,format=gray,"
          "lut=y='if(gte(val\\,128)\\,255\\,0)'")  # pure black / white, no dithering
    cmd = ["ffmpeg", "-v", "error", "-i", src, "-an", "-vf", vf, "-f", "rawvideo", "-pix_fmt", "monob", "-"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    frame_bytes = W * H // 8
    frames = len(r.stdout) // frame_bytes
    if r.returncode != 0 or frames == 0:
        print("video conversion failed:", r.stderr.decode()[-300:], file=sys.stderr)
        return 1
    with open(bap, "wb") as f:
        f.write(b"BAP2" + struct.pack("<HHHH", W, H, FPS, 2) + struct.pack("<I", frames))
        f.write(r.stdout[:frames * frame_bytes])
    print(f"{bap}: {frames} frames, {W}x{H} @ {FPS} fps, {frames * frame_bytes / 1e6:.1f} MB")
    a = subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", src, "-vn", "-c:a", "libmp3lame", "-b:a", "128k", mp3],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if a.returncode != 0:
        print("sound conversion failed:", a.stderr.decode()[-300:], file=sys.stderr)
        return 1
    print(f"{mp3}: sound written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
