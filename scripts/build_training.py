#!/usr/bin/env python3
"""Build matched PatchIR and C diff training sets from same-level object pairs."""
import argparse
import difflib
import json
import random
import re
import shutil
import subprocess
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path

from generate_dataset import ROOT, LEVELS, outputs

VIEWS = ('full', 'focused', 'compact')
ALIGN = 'Given the before and after assembly, output the PatchIR diff followed by the C source diff.'
DECOMPILE = 'Given the before and after assembly, output only the C source diff.'


def assembly(objdump, obj, fn):
    proc = subprocess.run([objdump, '-d', '--no-show-raw-insn',
                           '--disassemble-symbols=' + fn, str(obj)],
                          capture_output=True, text=True, timeout=90)
    if proc.returncode:
        return None
    header = re.compile(r'^\s*[0-9a-fA-F]+ <' + re.escape(fn) + r'>:$')
    lines = iter(proc.stdout.splitlines())
    if not any(header.fullmatch(line) for line in lines):
        return None
    body = []
    for line in lines:
        if not line.strip() or re.match(r'^\s*[0-9a-fA-F]+ <.+>:$', line):
            break
        body.append(line)
    return '\n'.join(body).strip() or None


def source_diff(before, after):
    # Preserve every context line, without ndiff's intraline '?' annotations.
    a, b = before.splitlines(), after.splitlines()
    lines = []
    for op, i, j, k, m in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if op == 'equal':
            lines.extend(' ' + line for line in a[i:j])
        else:
            lines.extend('-' + line for line in a[i:j])
            lines.extend('+' + line for line in b[k:m])
    return '\n'.join(lines) + '\n'


def changed(text):
    return any(line.startswith(('+', '-')) for line in text.splitlines())


def read_views(directory, fn):
    report = json.loads(outputs(directory, fn, 'all')[-1].read_bytes())
    if (report.get('status') != 'pass' or report.get('format') != 'all'
            or not report.get('canonical_roundtrip') or not report.get('view_projection')
            or report.get('unresolved_paths')):
        return 'unverified'
    views = {}
    for mode in VIEWS:
        before, after, diff = outputs(directory, fn, mode)[:3]
        data = diff.read_bytes()
        lines = data.splitlines(keepends=True)
        if any(line[:1] not in (b' ', b'+', b'-') for line in lines):
            return 'invalid_diff'
        for sign, path in ((b'+', before), (b'-', after)):
            if b''.join(line[1:] for line in lines if line[:1] != sign) != path.read_bytes():
                return 'invalid_diff'
        if b'/workspace/work/' in data:
            return 'workspace_path'
        views[mode] = data.decode('utf-8')
        if not changed(views[mode]):
            return 'empty_patchir'
    return views


def example(args, tokenizer, task):
    row, opt = task
    folder, fn = row['folder'], row['function']
    src = args.source / folder
    try:
        views = read_views(args.patchir / folder / opt, fn)
        if isinstance(views, str):
            return views
        diff = source_diff(*[(src / (side + '.c')).read_text(encoding='utf-8')
                             for side in ('before', 'after')])
        if not changed(diff):
            return 'empty_source'
        a, b = [assembly(args.objdump, src / f'{side}_{opt}.o', fn)
                for side in ('before', 'after')]
        if not a or not b:
            return 'missing_assembly'
        if a == b:
            return 'identical_assembly'
    except FileNotFoundError:
        return 'missing_file'
    except (UnicodeError, json.JSONDecodeError):
        return 'invalid_text'
    except subprocess.TimeoutExpired:
        return 'timeout'

    context = f'\n\n[Assembly Before]\n{a}\n\n[Assembly After]\n{b}\n\n'
    align, decompile = ALIGN + context, DECOMPILE + context
    targets = {mode: '[PatchIR Diff]\n' + text + '\n[C Source Diff]\n' + diff
               for mode, text in views.items()}
    if tokenizer:
        def size(text):
            return len(tokenizer.encode(text, add_special_tokens=False).ids)
        # Count source and target independently and reserve BOS and EOS.
        budget = args.max_tokens - 2
        remaining = budget - size(align)
        if (remaining <= 0 or any(size(t) > remaining for t in targets.values())
                or size(decompile) + size(diff) > budget):
            return 'too_long'
    return align, targets, decompile, diff


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--source', type=Path, default=ROOT / 'patch-dataset')
    p.add_argument('--patchir', type=Path, default=ROOT / 'patchir-dataset')
    p.add_argument('--output', type=Path)
    p.add_argument('--max-source-lines', type=int, default=100)
    p.add_argument('--max-changed-lines', type=int, default=10)
    p.add_argument('--max-tokens', type=int, default=0, help='0 disables token filtering')
    p.add_argument('--model', type=Path, default=Path('/home/jiang/share/model/deepseek-coder-1.3b-base'))
    p.add_argument('--objdump', default='llvm-objdump-18')
    p.add_argument('--jobs', '-j', type=int, default=8)
    p.add_argument('--seed', type=int, default=42)
    p.add_argument('--count-only', action='store_true', help='Count indexed candidates only')
    p.add_argument('--limit', type=int, help='Sample N eligible patches for a smoke test')
    args = p.parse_args()
    if min(args.jobs, args.max_source_lines, args.max_changed_lines) < 1 or args.max_tokens < 0 or (
            args.limit is not None and args.limit < 1):
        p.error('Invalid count or limit')
    rows = []
    with (args.source / 'index.jsonl').open(encoding='utf-8') as index:
        for row in map(json.loads, index):
            if (row['split'] == 'train' and row['changed_lines'] <= args.max_changed_lines
                    and max(row['source_lines_before'], row['source_lines_after']) <= args.max_source_lines):
                rows.append(row)
    print(f'{len(rows)} train patches, {len(rows)*len(LEVELS)} same-level candidates', flush=True)
    if args.count_only:
        return
    if not args.output or args.output.exists():
        p.error('Specify a new directory with --output')
    if not shutil.which(args.objdump) or not args.patchir.is_dir():
        p.error('Missing objdump or PatchIR directory')
    tokenizer = None
    if args.max_tokens:
        from tokenizers import Tokenizer
        tokenizer = Tokenizer.from_file(str(args.model / 'tokenizer.json'))
        tokenizer.no_truncation()
        tokenizer.no_padding()
    rng = random.Random(args.seed)
    rng.shuffle(rows)
    tasks = [(r, o) for r in rows[:args.limit] for o in LEVELS]
    rng.shuffle(tasks)
    counts = Counter()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        dest = Path(tmp) / 'data'
        dest.mkdir()
        with ExitStack() as stack:
            streams = {k: stack.enter_context((dest / (k + '.jsonl')).open('w', encoding='utf-8'))
                       for k in (*VIEWS, 'decompile')}
            skipped = stack.enter_context((dest / 'skipped.tsv').open('w', encoding='utf-8'))
            skipped.write('folder\tlevel\treason\n')
            pool = stack.enter_context(ThreadPoolExecutor(max_workers=args.jobs))

            def write(mode, source, target, category):
                line = dict(source=source, target=target, category=category)
                print(json.dumps(line, ensure_ascii=False, separators=(',', ':')), file=streams[mode])

            for start in range(0, len(tasks), 128):
                batch = tasks[start:start+128]
                records = []
                for (r, opt), result in zip(batch, pool.map(lambda t: example(args, tokenizer, t), batch)):
                    if isinstance(result, str):
                        counts[result] += 1
                        print(r['folder'], opt, result, sep='\t', file=skipped)
                        continue
                    counts['accepted'] += 1
                    align, targets, decompile, diff = result
                    records.extend([(align, targets, 'align'), (decompile, diff, 'decompile')])
                rng.shuffle(records)
                for source, target, category in records:
                    if category == 'decompile':
                        write('decompile', source, target, category)
                    for mode in VIEWS:
                        write(mode, source, target[mode] if category == 'align' else target, category)
                if start % 1024 == 0:
                    print(f'{start+len(batch)}/{len(tasks)} {dict(counts)}', flush=True)
        print(dict(counts))
        if not counts['accepted']:
            raise SystemExit('No usable training examples')
        (dest / 'stats.json').write_text(json.dumps(dict(counts), indent=2) + '\n')
        dest.rename(args.output)
        print(f"Each mixed file: {2*counts['accepted']} rows. Decompile only: {counts['accepted']} rows.")


if __name__ == '__main__':
    main()
