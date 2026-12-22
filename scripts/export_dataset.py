#!/usr/bin/env python3
"""Validate and export one PatchIR view. A .zst suffix enables streaming Zstandard."""
import argparse
import json
import subprocess
import tempfile
from contextlib import contextmanager, ExitStack
from pathlib import Path

from generate_dataset import FORMATS, LEVELS, ROOT, complete, outputs, read_index


def unpack_mapping(packed):
    """Invert the column and range encoding without requiring a full mapping file."""
    if packed.get("version") != 1:
        raise ValueError("Unsupported compact mapping version")
    fields = ("kind", "before_opcode", "after_block")
    names, dictionary = packed["name"], packed["dictionary"]
    if any(len(packed[key]) != len(names) for key in fields):
        raise ValueError("Invalid column length")

    def index(value, offset):
        if value is None:
            return ""
        return f"i{value + offset}" if isinstance(value, int) else value

    pairs = []
    for a, b, count in packed["runs"]:
        if count < 1 or count + len(pairs) > len(names):
            raise ValueError("Invalid mapping range")
        if count > 1 and not (isinstance(a, int) and isinstance(b, int)):
            raise ValueError("Non-instruction range")
        for offset in range(count):
            i = len(pairs)
            row = dict(before=index(a, offset), after=index(b, offset), name=names[i])
            for key in fields:
                ident = packed[key][i]
                if not 0 <= ident < len(dictionary):
                    raise ValueError("Invalid dictionary index")
                row[key] = dictionary[ident]
            pairs.append(row)
    if len(pairs) != len(names):
        raise ValueError("Incomplete mapping")
    result = {key: packed[key] for key in ("constants", "layout_shifts", "moved_regions",
                                            "review_after")}
    if "path_normalizations" in packed:
        result["path_normalizations"] = packed["path_normalizations"]
    result["pairs"] = pairs
    return result


def projection(files):
    before, after, diff = (p.read_bytes() for p in files[:3])
    lines = diff.splitlines(keepends=True)
    if any(line[:1] not in (b" ", b"+", b"-") for line in lines):
        raise ValueError(f"Invalid prefix in {files[2]}")
    for sign, side in [(b"+", before), (b"-", after)]:
        if b"".join(line[1:] for line in lines if line[:1] != sign) != side:
            raise ValueError(f"Projection mismatch in {files[2]}")
    return diff


def validate(directory, fn, mode):
    files = outputs(directory, fn, mode)
    if not complete(files, mode):
        raise ValueError(f"Missing or unverified {mode} output in {directory}")
    validation = json.loads(files[-1].read_bytes())
    if not validation.get("canonical_roundtrip"):
        raise ValueError(f"Unverified LLVM input in {directory}")
    actual = validation.get("format", "full")
    available = FORMATS[:-1] if actual == "all" else (mode,)
    views = {v: projection(outputs(directory, fn, v)) for v in available}
    packed = None
    if actual != "full":
        packed = json.loads(outputs(directory, fn, "compact")[3].read_bytes())
        decoded = unpack_mapping(packed)
        if actual == "all":
            full = json.loads(outputs(directory, fn, "full")[3].read_bytes())
            if decoded != full:
                raise ValueError(f"Mapping mismatch in {directory}")
            lines = views["compact"].splitlines(True)
            selected = []
            end = 0
            for start, count in packed["view"]["focused_ranges"]:
                if start < end or count < 1 or start + count > len(lines):
                    raise ValueError(f"Invalid selection in {directory}")
                end = start + count
                selected.extend(lines[start:end])
            if b"".join(selected) != views["focused"] or any(
                [l for l in lines if l.startswith(sign)] !=
                [l for l in selected if l.startswith(sign)] for sign in (b"+", b"-")
            ):
                raise ValueError(f"Focused change mismatch in {directory}")
    return views[mode], packed


@contextmanager
def writer(path):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=path.parent) as temp:
        target = Path(temp) / "rows"
        with target.open("wb") as stream:
            proc = None
            if path.suffix == ".zst":
                proc = subprocess.Popen(["zstd", "-q", "-c", "-6"],
                                        stdin=subprocess.PIPE, stdout=stream)
            try:
                def write(row):
                    data = json.dumps(row, ensure_ascii=False, separators=(",", ":"))
                    (proc.stdin if proc else stream).write((data + "\n").encode())
                yield write
            finally:
                if proc:
                    try:
                        proc.stdin.close()
                    finally:
                        if proc.wait():
                            raise RuntimeError(f"zstd failed for {path}")
        target.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "patch-dataset")
    parser.add_argument("--dataset", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="Training .jsonl or .jsonl.zst")
    parser.add_argument("--mapping-output", type=Path, help="Separate packed mapping stream")
    parser.add_argument("--limit", type=int)
    parser.add_argument("--format", choices=FORMATS[:-1], default="focused")
    parser.add_argument("--no-dedup", action="store_true")
    args = parser.parse_args()
    if args.limit is not None and args.limit < 1:
        parser.error("limit must be positive")
    if args.mapping_output and args.output.resolve() == args.mapping_output.resolve():
        parser.error("training and mapping paths must differ")
    for dest in (args.output, args.mapping_output):
        if dest and (dest.resolve().is_relative_to(args.source.resolve()) or
                     dest.resolve().is_relative_to(args.dataset.resolve())):
            parser.error("export files must be outside the source and dataset directories")
    count = 0
    items = read_index(args.source, args.limit)
    with ExitStack() as stack:
        write = stack.enter_context(writer(args.output))
        mapping = stack.enter_context(writer(args.mapping_output)) if args.mapping_output else None
        for folder, fn in items.items():
            groups = {}
            for level in LEVELS:
                diff, packed = validate(args.dataset / folder / level, fn, args.format)
                key = (diff, level if args.no_dedup else None)
                groups.setdefault(key, []).append(level)
                if mapping:
                    if packed is None:
                        raise ValueError("Packed mapping requires compact, focused or all generation")
                    mapping(dict(folder=str(folder), function=fn, level=level, mapping=packed))
            for (diff, _), levels in groups.items():
                write(dict(folder=str(folder), function=fn, optimization_levels=levels,
                           format=args.format, patchir_diff=diff.decode("utf-8")))
                count += 1
    print(f"{len(items)} samples, {len(items)*len(LEVELS)} tasks, {count} exported records")


if __name__ == "__main__":
    main()
