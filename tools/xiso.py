"""Extracts the game from an Xbox 360 disc image (.iso), for `setup.py --game <file>.iso`.

    python tools/xiso.py list <game.iso>
    python tools/xiso.py extract <game.iso> <folder>

The graphical installer does the same before Python is there (launcher/xiso.cpp, which describes the
format); tests/unit/test_xiso.py checks both against the same images. The .iso is only read.
"""
import argparse
import os
import struct
import sys
from pathlib import Path

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
PARTITIONS = (0, 0xFD90000, 0x2080000, 0x18300000)  # only the game partition, then XGD2, XGD3, XGD1 discs
FOLDER = 0x10
MAX_FOLDER_BYTES = 16 << 20
MAX_DEPTH = 32
SKIP = "$systemupdate/"  # the console's own update, not the game


class XisoError(Exception):
    pass


class Image:
    """files: [(path on the disc, offset in the image, size)]"""

    def __init__(self, path):
        self.file = open(path, "rb")
        self.size = os.path.getsize(path)
        self.files = []
        try:
            self._open()
        except BaseException:
            self.close()
            raise

    def _open(self):
        for partition in PARTITIONS:
            header = self.read(partition + 32 * SECTOR, 28)
            if header and header.startswith(MAGIC):
                self.partition = partition
                sector, size = struct.unpack_from("<II", header, 20)
                self._folder(partition + sector * SECTOR, size, "", 0)
                return
        raise XisoError("não é uma imagem de disco de Xbox 360")

    def close(self):
        self.file.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def read(self, offset, size):
        if offset + size > self.size:
            return None
        self.file.seek(offset)
        return self.file.read(size)

    def _folder(self, offset, size, prefix, depth):
        if not size:
            return
        table = self.read(offset, size) if size <= MAX_FOLDER_BYTES and depth <= MAX_DEPTH else None
        if table is None:
            raise XisoError("a imagem está danificada ou incompleta")
        seen, pending = set(), [0]
        while pending:
            at = pending.pop()
            if at + 14 > size or at in seen:
                continue
            seen.add(at)
            left, right, sector, length, attributes, name_length = struct.unpack_from("<HHIIBB", table, at)
            if left == 0xFFFF:  # padding
                continue
            raw = table[at + 14:at + 14 + name_length]
            data = self.partition + sector * SECTOR
            if len(raw) != name_length:
                raise XisoError("a imagem está danificada ou incompleta")
            if not raw or raw in (b".", b"..") or any(c < 0x20 or c > 0x7E or c in b'/\\:*?"<>|' for c in raw):
                raise XisoError("a imagem tem um nome de arquivo inválido")
            name = prefix + raw.decode("ascii")
            if attributes & FOLDER:
                self._folder(data, length, name + "/", depth + 1)
            elif data + length > self.size:
                raise XisoError("a imagem está danificada ou incompleta")
            else:
                self.files.append((name, data, length))
            pending += [child * 4 for child in (left, right) if child]

    def extract(self, folder, progress=None):
        """Every file of the game under `folder`; one already there with its size is kept."""
        files = [f for f in self.files if not f[0].lower().startswith(SKIP)]
        total, done = sum(f[2] for f in files) or 1, 0
        for name, offset, size in sorted(files, key=lambda f: f[0].lower() != "default.xex"):
            target = Path(folder) / name
            if not (target.is_file() and target.stat().st_size == size):
                target.parent.mkdir(parents=True, exist_ok=True)
                part = target.with_name(target.name + ".part")
                try:
                    with open(part, "wb") as out:
                        for at in range(0, size, 4 << 20):
                            out.write(self.read(offset + at, min(4 << 20, size - at)))
                            if progress:
                                progress((done + at) / total)
                    part.replace(target)
                finally:
                    part.unlink(missing_ok=True)
            done += size
            if progress:
                progress(done / total)


def default_folder(iso):
    """Next to the .iso, as the graphical installer does."""
    iso = Path(iso)
    return iso.with_name(iso.stem + " (game files)")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=("list", "extract"))
    p.add_argument("iso")
    p.add_argument("folder", nargs="?")
    args = p.parse_args()
    try:
        with Image(args.iso) as image:
            if args.command == "list":
                for name, _, size in sorted(image.files):
                    print(f"{size:>12}  {name}")
            else:
                folder = Path(args.folder) if args.folder else default_folder(args.iso)
                image.extract(folder)
                print(folder)
    except (XisoError, OSError) as error:
        print(f"{args.iso}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
