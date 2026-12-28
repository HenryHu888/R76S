#!/usr/bin/python3
"""Embed matching GLSL ES and validated SPIR-V code in a build-local header."""
import struct
import subprocess
from pathlib import Path

here = Path(__file__).resolve().parent
result = ["#pragma once", "#include <cstdint>"]
for kind, filename in (("vert", "fullscreen.vert"), ("frag", "pattern.frag")):
    body = (here / filename).read_text(encoding="ascii")
    vkpath = Path(filename)
    vkpath.write_text("#version 450\n#define R76S_VULKAN 1\n" + body, encoding="ascii")
    output = Path(filename + ".spv")
    subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.0", "-o", output, vkpath], check=True)
    subprocess.run(["spirv-val", "--target-env", "vulkan1.0", output], check=True)
    binary = output.read_bytes()
    words = struct.unpack(f"<{len(binary)//4}I", binary)
    if words[0] != 0x07230203:
        raise ValueError("Invalid SPIR-V")
    result.append(f'inline constexpr char es_{kind}[] = R"essl(#version 300 es\n{body})essl";')
    result.append("inline constexpr uint32_t vk_" + kind + "[] = {" +
                  ",".join(hex(v) for v in words) + "};")
Path("shaders.h").write_text("\n".join(result) + "\n", encoding="ascii")
