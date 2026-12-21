// Structural comparison uses no cross-version matches.
Lines canonical(Function &f) {
  vector<BB *> q;
  std::set<BB *> seen;
  std::map<string, BB *> roots;
  for (auto &b : f)
    roots[b.getName().str()] = &b;
  auto walk = [&](BB *r) {
    size_t start = q.size();
    if (seen.insert(r).second)
      q.push_back(r);
    for (size_t i = start; i < q.size(); i++)
      for (auto *b : successors(q[i]))
        if (seen.insert(b).second)
          q.push_back(b);
  };
  walk(&f.getEntryBlock());
  for (auto &kv : roots)
    walk(kv.second);
  Names old;
  int id = 0;
  auto rename = [&](Value &v) {
    old[&v] = v.getName().str();
    v.setName("canonical." + number(id++));
  };
  for (auto &a : f.args())
    rename(a);
  for (auto *b : q) {
    rename(*b);
    for (auto &i : *b)
      if (!i.getType()->isVoidTy())
        rename(i);
  }
  auto attrs = f.getAttributes();
  Lines result = {printIR(*f.getFunctionType()), printIR(attrs),
                  number(f.getCallingConv())};
  for (auto *b : q) {
    result.push_back(b->getName().str());
    for (auto &i : *b) {
      if (auto *p = dyn_cast<PHINode>(&i)) {
        Lines pairs;
        for (unsigned j = 0; j < p->getNumIncomingValues(); j++)
          pairs.push_back(operand(p->getIncomingBlock(j)) + "=" +
                          operand(p->getIncomingValue(j)));
        std::sort(pairs.begin(), pairs.end());
        result.push_back(operand(p) + " = phi " + join(pairs));
      } else
        result.push_back(stableInstruction(i));
    }
  }
  for (auto &kv : old)
    kv.first->setName(kv.second);
  return result;
}
void validateText(Side &s, const Lines &lines, const Lines &expected) {
  if (!s.f) {
    check(lines.empty(), "absent side");
    return;
  }
  Function &f = *s.f;
  check(!verifyFunction(f, &errs()), "SSA verification");
  check(canonical(f) == expected, "renaming changed structure");
  string module;
  raw_string_ostream os(module);
  f.getParent()->print(os, nullptr);
  auto native = printIR(f);
  native.erase(0, native.find("define "));
  auto pos = module.find(native);
  check(pos != string::npos, "function extraction");
  std::map<string, GetElementPtrInst *> geps;
  for (auto *i : s.ins)
    if (auto *g = dyn_cast<GetElementPtrInst>(i))
      geps["  %" + g->getName().str()] = g;
  check(lines.size() >= s.globals.size() &&
            std::equal(s.globals.begin(), s.globals.end(), lines.begin()),
        "global constants");
  Lines body;
  for (auto &line : lines) {
    if (body.empty() && line.find("define ") != 0) {
      check(is_contained(s.globals, line), "constant data");
      continue;
    }
    auto k = line.find(" = addr.inbounds(");
    if (k == string::npos)
      k = line.find(" = addr(");
    if (k == string::npos) {
      body.push_back(line);
      continue;
    }
    auto *g = geps.at(line.substr(0, k));
    auto &dl = f.getParent()->getDataLayout();
    unsigned width = dl.getIndexSizeInBits(g->getPointerAddressSpace());
    APInt offset(width, 0);
    MapVector<Value *, APInt> vars;
    check(g->collectOffset(dl, width, vars, offset) && vars.empty(),
          "dynamic address");
    SmallString<32> v;
    offset.toString(v, 10, true);
    check(line.substr(k) ==
              string(g->isInBounds() ? " = addr.inbounds(" : " = addr(") +
                  operand(g->getPointerOperand()) + ", " + v.str().str() + ")",
          "address mismatch");
    body.push_back(printIR(*g));
  }
  module.replace(pos, native.size(), join(body));
  LLVMContext c;
  SMDiagnostic e;
  auto parsed = parseIR(MemoryBufferRef(module, "roundtrip"), e, c);
  if (!parsed)
    e.print("patchir", errs());
  check(parsed && !verifyModule(*parsed, &errs()), "PatchIR round trip");
  auto *copy = parsed->getFunction(f.getName());
  check(copy && canonical(*copy) == expected,
        "structure mismatch after parsing");
}
void validateDiff(const Lines &a, const Lines &b, const Diff &d) {
  Lines x, y;
  for (auto &l : d.lines) {
    check(!l.empty() && StringRef(" +-").contains(l[0]), "prefix");
    if (l[0] != '+')
      x.push_back(l.substr(1));
    if (l[0] != '-')
      y.push_back(l.substr(1));
  }
  check(join(a) == join(x) && join(b) == join(y), "reconstruction");
}
// A comparison can be sunk through a merge. Check every old edge and
// require at least one nonconstant witness before inheriting the i1 name.
bool sunk(Value *old, Value *now, const Map &m) {
  auto *p = dyn_cast<PHINode>(old);
  auto *c = dyn_cast<ICmpInst>(now);
  if (!p || !c || !p->getType()->isIntegerTy(1))
    return false;
  auto *q = dyn_cast<PHINode>(c->getOperand(0));
  auto *k = dyn_cast<ConstantInt>(c->getOperand(1));
  if (!q || !k || !same(m, p->getParent(), q->getParent()))
    return false;
  unsigned count = 0;
  bool proof = false;
  for (unsigned i = 0; i < q->getNumIncomingValues(); i++) {
    auto *r = dyn_cast_or_null<BB>(lookup(m, q->getIncomingBlock(i)));
    if (!r)
      continue;
    int j = p->getBasicBlockIndex(r);
    if (j < 0)
      continue;
    auto *v = p->getIncomingValue(j);
    auto *w = q->getIncomingValue(i);
    count++;
    if (auto *t = dyn_cast<ConstantInt>(v)) {
      auto *u = dyn_cast<ConstantInt>(w);
      if (!u || ICmpInst::compare(u->getValue(), k->getValue(),
                                  c->getPredicate()) != t->isOne())
        return false;
    } else {
      auto *z = dyn_cast<ICmpInst>(v);
      if (!z || z->getPredicate() != c->getPredicate() ||
          !same(m, z->getOperand(1), k) || !same(m, z->getOperand(0), w))
        return false;
      proof = true;
    }
  }
  return proof && count == p->getNumIncomingValues();
}
void validateMap(const Map &m) {
  std::set<Value *> used;
  for (auto &[b, a] : m) {
    check(used.insert(a).second &&
              (a->getValueID() == b->getValueID() || sunk(a, b, m)) &&
              printIR(*a->getType()) == printIR(*b->getType()),
          "invalid mapping");
    if (auto *p = dyn_cast<BB>(a))
      check(p->isEntryBlock() == cast<BB>(b)->isEntryBlock(), "entry");
  }
}
