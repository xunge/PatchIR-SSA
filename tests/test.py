from pathlib import Path
import tempfile, subprocess, os, json, time, re
binary=os.getenv('BIN','build/patchir')
tmp=tempfile.TemporaryDirectory()
root=Path(tmp.name)
def audit(p):
    a,b,d=[(p/f'f.patchir_{x}').read_bytes() for x in ['before','after','diff']]
    lines=d.splitlines(True)
    assert all(l[:1] in (b' ',b'+',b'-') for l in lines)
    for sign,side in [(b'+',a),(b'-',b)]:
        assert b''.join(l[1:] for l in lines if not l.startswith(sign))==side
    assert json.loads((p/'f.validation.json').read_text())['status']=='pass'
    return ''.join(l.decode() for l in lines if l[0]!=32)
def case(name,a,b=None,expect='',bad=False):
    p=root/name
    p.mkdir()
    for f,t in [('a',a),('b',a if b is None else b)]:
        (p/f).write_text(t)
    cmd=[binary,'--before',p/'a','--after',p/'b','--out-dir',p,'--verify','--dump-cfg','--dump-mapping']
    start=time.monotonic()
    proc=subprocess.run(cmd,capture_output=True,timeout=45)
    if bad:
        assert proc.returncode==1,proc
    else:
        assert proc.returncode==0,(name,proc.stderr)
        diff=audit(p)
        if expect: assert expect in diff,(name,expect,diff)
        else: assert not diff,(name,diff)
    print('ok',name,round(time.monotonic()-start,3),flush=True)
    return p
def fun(body,args='i32 %x'):
    return 'define i32 @f('+args+') {\nentry:\n'+body+'\n}\n'
a=fun('%t = add i32 %x, 1\nret i32 %t')
case('identical',a)
case('ssa',a,a.replace('%t','%other').replace('%x','%arg'))
br=fun('%c = icmp eq i32 %x, 0\nbr i1 %c, label %yes, label %no\nyes:\nbr label %exit\nno:\nbr label %exit\nexit:\n%t = phi i32 [ 1, %yes ], [ 0, %no ]\nret i32 %t')
case('blocks',br,br.replace('yes','foo').replace('no','bar'))
case('phi-order',br,br.replace('[ 1, %yes ], [ 0, %no ]','[ 0, %no ], [ 1, %yes ]'))
case('arith',a,a.replace('ret i32 %t','%u = mul i32 %t, 2\nret i32 %u'),'mul')
case('constant',a,a.replace(', 1',', 2'),', 2')
case('predicate',br,br.replace('eq','ne'),'icmp ne')
call='declare i32 @g()\ndeclare i32 @h()\n'+fun('%t = call i32 @g()\nret i32 %t')
case('callee',call,call.replace('call i32 @g','call i32 @h'),'@h')
case('arg',a,a.replace('i32 %x)','i32 %x, i8 %more)'),'new_a1')
gep='%S = type { i8, i32 }\n'+fun('%p = getelementptr inbounds %S, ptr %x, i32 0, i32 1\nret i32 0','ptr %x')
case('offset',gep,gep.replace('i32 1','i32 0'),'ptr %a0, 4')
split=a.replace('ret','br label %more\nmore:\nret')
case('split',a,split,'br label')
case('merge',split,a,'br label')
loop=fun('''br label %head
head:
%i = phi i32 [ 0, %entry ], [ %n, %head ]
%n = add i32 %i, 1
%c = icmp ult i32 %n, %x
br i1 %c, label %head, label %end
end:
ret i32 %n''')
guard=loop.replace('%n, %head','%n, %step').replace('%n =','%k = icmp eq i32 %i, 7\nbr i1 %k, label %fail, label %step\nfail:\nret i32 2\nstep:\n%n =')
case('guard',loop,guard,'ret i32 2')
case('carried',loop,loop.replace('%i','%j'))
multi=loop.replace('%n =','%j = phi i32 [ 1, %entry ], [ %i, %head ]\n%n =').replace('add i32 %i, 1','add i32 %i, %j')
case('multi',multi,multi.replace('%j','%k'))
nested=loop.replace('%n, %head','%n, %step').replace('%n =','br label %inner\ninner:\n%j = phi i32 [ 1, %head ], [ %u, %inner ]\n%u = add i32 %j, 1\n%k = icmp ult i32 %u, %x\nbr i1 %k, label %inner, label %step\nstep:\n%n =')
case('nested',nested,nested.replace('inner','deep'))
copy=loop[loop.index('head:'):loop.index('}')].replace('head','other').replace('end','done')
copy=re.sub(r'%([inc])\b',r'%second\1',copy)
case('clone',loop,loop.replace('br label %head','%go = icmp eq i32 %x, 0\nbr i1 %go, label %head, label %other').replace('}',copy+'}'),'phi i32')
case('early',a,a.replace('%t =','%k = icmp eq i32 %x, 0\nbr i1 %k, label %fail, label %next\nfail:\nret i32 3\nnext:\n%t ='),'ret i32 3')
case('remove-branch',br,a,'br i1')
s='@s = private constant [2 x i8] c"ab"\n'+fun('%v = load i8, ptr @s\nret i32 0')
case('string',s,s.replace('"ab"','"ac"'),'ac')
case('new','',a,'define')
case('deleted',a,'','define')
sw=fun('switch i32 %x, label %b [ i32 1, label %a ]\na:\nret i32 1\nb:\nret i32 2')
case('switch',sw,sw.replace('1, label','3, label'),'3, label')
case('flags',a.replace('add','add nuw nsw'),a.replace('add','add nuw'),'nsw')
p=case('repeat1',multi)
q=case('repeat2',multi)
for file in p.glob('f.*'):
    if 'stats' not in file.name: assert file.read_bytes()==(q/file.name).read_bytes()
large=fun('%t0 = add i32 %x, 0\n'+''.join(f'%t{i} = add i32 %t{i-1}, {i}\n' for i in range(1,1000))+'ret i32 %t999')
case('large',large,large.replace(', 500\n',', 5000\n'),'5000')
case('invalid',a,'bad ir',bad=True)
case('bad-phi',br,br.replace(', [ 0, %no ]',''),bad=True)
mem=fun('%v = load i32, ptr %a\n%w = load i32, ptr %b\nret i32 %v','ptr %a, ptr %b')
case('memory',mem,mem.replace('ret i32 %v','ret i32 %w'),'ret i32 %v0_1')
case('insert-first',a,a.replace('i32 %x)','i32 %unused, i32 %x)'),'new_a0')
case('addrspace',fun('%v = addrspacecast ptr %x to ptr addrspace(1)\nret i32 0','ptr %x'))
md=fun('%t = load i32, ptr %x, !range !0\nret i32 %t','ptr %x')+'!0 = !{i32 0, i32 4}\n'
case('range',md,md.replace('i32 4','i32 8'),'i32 8')
case('attrs',a.replace(') {',') #4 {')+'attributes #4 = { nounwind }\n',a.replace(') {',') #2 {')+'attributes #2 = { nounwind }\n')
case('multiple',a+'define void @gone() {ret void}\n',a+'define void @added() {ret void}\n')
assert (root/'multiple/gone.patchir_after').read_bytes()==(root/'multiple/added.patchir_before').read_bytes()==b''
case('atomic',fun('%t = load atomic i32, ptr %p acquire, align 4\nret i32 %t','ptr %p'),fun('%t = load atomic volatile i32, ptr %p acquire, align 4\nret i32 %t','ptr %p'),'volatile')
# A preceding definition consumes a call-site attribute slot in module output.
groups = ('declare void @log()\n'
          'define void @first() { call void @log() nounwind\nret void }\n'
          + fun('call void @log() cold\nret i32 %x'))
case('call-slots',groups)
case('call-attrs',groups,groups.replace('cold','noinline'),'noinline')
dead = fun('ret i32 %x\none:\nret i32 1\ntwo:\nret i32 2')
reordered = fun('ret i32 %x\ntwo:\nret i32 2\none:\nret i32 1')
case('dead-blocks',dead,reordered)
# Only the defining instruction should change, not the consumer.
extension = fun('%idx = sext i8 %x to i64\n%p = getelementptr inbounds i16, ptr %base, i64 %idx\nret i32 0', 'i8 %x, ptr %base')
p = case('extension', extension, extension.replace('sext', 'zext'), 'zext')
assert audit(p).splitlines() == ['-  %v0_0 = sext i8 %a0 to i64', '+  %v0_0 = zext i8 %a0 to i64']
for old, new in [('add','sub'), ('sdiv','udiv'), ('srem','urem'), ('ashr','lshr'), ('and','xor'), ('xor','or')]:
    before = fun(f'%t = {old} i32 %x, 2\nret i32 %t')
    p = case(old+'-'+new, before, before.replace(old, new), new)
    assert len(audit(p).splitlines()) == 2 and 'new_' not in audit(p)
case('different-input', a, a.replace('add i32 %x, 1','sub i32 %x, 2'), 'new_v')
case('different-family', a, a.replace('add','mul'), 'new_v')
case('different-use', a, a.replace('add','sub').replace('ret i32 %t','ret i32 %x'), 'new_v')

# PHI display order is independent of incoming edge order and instruction order.
phix = '%x1 = phi i32 [ 1, %yes ], [ 0, %no ]'
phiy = '%y1 = phi i32 [ 4, %yes ], [ 2, %no ]'
phis = br.replace('%t = phi i32 [ 1, %yes ], [ 0, %no ]',
                  phix + '\n' + phiy + '\n%t = sub i32 %x1, %y1')
case('parallel-phi', phis, phis.replace(phix+'\n'+phiy, phiy+'\n'+phix))

def mapping(path):
    return json.loads((path/'f.mapping.json').read_text())

private = s.replace('private constant', 'private unnamed_addr constant')
alias = case('constant-alias', private, private.replace('@s', '@t'))
assert mapping(alias)['constants'] == [
    {'before':'s', 'after':'t', 'name':'patchir.const.0'}]
case('address-significant', s, s.replace('@s', '@t'), '@t')
case('constant-content', private, private.replace('@s','@t').replace('"ab"','"ac"'), 'ac')
collision = '@patchir.const.0 = global i32 0\n' + private
assert mapping(case('alias-collision', collision, collision.replace('@s','@t')))['constants'][0]['name']=='patchir.const.1'

def copies(start):
    body = []
    for j in range(6):
        body.extend([f'%src{j} = getelementptr inbounds i8, ptr %p, i64 {start+8*j}',
                     f'%val{j} = load ptr, ptr %src{j}',
                     f'%dst{j} = getelementptr inbounds i8, ptr %q, i64 {start+8*j}',
                     f'store ptr %val{j}, ptr %dst{j}'])
    return fun('\n'.join(body+['ret i32 0']), 'ptr %p, ptr %q')

copies_case = case('layout-shift', copies(40), copies(16), 'addr.inbounds')
shifts = mapping(copies_case)['layout_shifts']
assert len(shifts)==2 and all(g['delta']==-24 and len(g['accesses'])==6 for g in shifts)
assert all('addr.inbounds' in line for line in audit(copies_case).splitlines())

def switch_fields(first, second):
    return fun(f'''switch i32 %x, label %done [ i32 1, label %one i32 2, label %two ]
one:
%p1 = getelementptr inbounds i8, ptr %p, i64 {first}
store i8 0, ptr %p1
br label %done
two:
%p2 = getelementptr inbounds i8, ptr %p, i64 {second}
store i8 0, ptr %p2
br label %done
done:
ret i32 0''','i32 %x, ptr %p')

switch_pair = case('switch-edge',switch_fields(4,8),switch_fields(8,12),'addr.inbounds')
assert 'label' not in audit(switch_pair)

part1 = 'left:\ncall void @left_call()\nbr label %a1\na1:\nret i32 1\n'
part2 = 'right:\ncall void @right_call()\nbr label %a2\na2:\nret i32 2\n'
def regions(first,second):
    return ('declare void @left_call()\ndeclare void @right_call()\n'
            + fun('br i1 %c, label %left, label %right\n'+first+second, 'i1 %c'))

moved = case('moved-regions',regions(part1,part2),regions(part2,part1))
assert len(mapping(moved)['moved_regions'])==2

# Opaque pointers with no common use must not inherit a slot by position.
unused = fun('%slot = alloca i64, align 8\nret i32 0')
case('unrelated-alloca', unused, unused.replace('alloca i64','alloca ptr'), 'new_v')
used = 'declare void @consume(ptr)\n' + unused.replace('ret i32 0','call void @consume(ptr %slot)\nret i32 0')
assert 'new_v' not in audit(case('migrated-alloca',used,used.replace('alloca i64','alloca i32'),'alloca i32'))
other = 'declare i32 @h(i64)\n' + fun('%t = call i32 @h(i64 4)\nret i32 0')
case('unrelated-call',call.replace('ret i32 %t','ret i32 0'),other,'new_v')

# Two guards separate an unchanged comparison from its original entry.
base_guard = fun('''%cmp = icmp ne i32 %v, 0
br i1 %cmp, label %one, label %two
one:
ret i32 1
two:
ret i32 2''', 'ptr %p, ptr %q, i32 %v')
guard_prefix = '''%g = icmp eq ptr %p, null
br i1 %g, label %fail, label %check
check:
%h = icmp eq ptr %q, null
br i1 %h, label %fail, label %ok
fail:
ret i32 -1
ok:
'''
guarded = base_guard.replace('%cmp =', guard_prefix+'%cmp =')
guard_diff = audit(case('two-guards',base_guard,guarded,'icmp eq ptr'))
assert len(guard_diff.splitlines())==8 and 'icmp ne' not in guard_diff
assert all(line.startswith('+') for line in guard_diff.splitlines())

# Exercise the no-cache path for an address-taken block.
indirect = fun('''indirectbr ptr blockaddress(@f, %jump), [label %jump]
jump:
ret i32 %x''')
case('block-address',indirect,indirect.replace('ret i32 %x','ret i32 7'),'ret i32 7')

# A moved entry followed by a long run of similar switch bodies should not
# make the old branch labels follow the next switch in the sequence.
def switch_run(prefix):
    body = [prefix]
    for i in range(8):
        body.append(f'''%x{i} = add i32 %v, {i+1}
switch i32 %x{i}, label %a{i} [ i32 1, label %b{i} ]
b{i}:
br label %next{i}
a{i}:
br label %mid{i}
mid{i}:
br label %next{i}
next{i}:''')
    return fun('\n'.join(body + ['ret i32 0']), 'i32 %v')

prefix = '''%g = icmp eq i32 %v, 5
br i1 %g, label %fail, label %more
more:
br label %more2
more2:
br label %ok
fail:
ret i32 7
ok:'''
for name, before, after, sign in [
    ('split-entry-switch', switch_run(''), switch_run(prefix), '+'),
    ('merge-entry-switch', switch_run(prefix), switch_run(''), '-')]:
    changed = audit(case(name, before, after, 'icmp eq i32'))
    assert len(changed.splitlines()) == 9 and 'switch' not in changed
    assert all(line.startswith(sign) for line in changed.splitlines())

# Check the display views independently of the in-process C++ validator.
import sys
scripts = Path(__file__).resolve().parents[1] / 'scripts'
sys.path.insert(0, str(scripts))
from export_dataset import validate, outputs, LEVELS

memory = fun('''%p = getelementptr inbounds i8, ptr %x, i64 4
%v = load i32, ptr %p, align 4
%u = add nsw i32 %v, 1
ret i32 %u''', 'ptr %x')
case('fold', memory, memory.replace('i64 4', 'i64 8'), ', 8)')
case('volatile', memory.replace('load ', 'load volatile '))
case('mem-atomic', memory.replace('load ', 'load atomic ').replace('%p, align','%p monotonic, align'))
case('align', memory, memory.replace('align 4','align 1'), 'align 1')
case('space', 'declare void @g(ptr addrspace(1))\n' +
     fun('call void @g(ptr addrspace(1) %x)\nret i32 1', 'ptr addrspace(1) %x'))
life = 'declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture)\n' + fun(
    'call void @llvm.lifetime.start.p0(i64 4, ptr %x)\nret i32 1', 'ptr %x')
case('life-same', life)
case('life-change', life, life.replace('i64 4','i64 8'), 'i64 8')
header = fun('ret i32 %x').replace(') {', ') nounwind "target-cpu"="generic" {')
case('attr-change', header, header.replace(' nounwind',''), 'nounwind')
literal = r'@str = private unnamed_addr constant [3 x i8] c"ab\00", align 1' + '\n' + fun(
    '%v = load i8, ptr getelementptr ([3 x i8], ptr @str, i64 0, i64 1)\nret i32 0')
case('literal', literal, literal.replace('ab\\00','ac\\00'), 'ac\\00')
def many_phi(n):
    return fun('switch i32 %x, label %end [ i32 0, label %end ' +
               ' '.join(f'i32 {i}, label %b{i}' for i in range(1,n)) + ' ]\n' +
               ''.join(f'b{i}:\nbr label %end\n' for i in range(1,n)) +
               'end:\n%p = phi i32 [0,%entry], [0,%entry]' +
               ''.join(f', [{i},%b{i}]' for i in range(1,n)) + '\nret i32 %p')
case('many-phi', many_phi(5), many_phi(6), 'i32 5')

def display(p, mode):
    dest = p / mode
    subprocess.run([binary, '--before', p/'a', '--after', p/'b', '--out-dir', dest,
                    '--format', mode], check=True, timeout=45)
    return dest

for p in sorted(root.iterdir()):
    if not (p/'f.validation.json').exists():
        continue
    dest = display(p, 'all')
    for report in p.glob('*.validation.json'):
        fn = report.name.removesuffix('.validation.json')
        validate(dest, fn, 'focused')
        for original in outputs(p, fn)[:4]:
            assert original.read_bytes() == (dest/original.name).read_bytes(), original

def view(name, mode='compact'):
    return (root/name/'all'/f'f.{mode}.patchir_diff').read_text()

assert 'ib %a0+4' in view('fold') and 'ib %a0+8' in view('fold')
assert 'add nsw' in view('fold')
for kind in ['volatile','atomic']:
    text = view('mem-atomic' if kind == 'atomic' else kind)
    assert 'addr ib' in text and 'load '+kind in text
assert 'align 4' in view('align') and 'align 1' in view('align')
assert 'call void @g(ptr addrspace(1) %a0)' in view('space')
assert 'lifetime' not in view('life-same') and 'lifetime.start.p0(i64 8' in view('life-change')
assert 'target-cpu' not in view('attr-change') and 'nounwind' in view('attr-change')
assert r'=str "ac\00"' in view('literal') and 'load.i8' in view('literal', 'focused')
assert '*2' in view('many-phi') and 'phi.i32 {' in view('many-phi')
for mode in ('compact','focused'):
    dest = display(root/'fold', mode)
    assert set(dest.iterdir()) == set(outputs(dest,'f',mode))
    assert validate(dest,'f',mode)[0].decode() == view('fold', mode)
print('ok display views', flush=True)

source, dataset = root/'source', root/'dataset'
item = source/'project'/'item'
item.mkdir(parents=True)
(source/'index.jsonl').write_text('{"folder":"project/item","function":"f"}\n')
for level in LEVELS:
    for side, file in [('before','a'),('after','b')]:
        (item/f'{side}_{level}.ll').write_bytes((root/'fold'/file).read_bytes())
generate = [sys.executable, scripts/'generate_dataset.py', '--source', source,
            '--output', dataset, '--binary', binary, '--format', 'all']
def run(cmd):
    return subprocess.check_output(cmd, text=True, timeout=60)
assert 'generated=4' in run(generate)
assert 'skipped=4' in run(generate)
files = outputs(dataset/'project/item/O0','f','focused')
files[-1].write_text('[]')
assert 'generated=1' in run(generate)
train, maps = root/'train.jsonl', root/'maps.jsonl'
export = [sys.executable, scripts/'export_dataset.py', '--source', source,
          '--dataset', dataset, '--output', train, '--mapping-output', maps]
run(export)
record = json.loads(train.read_text())
assert record['optimization_levels'] == list(LEVELS)
assert record['patchir_diff'] == view('fold','focused')
assert len(maps.read_text().splitlines()) == 4
run(export + ['--no-dedup'])
previous = train.read_bytes()
assert len(previous.splitlines()) == 4
files[2].write_text('+broken\n')
failure = subprocess.run(export, capture_output=True)
assert failure.returncode and b'Projection mismatch' in failure.stderr
assert train.read_bytes() == previous
print('ok dataset generation, resume, export and corruption checks')

# Recreate an old dataset with randomized compiler workspaces and different
# string symbols. Only O0 and O1 contain source paths.
def path_ir(build, name, path, callee='log_file'):
    base = '/tmp/workspace/work/' + build + '/src/'
    value = path if path.startswith('/') else base + path
    return (f'source_filename = "{base}main.c"\n'
            f'@{name} = private unnamed_addr constant [{len(value)+1} x i8] '
            f'c"{value}\\00", align 1\ndeclare void @{callee}(ptr)\n'
            + fun(f'call void @{callee}(ptr @{name})\nret i32 0'))

for level, paths in zip(LEVELS, [('t/../lib/rand.h', 't/../lib/rand.h'),
                                ('old.c', 'new.c'), ('/etc/a', '/etc/b'),
                                ('/tmp/a.c', '/tmp/b.c')]):
    (item/f'before_{level}.ll').write_text(path_ir('short', 'str', paths[0]))
    (item/f'after_{level}.ll').write_text(path_ir('longer-id', 'str.9', paths[1]))
assert 'generated=4' in run(generate + ['--normalize-paths=off','--force'])
o0 = dataset/'project/item/O0'
o2 = dataset/'project/item/O2'
unchanged = (o2/'f.validation.json').stat().st_mtime_ns
assert b'/workspace/work/' in validate(o0,'f','full')[0]
repair = generate + ['--paths-only','--normalize-paths=strict']
assert 'generated=2 skipped=2 failed=0 empty_after_paths=1' in run(repair)
assert (o2/'f.validation.json').stat().st_mtime_ns == unchanged
assert json.loads((dataset/'path-empty.jsonl').read_text())['level'] == 'O0'
assert json.loads((o0/'f.validation.json').read_text())['diff_disappeared']
for mode in ('full','compact','focused'):
    diff, packed = validate(o0,'f',mode)
    assert not any(line.startswith((b'+', b'-')) for line in diff.splitlines())
    assert b'/workspace/work/' not in diff and '/workspace/work/' not in json.dumps(packed)
    assert len(packed['path_normalizations']) == 2
    assert b'old.c' in validate(o0.parent/'O1','f',mode)[0]
    assert b'new.c' in validate(o0.parent/'O1','f',mode)[0]
    assert b'/etc/b' in validate(o2,'f',mode)[0]
assert 'skipped=4' in run(repair)
for path in ('../outside.c', 'runtime.conf', 'file.c'):
    (item/'before_O0.ll').write_text(path_ir('old','str',path,
                                           'strlen' if path=='file.c' else 'log_file'))
    proc = subprocess.run([binary,'--before',item/'before_O0.ll','--after',item/'after_O0.ll',
                           '--out-dir',root/'unsafe','--normalize-paths=strict'],capture_output=True)
    assert proc.returncode and b'unresolved workspace' in proc.stderr, proc.stderr
print('ok source paths, incremental repair and empty diffs')
