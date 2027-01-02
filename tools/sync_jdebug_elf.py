"""Align Ozone .jdebug File.Open ELF path with the latest/new firmware ELF.

默认从当前仓库的 release/*/artifacts、release/*/.build 与 build/ 中按修改时间
选择最新的有效 ELF，改写 SD_dbg.jdebug 的 File.Open 行（保留原有换行风格）。
package_release.py 在发布新版本后会调用本模块，把 .jdebug 对齐到发布 ELF。

用法:
  py -3 tools/sync_jdebug_elf.py                 # 自动选最新 ELF 并更新 SD_dbg.jdebug
  py -3 tools/sync_jdebug_elf.py --list          # 列出候选 ELF、时间与当前选择
  py -3 tools/sync_jdebug_elf.py --dry-run       # 只显示将写入的路径
  py -3 tools/sync_jdebug_elf.py --build-dir release/<ver>/.build
  py -3 tools/sync_jdebug_elf.py --release <ver>
  py -3 tools/sync_jdebug_elf.py --elf path/to/Shoot_Detect_CMZY26.elf
  py -3 tools/sync_jdebug_elf.py --jdebug path/to/SD_dbg.jdebug
"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path

ELF_NAME = "Shoot_Detect_CMZY26.elf"
DEFAULT_JDEBUG = "SD_dbg.jdebug"
ROOT = Path(__file__).resolve().parents[1]


@dataclass
class Candidate:
    path: Path
    mtime_ns: int
    kind: str  # artifacts / build / root_build


@dataclass
class SyncResult:
    jdebug: Path
    old_target: str | None
    new_target: str
    changed: bool


def is_valid_elf(path: Path) -> bool:
    try:
        with path.open("rb") as fp:
            header = fp.read(20)
    except OSError:
        return False
    if len(header) < 20 or header[:4] != b"\x7fELF":
        return False
    # ELF32, little-endian, ARM (EM_ARM=40)
    return header[4] == 1 and header[5] == 1 and int.from_bytes(header[18:20], "little") == 40


def discover_candidates(root: Path) -> list[Candidate]:
    paths: list[tuple[Path, str]] = []
    for pattern, kind in (
        ("release/*/artifacts/" + ELF_NAME, "artifacts"),
        ("release/*/.build/" + ELF_NAME, "build"),
        ("build/" + ELF_NAME, "root_build"),
    ):
        for p in root.glob(pattern):
            if p.is_file() and is_valid_elf(p):
                paths.append((p.resolve(), kind))
    # 去重（release 下变体/符号链接可能重复）
    seen: dict[Path, str] = {}
    for p, kind in paths:
        if p not in seen or kind == "artifacts":
            seen[p] = kind
    result = [Candidate(p, p.stat().st_mtime_ns, kind) for p, kind in seen.items()]
    # 同一修改时间优先 artifacts（package_release copy2 保留源 mtime）
    rank = {"artifacts": 2, "build": 1, "root_build": 0}
    result.sort(key=lambda c: (c.mtime_ns, rank[c.kind], str(c.path)), reverse=True)
    return result


def select_elf(root: Path, *, elf: str | None = None, build_dir: str | None = None,
               release: str | None = None) -> Path:
    if elf:
        candidate = Path(elf)
        if not candidate.is_absolute():
            candidate = (Path.cwd() / candidate)
        candidate = candidate.resolve()
        if not candidate.is_file() or not is_valid_elf(candidate):
            raise SystemExit(f"Not a valid STM32 ELF32 file: {candidate}")
        return candidate
    if build_dir:
        candidate = Path(build_dir)
        if not candidate.is_absolute():
            candidate = root / candidate
        candidate = (candidate / ELF_NAME).resolve()
        if not candidate.is_file() or not is_valid_elf(candidate):
            raise SystemExit(f"Not a valid STM32 ELF32 file: {candidate}")
        return candidate
    if release:
        release_dir = Path(release)
        if not release_dir.is_absolute():
            release_dir = root / "release" / release_dir
        for p in (release_dir / "artifacts" / ELF_NAME, release_dir / ".build" / ELF_NAME):
            if p.is_file() and is_valid_elf(p):
                return p.resolve()
        raise SystemExit(f"No valid ELF in release directory: {release_dir}")
    candidates = discover_candidates(root)
    if not candidates:
        raise SystemExit(f"No valid {ELF_NAME} found under {root} (release/*/artifacts, release/*/.build, build/)")
    return candidates[0].path


def target_expr(root: Path, elf: Path) -> str:
    try:
        rel = elf.resolve().relative_to(root.resolve())
        return "$(ProjectDir)/" + rel.as_posix()
    except ValueError:
        return elf.resolve().as_posix()


def sync_jdebug(root: Path | None = None, elf: Path | None = None,
                jdebug: Path | None = None, *, dry_run: bool = False) -> SyncResult:
    root = (root or ROOT).resolve()
    jdebug_path = Path(jdebug) if jdebug is not None else root / DEFAULT_JDEBUG
    if not jdebug_path.is_absolute():
        jdebug_path = (root / jdebug_path).resolve()
    if not jdebug_path.is_file():
        raise FileNotFoundError(f"Ozone project file not found: {jdebug_path}")
    selected = Path(elf).resolve() if elf is not None else select_elf(root)
    new_expr = target_expr(root, selected)
    raw = jdebug_path.read_bytes()
    text = raw.decode("utf-8")
    pattern = re.compile(r'(?m)^([ \t]*File\.Open[ \t]*\(")([^"]*)("\);)')
    matches = list(pattern.finditer(text))
    if matches:
        old_expr = matches[0].group(2)
        new_text = pattern.sub(lambda m: m.group(1) + new_expr + m.group(3), text, count=1)
    else:
        old_expr = None
        # 没有 File.Open 时插到 Edit.SysVar 之后；不要破坏 OnProjectLoad 其他内容。
        sysvar = re.search(r'(?m)^([ \t]*Edit\.SysVar[^\r\n]*\r?\n)', text)
        if sysvar is None:
            raise ValueError(f"No File.Open or Edit.SysVar line in {jdebug_path}")
        line_ending = "\r\n" if "\r\n" in text else "\n"
        insert = sysvar.end()
        new_text = (text[:insert] +
                    f'  File.Open ("{new_expr}");{line_ending}' +
                    text[insert:])
    changed = new_text != text
    if changed and not dry_run:
        tmp = jdebug_path.with_suffix(jdebug_path.suffix + ".tmp")
        tmp.write_bytes(new_text.encode("utf-8"))
        tmp.replace(jdebug_path)
    return SyncResult(jdebug_path, old_expr, new_expr, changed)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--jdebug", help=f"Ozone project file (default: <repo>/{DEFAULT_JDEBUG})")
    parser.add_argument("--elf", help="explicit ELF path")
    parser.add_argument("--build-dir", help="build directory containing " + ELF_NAME)
    parser.add_argument("--release", help="release directory name or path")
    parser.add_argument("--list", action="store_true", help="list candidate ELF files and exit")
    parser.add_argument("--dry-run", action="store_true", help="show result without editing .jdebug")
    args = parser.parse_args(argv)

    if args.list:
        candidates = discover_candidates(ROOT)
        if not candidates:
            print("No valid ELF candidates found.")
            return 1
        selected = select_elf(ROOT, elf=args.elf, build_dir=args.build_dir, release=args.release)
        for c in candidates:
            mark = "*" if c.path == selected else " "
            rel = target_expr(ROOT, c.path)
            print(f"{mark} {c.kind:10s} {c.path}  ({rel})")
        return 0

    selected = select_elf(ROOT, elf=args.elf, build_dir=args.build_dir, release=args.release)
    try:
        result = sync_jdebug(ROOT, selected, args.jdebug, dry_run=args.dry_run)
    except (OSError, ValueError) as exc:
        print(f"sync_jdebug_elf: {exc}", file=sys.stderr)
        return 2
    if args.dry_run:
        action = "would update" if result.changed else "already aligned (dry-run)"
    else:
        action = "updated" if result.changed else "already aligned"
    print(f"{result.jdebug}: {action}")
    if result.old_target != result.new_target:
        print(f"  {result.old_target!r} -> {result.new_target!r}")
    else:
        print(f"  {result.new_target}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
