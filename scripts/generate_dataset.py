#!/usr/bin/env python3
"""Generate verified PatchIR for each indexed function at O0 through O3."""

import argparse
import json
import os
import subprocess
import tempfile
from collections import Counter
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
from pathlib import Path


ROOT = Path("/home/jiang/projects/patchdec")
BINARY = Path(__file__).resolve().parents[1] / "build" / "patchir"
LEVELS = ("O0", "O1", "O2", "O3")
SUFFIXES = ("patchir_before", "patchir_after", "patchir_diff",
            "mapping.json", "stats.json", "validation.json")


def read_index(source, limit=None):
    items = {}
    with (source / "index.jsonl").open(encoding="utf-8") as index:
        for line_no, line in enumerate(index, 1):
            row = json.loads(line)
            folder, function = Path(row["folder"]), row["function"]
            if (folder.is_absolute() or len(folder.parts) != 2
                    or ".." in folder.parts or folder in items
                    or not isinstance(function, str) or not function.strip()):
                raise ValueError(f"Invalid or duplicate index entry at line {line_no}")
            items[folder] = function
            if len(items) == limit:
                break
    return items


FORMATS = ("full", "compact", "focused", "all")


def suffixes(mode):
    views = FORMATS[:-1] if mode == "all" else (mode,)
    result = []
    for view in views:
        prefix = "" if view == "full" else view + "."
        result.extend(prefix + ext for ext in SUFFIXES[:3])
    if "full" in views:
        result.append("mapping.json")
    if mode != "full":
        result.append("compact.mapping.json")
    return result + list(SUFFIXES[-2:])


def outputs(directory, function, mode="full"):
    # Mirror safe() in src/Driver.h for LLVM names containing special bytes.
    stem = "".join(chr(b) if chr(b).isascii() and
                   (chr(b).isalnum() or chr(b) in "._-")
                   else f"%{b:02X}" for b in function.encode("utf-8"))
    return [directory / f"{stem}.{suffix}" for suffix in suffixes(mode)]


def complete(files, mode="full"):
    try:
        # One side may legitimately be empty for added/deleted functions.
        validation = json.loads(files[-1].read_text(encoding="utf-8"))
        if not isinstance(validation, dict):
            return False
        actual = validation.get("format", "full")
        return (validation["status"] == "pass" and actual in (mode, "all")
                and (mode == "full" or validation.get("view_projection") is True)
                and all(p.is_file() and (p.suffix in (".patchir_before", ".patchir_after")
                                        or p.stat().st_size > 0) for p in files))
    except (OSError, ValueError, KeyError, TypeError):
        return False


def generate(args, folder, function, level):
    src = args.source / folder
    dest = args.output / folder / level
    before, after = (src / f"{side}_{level}.ll" for side in ("before", "after"))
    for path in (before, after):
        if not path.is_file():
            raise FileNotFoundError(path)
    if not dest.resolve().is_relative_to(args.output):
        raise ValueError(f"Output path escapes dataset root: {dest}")
    files = outputs(dest, function, args.format)
    if not args.force and complete(files, args.format):
        return "skipped"

    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent, prefix=f".{level}-") as tmp:
        cmd = [str(args.binary), "--before", str(before), "--after", str(after),
               f"--function={function}", "--out-dir", tmp, "--verify", "--format", args.format]
        def invoke(command):
            return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, errors="replace", timeout=args.timeout)

        try:
            proc = invoke(cmd)
        except subprocess.TimeoutExpired:
            if not args.retry_timeouts:
                raise
            print(f"Timeout: {folder}/{level}, retrying with --search-level=0", flush=True)
            proc = invoke(cmd + ["--search-level=0"])
        if proc.returncode:
            raise RuntimeError(f"exit {proc.returncode}: {proc.stdout[-4000:].strip()}")
        generated = outputs(Path(tmp), function, args.format)
        if not complete(generated, args.format):
            raise RuntimeError("Incomplete or unverified PatchIR output")
        dest.mkdir(exist_ok=True)
        # Publish validation last so interrupted replacements are retried.
        files[-1].unlink(missing_ok=True)
        for new, final in zip(generated, files):
            new.replace(final)
    return "generated"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "patch-dataset")
    parser.add_argument("--output", type=Path, default=ROOT / "patchir-dataset")
    parser.add_argument("--binary", type=Path, default=BINARY)
    parser.add_argument("--format", choices=FORMATS, default="full")
    parser.add_argument("--limit", type=int, help="First N index entries, each at O0 through O3")
    parser.add_argument("-j", "--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--timeout", type=int, default=600, help="Seconds per invocation")
    parser.add_argument("--retry-timeouts", action="store_true",
                        help="Retry timed-out tasks once without mapping optimization, keeping --verify")
    parser.add_argument("--force", action="store_true", help="Regenerate verified results")
    args = parser.parse_args()
    args.source, args.output, args.binary = (
        path.resolve() for path in (args.source, args.output, args.binary))
    if args.jobs < 1 or args.timeout < 1:
        parser.error("jobs and timeout must be positive")
    if args.output.is_relative_to(args.source) or args.source.is_relative_to(args.output):
        parser.error("Input and output trees must be separate")
    if not args.binary.is_file() or not os.access(args.binary, os.X_OK):
        parser.error(f"Executable missing: {args.binary}. Run scripts/build.sh first.")

    if args.limit is not None and args.limit < 1:
        parser.error("limit must be positive")
    items = read_index(args.source, args.limit)
    total = len(items) * len(LEVELS)
    tasks = ((folder, fn, level) for folder, fn in items.items() for level in LEVELS)
    args.output.mkdir(parents=True, exist_ok=True)
    counts = Counter()
    print(f"{len(items)} items, {total} tasks, {args.jobs} workers", flush=True)
    with (args.output / "failures.jsonl").open("w", encoding="utf-8") as failures, \
            ThreadPoolExecutor(max_workers=args.jobs) as pool:
        pending = {}
        while True:
            # Keep the queue bounded even for very large indexes.
            while len(pending) < 2 * args.jobs:
                task = next(tasks, None)
                if task is None:
                    break
                pending[pool.submit(generate, args, *task)] = task
            if not pending:
                break
            done, _ = wait(pending, return_when=FIRST_COMPLETED)
            for future in done:
                folder, fn, level = pending.pop(future)
                try:
                    status = future.result()
                except Exception as exc:
                    status = "failed"
                    record = dict(folder=str(folder), function=fn, level=level, error=str(exc))
                    print(json.dumps(record, ensure_ascii=False), file=failures, flush=True)
                counts[status] += 1
                n = sum(counts.values())
                if n % 100 == 0 or n == total:
                    print(f"[{n}/{total}] generated={counts['generated']} "
                          f"skipped={counts['skipped']} failed={counts['failed']}", flush=True)
    return 1 if counts["failed"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
