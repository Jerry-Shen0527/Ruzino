"""Compute the identity of the Windows CUDA SDK in the selected build environment."""

import ast
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import sysconfig


root = Path(__file__).resolve().parents[2]
recipe = root / "configure.py"
cuda_installer = root / ".github/scripts/install-windows-cuda.ps1"

inputs = {
    # Keep dependency URLs, flags and build/pack logic, without Python comments,
    # whitespace, or checkout-specific line endings.
    "recipe": ast.dump(ast.parse(recipe.read_text(encoding="utf-8"))),
    "package_recipes": {
        path: (root / path).read_text(encoding="utf-8")
        for path in (
            "cmake/dependencies/tetgen/CMakeLists.txt",
            "cmake/dependencies/imgui-file-dialog/CMakeLists.txt",
            "cmake/dependencies/render-addons/CMakeLists.txt",
            "cmake/dependencies/render-addons/imguizmo.cpp",
            "cmake/dependencies/render-addons/fidelityfx-lpm-numeric.patch",
            "source/Editor/GUI/include/GUI/ImGuizmo.h",
            "source/Editor/GUI/include/GUI/api.h",
            "cmake/dependencies/materialx_convolution/CMakeLists.txt",
            "external/stb_image/CMakeLists.txt",
            "external/stb_image/stb/stb_impl.cpp",
            "external/user_imgui/imgui_user_config.h",
            "source/Editor/GUI/include/GUI/ImGuiFileDialogConfig.h",
        )
    },
    "cuda_installer": cuda_installer.read_text(encoding="utf-8"),
    "imgui_revision": subprocess.check_output(
        ["git", "-C", str(root), "rev-parse", "HEAD:external/imgui"], text=True,
    ).strip(),
    "target": "windows-x64",
    "toolchain": {
        name: os.environ[name].rstrip("\\")
        for name in (
            "VCToolsVersion",
            "WindowsSDKVersion",
            "CUDA_VERSION",
            "CUDAARCHS",
            "SDK_VARIANT",
        )
    },
    "python": sys.version.split()[0],
    "python_abi": sysconfig.get_config_var("EXT_SUFFIX"),
}
print(hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest())
