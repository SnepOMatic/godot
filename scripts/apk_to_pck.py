#!/usr/bin/env python3
"""Convert a Godot Android export (.apk) into a .pck usable with --main-pack.

Godot's Android exports store the project as loose files under assets/
(assets/project.binary, assets/.godot/imported/..., scripts, scenes, ...).
This repacks that tree as res:// into a pack, streaming each file so large APKs
don't have to fit in memory. The pack format follows the engine that made the
export: Godot 4 exports (assets/.godot/) -> pack v2; Godot 3 exports
(assets/.import/, no .godot/) -> pack v1, which is the only format Godot 3 reads.

Usage: apk_to_pck.py <game.apk> [out.pck]   (default: <game>.pck next to the apk)
"""
import hashlib
import os
import struct
import sys
import zipfile

PREFIX = "assets/"
# Android-only build artifacts, not part of the Godot project.
SKIP_PREFIXES = ("assets/dexopt/",)
CHUNK = 1 << 20


def _copy_data(z, entries, f):
    for i, _, _ in entries:
        with z.open(i) as fh:
            for chunk in iter(lambda: fh.read(CHUNK), b""):
                f.write(chunk)


def _write_v2(z, entries, tmp):
    """Godot 4 pack: header + flags + file_base, offsets relative to file_base."""
    # Header: magic + version + engine(3) + flags + file_base + 16 reserved + count.
    index_size = 4 + 4 + 12 + 4 + 8 + 64 + 4
    for _, path, _ in entries:
        index_size += 4 + len(path) + 8 + 8 + 16 + 4
    with open(tmp, "wb") as f:
        f.write(b"GDPC")
        f.write(struct.pack("<IIII", 2, 4, 0, 0))  # pack v2; engine 4.0.0 (never "newer")
        f.write(struct.pack("<I", 0))  # pack_flags
        f.write(struct.pack("<Q", index_size))  # file_base (absolute)
        f.write(b"\0" * 64)
        f.write(struct.pack("<I", len(entries)))
        ofs = 0
        for i, path, md5 in entries:
            f.write(struct.pack("<I", len(path)))
            f.write(path)
            f.write(struct.pack("<QQ", ofs, i.file_size))
            f.write(md5)
            f.write(struct.pack("<I", 0))  # file flags
            ofs += i.file_size
        assert f.tell() == index_size
        _copy_data(z, entries, f)


def _write_v1(z, entries, tmp):
    """Godot 3 pack: no flags/file_base, absolute offsets, paths padded to 4 bytes
    (as Godot 3's PCKPacker writes them)."""
    padded = [(i, path + b"\0" * (-len(path) % 4), md5) for i, path, md5 in entries]
    # Header: magic + version + engine(3) + 16 reserved + count.
    index_size = 4 + 4 + 12 + 64 + 4
    for _, path, _ in padded:
        index_size += 4 + len(path) + 8 + 8 + 16
    with open(tmp, "wb") as f:
        f.write(b"GDPC")
        f.write(struct.pack("<IIII", 1, 3, 0, 0))  # pack v1; engine 3.0.0 (never "newer")
        f.write(b"\0" * 64)
        f.write(struct.pack("<I", len(padded)))
        ofs = index_size
        for i, path, md5 in padded:
            f.write(struct.pack("<I", len(path)))
            f.write(path)
            f.write(struct.pack("<QQ", ofs, i.file_size))
            f.write(md5)
            ofs += i.file_size
        assert f.tell() == index_size
        _copy_data(z, entries, f)


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    apk = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) == 3 else os.path.splitext(apk)[0] + ".pck"

    with zipfile.ZipFile(apk) as z:
        infos = [i for i in z.infolist()
                 if i.filename.startswith(PREFIX) and not i.is_dir()
                 and not i.filename.startswith(SKIP_PREFIXES)]
        names = {i.filename for i in infos}
        if PREFIX + "project.binary" not in names:
            sys.exit("%s: no assets/project.binary - not a Godot export with loose assets "
                     "(it may embed a .pck instead: %s)" % (apk, ", ".join(n for n in names if n.endswith(".pck")) or "none found"))
        if any(n.startswith(PREFIX + ".godot/mono/") for n in names):
            print("warning: %s is a C# (Mono) project; the Switch build can't run C# scripts." % apk)

        has_godot4 = any(n.startswith(PREFIX + ".godot/") for n in names)
        has_godot3 = any(n.startswith(PREFIX + ".import/") for n in names)
        godot3 = has_godot3 and not has_godot4
        print("%s: Godot %d export -> pack v%d" % (apk, 3 if godot3 else 4, 1 if godot3 else 2))

        entries = []
        for i in sorted(infos, key=lambda i: i.filename):
            path = ("res://" + i.filename[len(PREFIX):]).encode()
            md5 = hashlib.md5()
            with z.open(i) as fh:
                for chunk in iter(lambda: fh.read(CHUNK), b""):
                    md5.update(chunk)
            entries.append((i, path, md5.digest()))

        if godot3:
            _write_v1(z, entries, out + ".tmp")
        else:
            _write_v2(z, entries, out + ".tmp")
        os.replace(out + ".tmp", out)

    print("wrote %s (%d files from %s)" % (out, len(entries), apk))


if __name__ == "__main__":
    main()
