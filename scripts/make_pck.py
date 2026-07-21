#!/usr/bin/env python3
"""Build a Godot .pck from a project directory without the editor.
Writes pack format v2 (Godot 4.x) by default; --v1 writes the 3.x format.

Usage: make_pck.py [--v1] <project_dir> <out.pck>

Packs files as-is (text project.godot, .gd, .tscn). No import step is
performed, so this suits script/scene-only test projects and launchers.
"""
import hashlib
import os
import struct
import sys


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
    args = sys.argv[1:]
    v1 = "--v1" in args
    args = [a for a in args if not a.startswith("--")]
    if len(args) != 2:
        sys.exit(__doc__)
    src_dir, out_pck = args
    entries = collect(src_dir)
    if not entries:
        sys.exit("no files found in " + src_dir)

    version = 1 if v1 else 2
    engine = (3, 6, 0) if v1 else (4, 7, 0)

    # Header size: magic + version + engine(3) [+ flags + file_base for v2]
    # + 16 reserved + count.
    index_size = 4 + 4 + 12 + (0 if v1 else 4 + 8) + 64 + 4
    for path, _ in entries:
        index_size += 4 + len(path.encode()) + 8 + 8 + 16 + (0 if v1 else 4)

    table = []
    blobs = []
    ofs = 0 if not v1 else index_size  # v2 offsets are relative to file_base
    for path, full in entries:
        with open(full, "rb") as fh:
            data = fh.read()
        table.append((path.encode(), ofs, len(data), hashlib.md5(data).digest()))
        blobs.append(data)
        ofs += len(data)

    with open(out_pck, "wb") as f:
        f.write(b"GDPC")
        f.write(struct.pack("<IIII", version, *engine))
        if not v1:
            f.write(struct.pack("<I", 0))           # pack_flags
            f.write(struct.pack("<Q", index_size))  # file_base (absolute)
        f.write(b"\0" * 64)
        f.write(struct.pack("<I", len(table)))
        for pb, o, s, md5 in table:
            f.write(struct.pack("<I", len(pb)))
            f.write(pb)
            f.write(struct.pack("<QQ", o, s))
            f.write(md5)
            if not v1:
                f.write(struct.pack("<I", 0))  # file flags
        for b in blobs:
            f.write(b)

    print("wrote %s (format v%d, %d files)" % (out_pck, version, len(table)))


if __name__ == "__main__":
    main()
