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
    + (folder / "guest-query.inc").read_text()
    + (folder / "guest-indirect.inc").read_text()
    + (folder / "guest-texture.inc").read_text()
    + (folder / "guest-descriptors.inc").read_text()
    + (folder / "guest-bundle.inc").read_text()
)
declarations = []
definitions = []
# Use the SDK's full derived vtable. Forward inherited slots through
# typed thunks so the compiler checks every parameter (including __ret)
# and no C calling convention is inferred from a pointer cast.
extensions = {"Device": "Device1", "GraphicsCommandList": "GraphicsCommandList2"}
for name in names:
    cl = "ID3D12" + name
    extended = extensions.get(name, name)
    full = "ID3D12" + extended
    declarations.append(f"static {full}Vtbl table_{name};")
    entries = []
    base = list(methods(name))
    for index, (result, m, args) in enumerate(methods(extended)):
        inherited = name != extended and index < len(base)
        proc = (name if inherited else extended) + "_" + m
        if inherited:
            base_result, base_name, base_args = base[index]
            assert (result, m) == (base_result, base_name)
            assert args.replace(full + " *This", cl + " *This") == base_args
            args = base_args
        sig = f"static {result} STDMETHODCALLTYPE {proc}({args})"
        entries.append(f"    .{m}={extended}_{m},")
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
    if name != extended:
        for result, m, args in list(methods(extended))[:len(base)]:
            passed = [f"({cl} *)This"]
            for arg in args.split(",")[1:]:
                passed.append(re.search(r"(\w+)(?:\[\d+\])?$", arg).group(1))
            prefix = "" if result == "void" else "return "
            definitions.append(
                f"static {result} STDMETHODCALLTYPE {extended}_{m}({args}) "
                f"{{ {prefix}{name}_{m}({', '.join(passed)}); }}"
            )
    definitions += ["static " + full + "Vtbl table_" + name + " = {", *entries, "};"]
Path("com-methods.h").write_text("\n".join(declarations) + "\n")
Path("com-tables.h").write_text("\n".join(definitions) + "\n")
