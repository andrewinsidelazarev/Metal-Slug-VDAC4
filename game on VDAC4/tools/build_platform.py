"""Compile the asynchronous VDAC4/input platform modules for ESP32-S3."""
import json
from pathlib import Path
import subprocess
from measure_xtensa import ROOT, TOOLCHAIN


def main() -> None:
    output = ROOT / "build/platform"
    output.mkdir(parents=True, exist_ok=True)
    sizes = {}
    for name in ("async_assets", "controls", "vdac4_asset_worker"):
        target = output / (name + ".o")
        command = [str(TOOLCHAIN / "xtensa-esp32s3-elf-g++.exe"), "-std=c++17", "-Os",
                   "-fPIC", "-mlongcalls", "-fno-exceptions", "-fno-rtti", "-DNG_TARGET",
                   "-I" + str(ROOT / "include"), "-I" + str(ROOT / "third_party/vdac4_sdk"),
                   "-c", str(ROOT / "src" / (name + ".cpp")), "-o", str(target)]
        subprocess.run(command, check=True)
        result = subprocess.check_output(
            [str(TOOLCHAIN / "xtensa-esp32s3-elf-size.exe"), str(target)], text=True)
        sizes[name] = dict(zip(("text", "data", "bss"), map(int, result.splitlines()[-1].split()[:3])))
    (output / "sizes.json").write_text(json.dumps(sizes, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(sizes, indent=2))


if __name__ == "__main__": main()
