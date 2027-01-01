"""Refresh the driver table from the NVIDIA sources pinned by nixpkgs."""
from pathlib import Path
import re
import sys


def libraries(source, declaration):
    # Both upstream tables are comma-separated string literals with comments.
    text = re.sub(r"/\*.*?\*/|//[^\n]*", "", source.read_text(), flags=re.S)
    _, found, rest = text.partition(declaration)
    body, end, _ = rest.partition("}")
    if not found or not end:
        raise ValueError(f"{source}: missing table {declaration!r}")
    names = set()
    for row in body.strip().removesuffix(",").split(","):
        entry = re.fullmatch(r'"(lib(?:cuda\w*|nvidia-[\w-]+|dxcore)\.so)(?:\.\*)?"', row.strip())
        if not entry:
            raise ValueError(f"{source}: unexpected library {row!r}")
        names.add(entry[1])
    return names


container, toolkit = map(Path, sys.argv[1:])
names = libraries(container, "compute_libs[] = {")
names |= libraries(container, "dxcore_libs[] = {")
names |= libraries(container, "utility_libs[] = {") & {"libnvidia-ml.so"}
names |= libraries(toolkit, "legacyNVMMLibrary := []string{")
if not {"libcuda.so", "libnvidia-ml.so", "libnvidia-ptxjitcompiler.so"} <= names:
    raise ValueError("NVIDIA tables no longer cover CUDA, NVML and PTX JIT")
print("/* Generated from the locked NVIDIA sources by tools/nvidia.py. */")
for name in sorted(names):
    print(f'"{name}",')
