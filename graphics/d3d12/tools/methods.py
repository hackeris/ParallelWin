import os
import re
from pathlib import Path

header = (Path(os.environ["PW_SDK"]) / "d3d12.h").read_text()
names = [
    "Device",
    "CommandQueue",
    "CommandAllocator",
    "CommandSignature",
    "GraphicsCommandList",
    "Fence",
    "Resource",
    "Heap",
    "DescriptorHeap",
    "QueryHeap",
    "RootSignature",
    "PipelineState",
]


def methods(kind):
    ty = "ID3D12" + kind + "Vtbl"
    content = header.split("typedef struct " + ty + " {")[1].split("} " + ty + ";")[0]
    content = (
        re.sub(r"/\*.*?\*/", "", content, flags=re.S)
        .replace("BEGIN_INTERFACE", "")
        .replace("END_INTERFACE", "")
    )
    for m in content.split(";"):
        m = " ".join(m.split())
        if not m:
            continue
        r = re.fullmatch(r"(.*) \(STDMETHODCALLTYPE \*(\w+)\)\((.*)\)", m)
        assert r, m
        yield r.group(1), r.group(2), r.group(3).strip()
