#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
python3 tests/test.py
temp=$(mktemp -d)
trap 'rm -rf -- "$temp"' EXIT
scripts/run_expat.sh "$temp/a"
scripts/run_expat.sh "$temp/b"
python3 scripts/evaluate.py "$temp/a" "$temp/b"
if [[ -n "${REFERENCE:-}" ]];then python3 scripts/evaluate.py "$temp/a" "$REFERENCE";fi
