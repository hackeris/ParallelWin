"""Use the pinned Zig Windows headers for typed PE COM vtables."""

import os
import re
from pathlib import Path

from methods import methods, names

folder = Path(os.environ["PW_GUEST"])
guest = (
    (folder / "d3d12.c").read_text()
    + (folder / "guest-pipeline.inc").read_text()
    + (folder / "guest-events.inc").read_text()
    + (folder / "guest-texture.inc").read_text()
    + (folder / "guest-descriptors.inc").read_text()
    + (folder / "guest-bundle.inc").read_text()
)
declarations = []
definitions = []
for name in names:
    cl = "ID3D12" + name
    declarations.append(f"static {cl}Vtbl table_{name};")
    entries = []
    for result, m, args in methods(name):
        proc = name + "_" + m
        sig = f"static {result} STDMETHODCALLTYPE {proc}({args})"
        entries.append(f"    .{m}={proc},")
        if re.search(r"\b" + proc + r"\s*\(", guest):
            continue
        if m == "QueryInterface":
            body = "return query((obj*)This,riid,ppvObject);"
        elif m == "AddRef":
            body = "return retain((obj*)This);"
        elif m == "Release":
            body = "return release((obj*)This);"
        elif m == "GetDevice":
            body = "return query(((obj*)This)->owner,riid,device);"
        elif m == "SetName":
            body = "return set_name((obj*)This,name);"
        else:
            body = (
                f'unsupported((obj*)This,"{proc}",'
                + ("TRUE" if result == "void" or result.endswith("*") else "FALSE")
                + ");"
            )
            if result == "HRESULT":
                body += "return E_NOTIMPL;"
            elif result == "void":
                pass
            elif result.endswith("*"):
                assert "__ret" in args
                body += "memset(__ret,0,sizeof(*__ret));return __ret;"
            else:
                body += "return 0;"
        definitions.append(sig + " { " + body + " }")
    definitions += ["static " + cl + "Vtbl table_" + name + " = {", *entries, "};"]
Path("com-methods.h").write_text("\n".join(declarations) + "\n")
Path("com-tables.h").write_text("\n".join(definitions) + "\n")
