"""Fail on 68000 translation mismatches, interpreter fallbacks or missing entries.

Upstream --verify prints diagnostics but returns zero even on a mismatch;
this runner treats its counters as test assertions and saves a JSON report.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import time
from prepare_roms import ROOT


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--frames", type=int, default=19000)
    parser.add_argument("--input", type=Path, default=ROOT / "third_party/metalslug/tests/play_long.txt")
    args = parser.parse_args()
    binary = ROOT / "build/native/Release/mslug_host.exe"
    directory = ROOT / "build/validation"
    directory.mkdir(parents=True, exist_ok=True)
    command = [str(binary), "--headless", "--rom-path", str(ROOT / "build/roms"),
               "--frames", str(args.frames), "--input", str(args.input), "--verify",
               "--dump-misses", str(directory / "misses.txt")]
    begin = time.perf_counter()
    with (directory / "host.log").open("w", encoding="utf-8") as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, cwd=ROOT)
    log = (directory / "host.log").read_text(encoding="utf-8")
    verify = re.search(r"\[verify\] (\d+) blocks checked, (\d+) mismatches", log)
    execute = re.search(r"\[exec\] native blocks (\d+), interpreted instructions (\d+), (\d+) uncovered", log)
    passed = bool(result.returncode == 0 and verify and execute and
                  int(verify[1]) > 0 and int(verify[2]) == 0 and
                  int(execute[2]) == 0 and int(execute[3]) == 0)
    report = {"passed": passed, "frames": args.frames,
              "elapsed_seconds": round(time.perf_counter() - begin, 3),
              "binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
              "input_sha256": hashlib.sha256(args.input.read_bytes()).hexdigest(),
              "verified_blocks": int(verify[1]) if verify else None,
              "mismatches": int(verify[2]) if verify else None,
              "interpreted_instructions": int(execute[2]) if execute else None,
              "uncovered_entries": int(execute[3]) if execute else None,
              "scope": "PC reference: scripted first-mission gameplay/continues, not VDAC4 timing or all missions"}
    (directory / "host.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    if not passed:
        raise SystemExit("Verification failed; see build/validation/host.log")


if __name__ == "__main__": main()
