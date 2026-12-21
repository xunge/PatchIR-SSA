#!/usr/bin/env python3
"""Read every line, audit both projections and produce per-round statistics."""
from collections import Counter
from pathlib import Path
import csv, json, re, sys

def audit(root, level, repeat=None):
    p=Path(root)/level
    def get(ext):
        return (p/('addBinding.'+ext)).read_bytes()
    before,after,diff=[get('patchir_'+k) for k in ('before','after','diff')]
    lines=diff.splitlines(True)
    assert all(l[:1] in (b' ',b'+',b'-') for l in lines)
    for sign,data in [(b'+',before),(b'-',after)]:
        assert b''.join(l[1:] for l in lines if l[:1]!=sign)==data
        defs=re.findall(rb'^  (%(?:new_)?v\d+_\d+) = ',data,re.M)
        assert len(defs)==len(set(defs))
        assert set(re.findall(rb'%(?:new_)?v\d+_\d+',data))==set(defs)
        labels=re.findall(rb'^((?:new_)?r\d+):',data,re.M)
        assert len(labels)==len(set(labels))
        assert set(re.findall(rb'%((?:new_)?r\d+)\b',data))<=set(labels)
        assert not re.search(rb'!dbg|; preds| #\d|llvm\.dbg|^$',data[:-1],re.M)
    report=json.loads(get('validation.json'))
    assert report['status']=='pass' and report['canonical_roundtrip']
    rows=json.loads(get('mapping.json'))['pairs']
    for k in ('before','after'):
        ids=[r[k] for r in rows if r[k]]
        assert len(ids)==len(set(ids))
    stats=json.loads(get('stats.json'))
    assert stats['added']==sum(l.startswith(b'+') for l in lines)
    assert stats['deleted']==sum(l.startswith(b'-') for l in lines)
    assert stats['total']==stats['added']+stats['deleted']<=stats['initial']
    # Upper bound: only SSA names differ, including uses. The defining
    # instructions may themselves have changed (requires manual classification).
    def shapes(sign):
        return Counter(re.sub(rb'%(?:new_)?v\d+_\d+',b'%V',l[1:]) for l in lines if l.startswith(sign) and re.search(rb'%(?:new_)?v\d+_\d+',l))
    stats['ssa_shape_pairs']=sum((shapes(b'+') & shapes(b'-')).values())
    # Check the transitive definitions of every different reference.
    ref=rb'%(?:new_)?v\d+_\d+'
    def definitions(data):
        return dict(re.findall(rb'^  ('+ref+rb') = (.*)$',data,re.M))
    old,new=definitions(before),definitions(after)
    def equivalent(a,b,seen):
        if re.sub(ref,b'V',a)!=re.sub(ref,b'V',b): return False
        for u,v in zip(re.findall(ref,a),re.findall(ref,b)):
            if u==v or (u,v) in seen:continue
            if any(u==x or v==y for x,y in seen):return False
            seen.add((u,v))
            if not equivalent(old[u],new[v],seen):return False
        return True
    plus=[l[1:] for l in lines if l.startswith(b'+')]
    count=0
    for line in lines:
        if not line.startswith(b'-') or not re.search(ref,line):continue
        for candidate in plus:
            if candidate!=line[1:] and equivalent(line[1:],candidate,set()):
                count+=1
                plus.remove(candidate)
                break
    stats['ssa_rename_only_pairs']=count
    stats['status']=report['status']
    assert b', 456)' in after and b', 892)' in after
    assert after.count(b'[ 2, %new_r')==(2 if level=='O3' else 1)
    if level=='O0':
        assert after.count(b'load i8')==before.count(b'load i8')+3
        assert after.count(b'sext ')==before.count(b'sext ')+3
        assert after.count(b'zext ')==before.count(b'zext ')+1
        assert stats['matched_phis']==stats['before_phis']
    if level in ('O1','O2'):
        assert b'add nuw nsw i64' in before and b'add nuw i64' in after
        assert stats['matched_phis']==stats['before_phis']
    if level=='O3':
        assert [stats[k] for k in ('before_blocks','after_blocks','before_phis','after_phis')]==[47,68,19,29]
        assert after.count(b', 892)')==before.count(b', 892)')+2
        assert after.count(b' = phi i1 ')==before.count(b' = phi i1 ')-1
        if stats.get('search_level',0)>=2: assert b'loop_' in get('iterations')
    if repeat:
        for ext in ('patchir_before','patchir_after','patchir_diff','mapping.json','cfg.json','iterations','validation.json'):
            assert get(ext)==(Path(repeat)/level/('addBinding.'+ext)).read_bytes(),(level,ext)
    return dict(iteration=Path(root).name,level=level,**stats)

def evaluate(directory,repeat=None):
    return [audit(directory,'O'+str(i),repeat) for i in range(4)]
if __name__=='__main__':
    if len(sys.argv)>1:
        for row in evaluate(*sys.argv[1:]):print(row['level'],row['total'],row['status'])
    else:
        rows=[row for p in sorted(Path('results').glob('iteration_*')) for row in evaluate(p)]
        with open('results/iterations.csv','w') as f:
            w=csv.DictWriter(f,fieldnames=list(dict.fromkeys(k for r in rows for k in r)))
            w.writeheader()
            w.writerows(rows)
