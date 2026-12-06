#!/usr/bin/env python3
"""Read or change the video mode a built TanjaOS kernel asks GRUB for.

GRUB 2 ignores `gfxpayload` for Multiboot 1 kernels: the mode comes from the
Multiboot header inside the kernel image. This patches that header in place, so
a built kernel can be switched between graphics and text without rebuilding.

    gfxmode.py KERNEL                 print the current request
    gfxmode.py KERNEL 1280x800x32     ask for that linear graphics mode
    gfxmode.py KERNEL text            ask for no video: GRUB keeps text mode

The header is a 4-byte aligned block in the first 8 KiB of the file:
magic 0x1BADB002, flags, checksum -(magic+flags), five unused address fields,
then mode_type (0 = linear graphics), width, height, depth.
"""

import struct
import sys

MAGIC = 0x1BADB002
VIDEO_BIT = 0x4            # header flag bit 2: "please give me a video mode"
SCAN = 8192                # the header has to sit in the first 8 KiB


def find_header(data):
    """Return the file offset of the Multiboot header, or None."""
    for off in range(0, min(len(data), SCAN) - 48, 4):
        if struct.unpack_from("<I", data, off)[0] != MAGIC:
            continue
        flags, checksum = struct.unpack_from("<II", data, off + 4)
        if (MAGIC + flags + checksum) & 0xFFFFFFFF == 0:
            return off
    return None


def read_fields(data, off):
    flags = struct.unpack_from("<I", data, off + 4)[0]
    mode_type, w, h, depth = struct.unpack_from("<IIII", data, off + 32)
    return flags, mode_type, w, h, depth


def write_fields(f, off, flags, mode_type, w, h, depth):
    f.seek(off + 4)
    f.write(struct.pack("<I", flags))
    f.write(struct.pack("<I", (-(MAGIC + flags)) & 0xFFFFFFFF))
    f.seek(off + 32)
    f.write(struct.pack("<IIII", mode_type, w, h, depth))


def show(name, flags, mode_type, w, h, depth):
    print("%s: flags 0x%02x, checksum ok" % (name, flags))
    if flags & VIDEO_BIT:
        kind = "linear graphics" if mode_type == 0 else "text mode %d" % mode_type
        print("  video: %dx%dx%d, %s" % (w, h, depth, kind))
    else:
        print("  video: none requested, GRUB keeps its own console (text mode)")
        if w or h or depth:
            print("  (unused values still in the header: %dx%dx%d)" % (w, h, depth))


def parse_mode(text):
    parts = text.lower().split("x")
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        raise ValueError(text)
    w, h, depth = (int(p) for p in parts)
    if not (0 < w <= 4096 and 0 < h <= 4096):
        raise ValueError(text)
    if depth not in (8, 15, 16, 24, 32):
        raise ValueError(text)
    return w, h, depth


def main(argv):
    if len(argv) not in (2, 3):
        print(__doc__.strip().splitlines()[0], file=sys.stderr)
        print("usage: %s KERNEL [WxHxD | text]" % argv[0], file=sys.stderr)
        return 2

    path = argv[1]
    with open(path, "rb") as f:
        head = f.read(SCAN)
    off = find_header(head)
    if off is None:
        print("%s: no Multiboot header in the first %d bytes" % (path, SCAN), file=sys.stderr)
        return 1

    flags, mode_type, w, h, depth = read_fields(head, off)
    if len(argv) == 2:
        show(path, flags, mode_type, w, h, depth)
        return 0

    arg = argv[2]
    with open(path, "r+b") as f:
        if arg.lower() == "text":
            flags &= ~VIDEO_BIT & 0xFFFFFFFF
            write_fields(f, off, flags, mode_type, w, h, depth)
            print("%s: video request cleared, GRUB will keep text mode" % path)
        else:
            try:
                w, h, depth = parse_mode(arg)
            except ValueError:
                print("bad mode %r: want WxHxD such as 1280x800x32, or text" % arg, file=sys.stderr)
                return 2
            flags |= VIDEO_BIT
            write_fields(f, off, flags, 0, w, h, depth)
            print("%s: asking for %dx%dx%d linear graphics" % (path, w, h, depth))

    with open(path, "rb") as f:
        head = f.read(SCAN)
    flags, mode_type, w, h, depth = read_fields(head, off)
    show(path, flags, mode_type, w, h, depth)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
