import os
import subprocess
from pathlib import Path

s = (Path(os.environ["VKD3D_SRC"]) / "tests/d3d12_test_utils.h").read_text()
code = "/* Generated from vkd3d-proton tests/d3d12_test_utils.h, LGPL-2.1-or-later. */\n"
for tag, suffix in [("dxbc", ""), ("dxil", "_dxil")]:
    start = s.index("static inline void init_pipeline_state_desc" + suffix + "(")
    part = s[start : s.index("    init_pipeline_state_desc_shaders(desc,", start)]
    for stage in ["vs", "ps"]:
        line = next(x for x in part.splitlines() if " " + stage + "_code[]" in x)
        source = part[part.index(line) :]
        code += (
            source[: source.index("};") + 2].replace(stage + "_code[]", tag + "_" + stage + "[]") + "\n"
        )
graphics = [
    (program, stage, stage + "_main", program + "_" + stage)
    for program in ("vertex", "texture", "constant", "pair", "mrt")
    for stage in ("vs", "ps")
]
graphics.append(("pair", "vs", "vs_constant", "pair_constant_vs"))
graphics.extend(("material", stage, stage + "_main", "material_" + stage) for stage in ("vs", "ps"))
compute = [(program, "cs", "main", program + "_dxil") for program in ("transform", "transform_cbv", "sparse")]
compute.extend(("optional", "cs", op + "_main", op + "_dxil") for op in ("wave", "int64"))
compute.extend(("storage", "cs", "main_" + t, "storage_" + t)
               for t in ("float", "float4", "uint", "uint4", "int", "int4"))
for program, stage, entry, name in graphics + compute:
    subprocess.run(
        [
            os.environ.get("DXC", "dxc"),
            "-T",
            stage + "_6_0",
            "-E",
            entry,
            "-O3",
            "-Qstrip_debug",
            "-Qstrip_reflect",
            "-Fo",
            name + ".dxil",
            str(Path(os.environ["PW_TESTS"]) / (program + ".hlsl")),
        ],
        check=True,
    )
    code += (
        "static const BYTE "
        + name
        + "[]={"
        + ",".join(hex(x) for x in Path(name + ".dxil").read_bytes())
        + "};\n"
    )
Path("fixture.h").write_text(code)
