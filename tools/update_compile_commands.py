"""Refresh clangd indexing from Makefile/app.mk without building or deleting outputs."""
from pathlib import Path
import json
import shlex
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    output = subprocess.check_output(["make", "-Bn", "BUILD_DIR=build"], cwd=ROOT, text=True)
    entries = []
    for command in output.splitlines():
        if not command.startswith("arm-none-eabi-gcc -c "):
            continue
        arguments = shlex.split(command)
        source = next((arg for arg in arguments if arg.endswith(".c")), None)
        if source is not None:
            entries.append({"directory": str(ROOT), "file": str(ROOT / source), "command": command})
    if not entries:
        raise SystemExit("No C compilation commands found")
    (ROOT / "compile_commands.json").write_text(json.dumps(entries, indent=2) + "\n", encoding="utf-8")
    print(f"Updated compile_commands.json: {len(entries)} C sources")


if __name__ == "__main__":
    main()
