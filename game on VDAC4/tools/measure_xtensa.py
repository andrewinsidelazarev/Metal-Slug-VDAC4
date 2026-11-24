"""Compile translated ROM pages for ESP32-S3 and measure their real section sizes.

This is a target object build, not a runnable game/ELF. Firmware, runtime,
graphics caches, program data and audio require additional PSRAM.
"""
from concurrent.futures import ThreadPoolExecutor
import argparse
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
TOOLCHAIN = Path(r"E:\zx\esp\.espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--opt", choices=["s", "2"], default="s")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    generated = ROOT / "build/native/generated"
    output = ROOT / f"build/xtensa-target-O{args.opt}"
    output.mkdir(parents=True, exist_ok=True)
    sources = sorted(generated.glob("recomp_[0-9][0-9].c"))
    if len(sources) != 16:
        raise RuntimeError("Build the host/code generator first")

    def compile_page(source: Path) -> dict:
        target = output / (source.stem + ".o")
        command = [str(TOOLCHAIN / "xtensa-esp32s3-elf-gcc.exe"), "-c", str(source),
                   "-o", str(target), f"-O{args.opt}", "-std=c11", "-fPIC", "-mlongcalls",
                   "-ffunction-sections", "-fdata-sections", "-DNDEBUG", "-DNG_TARGET",
                   "-I" + str(ROOT / "third_party/metalslug/neogeorecomp/include"),
                   "-I" + str(generated)]
        run = subprocess.run(command, capture_output=True, text=True)
        (output / (source.stem + ".log")).write_text(run.stdout + run.stderr, encoding="utf-8")
        if run.returncode:
            raise RuntimeError(f"Xtensa compile failed: {source.name}\n{run.stderr[-3000:]}")
        sizes = subprocess.check_output(
            [str(TOOLCHAIN / "xtensa-esp32s3-elf-size.exe"), str(target)], text=True)
        fields = sizes.splitlines()[-1].split()
        result = dict(zip(("text", "data", "bss"), map(int, fields[:3])))
        print(source.name, result, flush=True)
        return result

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(compile_page, sources))
    totals = {key: sum(row[key] for row in results) for key in ("text", "data", "bss")}
    report = {"target": "ESP32-S3 Xtensa", "optimization": "-O" + args.opt,
              "rom_page_objects": len(sources), "sections": totals,
              "note": "Translated logic only; no runtime or graphics/audio buffers included."}
    (output / "sizes.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
