// Structural comparison uses no cross-version matches.
Lines canonical(Function &f, const Function *original = nullptr) {
  vector<BB *> q;
  std::set<BB *> seen;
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
  // Unreachable components need a stable root order even after layout changes.
  // Names identify corresponding blocks in the copy, never their sort order.
  if (original) {
    std::map<StringRef, BB *> blocks;
    for (auto &b : f)
      blocks.emplace(b.getName(), &b);
    check(blocks.size() == original->size(), "block count after parsing");
    for (auto &b : *original) {
      auto it = blocks.find(b.getName());
      check(it != blocks.end(), "block missing after parsing");
      // Undo only PHI display order before the structural comparison.
      auto *copy = it->second;
      std::map<StringRef, PHINode *> phis;
      for (auto &p : copy->phis())
        phis.emplace(p.getName(), &p);
      auto *first = copy->getFirstNonPHI();
      for (auto &p : b.phis()) {
        auto found = phis.find(p.getName());
        check(found != phis.end(), "PHI missing after parsing");
        found->second->moveBefore(first);
        phis.erase(found);
      }
      check(phis.empty(), "extra PHI after parsing");
      walk(copy);
    }
  } else {
    for (auto &b : f)
      walk(&b);
  }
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
        auto text = stableInstruction(*p);
        result.push_back(text.substr(0, text.find(" [ ")) + " " + join(pairs));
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
  // Module::print emits definitions in module order. A standalone print
  // of f can assign different attribute and metadata slots to its calls.
  size_t pos = 0;
  for (auto &other : *f.getParent()) {
    if (other.isDeclaration())
      continue;
    pos = module.find("\ndefine ", pos);
    check(pos != string::npos, "function extraction");
    ++pos;
    if (&other == &f)
      break;
  }
  auto end = module.find("\n}\n", pos);
  check(end != string::npos, "function end");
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
  module.replace(pos, end + 3 - pos, join(body));
  LLVMContext c;
  SMDiagnostic e;
  auto parsed = parseIR(MemoryBufferRef(module, "roundtrip"), e, c);
  if (!parsed)
    e.print("patchir", errs());
  check(parsed && !verifyModule(*parsed, &errs()), "PatchIR round trip");
  auto *copy = parsed->getFunction(f.getName());
  check(copy && canonical(*copy, &f) == expected,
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
// Correspondence only: the original opcodes remain in both IR streams.
unsigned replacementFamily(unsigned op) {
  switch (op) {
  case Inst::SExt:
  case Inst::ZExt:
    return Inst::SExt;
  case Inst::Add:
  case Inst::Sub:
    return Inst::Add;
  case Inst::SDiv:
  case Inst::UDiv:
    return Inst::SDiv;
  case Inst::SRem:
  case Inst::URem:
    return Inst::SRem;
  case Inst::AShr:
  case Inst::LShr:
    return Inst::AShr;
  case Inst::And:
  case Inst::Or:
  case Inst::Xor:
    return Inst::And;
  default:
    return 0;
  }
}

// Recover the old definition from the same operand slot of every mapped
// consumer. PHI slots can be reordered, so don't infer a match from them.
Inst *replacementSource(Inst *b, const Map &m) {
  unsigned family = replacementFamily(b->getOpcode());
  if (!family || b->use_empty())
    return nullptr;
  Inst *a = nullptr;
  for (Use &use : b->uses()) {
    auto *user = dyn_cast_or_null<Inst>(lookup(m, use.getUser()));
    unsigned k = use.getOperandNo();
    if (!user || isa<PHINode>(user) || k >= user->getNumOperands() ||
        user->getOpcode() != cast<Inst>(use.getUser())->getOpcode())
      return nullptr;
    auto *source = dyn_cast<Inst>(user->getOperand(k));
    if (!source || (a && a != source))
      return nullptr;
    a = source;
  }
  if (a->getOpcode() == b->getOpcode() ||
      replacementFamily(a->getOpcode()) != family ||
      a->getNumUses() != b->getNumUses() ||
      !same(m, a->getParent(), b->getParent()) ||
      printIR(*a->getType()) != printIR(*b->getType()))
    return nullptr;
  for (unsigned k = 0; k < b->getNumOperands(); ++k)
    if (!same(m, a->getOperand(k), b->getOperand(k)))
      return nullptr;
  return a;
}

void validateMap(const Map &m) {
  std::set<Value *> used;
  for (auto &[b, a] : m) {
    check(used.insert(a).second &&
              (a->getValueID() == b->getValueID() || sunk(a, b, m) ||
               (isa<Inst>(b) && replacementSource(cast<Inst>(b), m) == a)) &&
              printIR(*a->getType()) == printIR(*b->getType()),
          "invalid mapping");
    if (auto *p = dyn_cast<BB>(a))
      check(p->isEntryBlock() == cast<BB>(b)->isEntryBlock(), "entry");
  }
}
