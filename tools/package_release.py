"""Publish HEX separately from BIN/ELF, keeping build products in ignored .build directories."""
from pathlib import Path
import argparse
import hashlib
import shutil

try:
    from sync_jdebug_elf import sync_jdebug
except ImportError:  # 以模块方式导入时从同级目录加载
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from sync_jdebug_elf import sync_jdebug

ROOT = Path(__file__).resolve().parents[1]
RELEASE = (ROOT / "release").resolve()
TARGET = "Shoot_Detect_CMZY26"


def checksum(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("output_dir", type=Path)
    args = parser.parse_args()
    build = args.build_dir.resolve()
    output = args.output_dir.resolve()
    if not output.is_relative_to(RELEASE) or output == RELEASE or ".build" in output.parts:
        raise SystemExit("Output must be a version/variant directory under release, outside .build")
    if build == output or build.is_relative_to(output / "artifacts"):
        raise SystemExit("Build directory must be separate from published artifacts")
    pairs = [(build / (TARGET + extension),
              (output if extension == ".hex" else output / "artifacts") / (TARGET + extension))
             for extension in (".hex", ".bin", ".elf")]
    # Validate the whole batch before copying; never replace a different existing release image.
    for source, destination in pairs:
        if not source.is_file():
            raise SystemExit(f"Missing build artifact: {source}")
        if destination.exists() and checksum(source) != checksum(destination):
            raise SystemExit(f"Different published artifact already exists; use a new release: {destination}")
    for source, destination in pairs:
        destination.parent.mkdir(parents=True, exist_ok=True)
        if not destination.exists():
            shutil.copy2(source, destination)
    entries = [destination for _, destination in pairs]
    entries += [p for p in sorted(output.glob("*.md")) if p.is_file()]
    (output / "SHA256SUMS").write_text(
        "".join(f"{checksum(p)}  {p.relative_to(output).as_posix()}\n" for p in entries), encoding="ascii")
    print(f"Published HEX: {pairs[0][1]}")
    print(f"BIN/ELF: {output / 'artifacts'}")
    print(f"Verified {len(entries)} release files; build outputs retained in {build}")
    # 每次发布后自动把 Ozone 工程的 File.Open 对齐到本版发布 ELF。
    try:
        synced = sync_jdebug(ROOT, pairs[2][1])
        state = "updated" if synced.changed else "already aligned"
        print(f"Ozone {synced.jdebug.name} {state}: {synced.new_target}")
    except (OSError, ValueError) as exc:
        print(f"Warning: could not align Ozone .jdebug: {exc}")


if __name__ == "__main__":
    main()
