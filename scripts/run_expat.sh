#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
D=/home/jiang/projects/patchdec/patch-dataset/expat/expat-addBinding-L138-C11-00402e313be3
for i in O0 O1 O2 O3; do
 "${BIN:-build/patchir}" --before "$D/before_$i.ll" --after "$D/after_$i.ll" --function addBinding --out-dir "${1:-output}/$i" --search-level="${LEVEL:-5}" --verify --stats --dump-mapping --dump-cfg --dump-iterations
done
