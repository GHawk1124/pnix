"""Create separately addressable zstd frames for lazy runtime installation."""
from pathlib import Path
import hashlib
import re
import subprocess
import sys
from zipfile import ZipFile

out = Path(sys.argv[1])
files = dict(arg.split("=", 1) for arg in sys.argv[2:])
version = subprocess.check_output([files["bwrap"], "--version"], text=True).strip()
match = re.fullmatch(r"bubblewrap (\d+)\.(\d+)\.(\d+)", version)
if not match or tuple(map(int, match.groups())) < (0, 12, 0):
    raise ValueError(f"need Bubblewrap >= 0.12.0 (CVE-2026-87766), got {version!r}")

# nix-portable is a self-extracting ZIP. Read only the static PRoot payload.
with ZipFile(files["proot"]) as archive:
    entry, = [p for p in archive.namelist() if p.endswith("-proot/bin/proot")]
    Path("proot").write_bytes(archive.read(entry))
files["proot"] = "proot"

with (out / "payload.S").open("w") as asm, (out / "payload.h").open("w") as hdr:
    print('.section .note.GNU-stack,"",@progbits\n.section .rodata', file=asm)
    for name, filename in files.items():
        path = Path(filename).resolve()
        if name != "cert":
            ph = subprocess.check_output(["readelf", "-l", path])
            if b"INTERP" in ph:
                raise ValueError(f"{path} needs a dynamic loader")
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        frame = out / f"{digest}.zst"
        if not frame.exists():
            subprocess.run(["zstd", "-q", "-9", "-o", frame, "--", path], check=True)
        print(f'.global blob_{name}\nblob_{name}:\n.incbin "{frame}"', file=asm)
        print(f'extern const unsigned char blob_{name}[];', file=hdr)
        print(f'static const Payload p_{name} = {{blob_{name}, {frame.stat().st_size}, '
              f'{path.stat().st_size}, "{digest}"}};', file=hdr)
