#!/usr/bin/env python3
"""Build a Godot 3.x .pck (pack format v1) from a project directory,
without needing the editor. Used to pack the Switch launcher project
into the loader NRO's romfs.

Usage: make_pck.py <project_dir> <out.pck>

Note: this packs files as-is (text project.godot, .gd scripts, .tscn
scenes). The engine loads text resources fine; this is not a substitute
for a real editor export of a full game (no import step is performed).
"""
import hashlib
import os
import struct
import sys

PACK_HEADER_MAGIC = b"GDPC"
PACK_FORMAT_VERSION = 1
ENGINE_VERSION = (3, 6, 0)


def collect(src_dir):
    entries = []
    for root, dirs, files in os.walk(src_dir):
        dirs[:] = sorted(d for d in dirs if not d.startswith("."))
        for fn in sorted(files):
            if fn.startswith("."):
                continue
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, src_dir).replace(os.sep, "/")
            entries.append(("res://" + rel, full))
    return entries


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src_dir, out_pck = sys.argv[1], sys.argv[2]
    entries = collect(src_dir)
    if not entries:
        sys.exit("no files found in " + src_dir)

    # Header: magic, version, engine ver (3), 16 reserved u32, file count.
    index_size = 4 + 4 + 12 + 64 + 4
    for path, _ in entries:
        index_size += 4 + len(path.encode()) + 8 + 8 + 16

    table = []
    blobs = []
    ofs = index_size
    for path, full in entries:
        with open(full, "rb") as fh:
            data = fh.read()
        table.append((path.encode(), ofs, len(data), hashlib.md5(data).digest()))
        blobs.append(data)
        ofs += len(data)

    with open(out_pck, "wb") as f:
        f.write(PACK_HEADER_MAGIC)
        f.write(struct.pack("<IIII", PACK_FORMAT_VERSION, *ENGINE_VERSION))
        f.write(b"\0" * 64)
        f.write(struct.pack("<I", len(table)))
        for pb, o, s, md5 in table:
            f.write(struct.pack("<I", len(pb)))
            f.write(pb)
            f.write(struct.pack("<QQ", o, s))
            f.write(md5)
        for b in blobs:
            f.write(b)

    print("wrote %s (%d files, %d bytes)" % (out_pck, len(table), ofs))


if __name__ == "__main__":
    main()
