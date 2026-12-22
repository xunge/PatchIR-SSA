// Joint proposals only change correspondence. They never move instructions
// inside a block or substitute a different memory offset in the output.
string layoutType(Type *type) {
  if (auto *t = dyn_cast<StructType>(type))
    if (t->hasName())
      return "%" + t->getName().str();
  return printIR(*type);
}
struct Joint {
  Matcher &ma;
  const Map &m;

  // Ordered matching of a block's non-PHI instructions. Prefer coherent
  // runs even when a layout shift makes the old absolute offsets misleading.
  Map sequence(BB *a, BB *b) {
    vector<Inst *> left, right;
    for (auto &i : *a)
      if (!isa<PHINode>(i))
        left.push_back(&i);
    for (auto &i : *b)
      if (!isa<PHINode>(i))
        right.push_back(&i);
    if (left.size() * right.size() > 65536)
      return {};
    std::map<Inst *, string> types;
    auto record = [&](Inst *p) {
      if (auto *g = dyn_cast<GetElementPtrInst>(p))
        types[p] = layoutType(g->getSourceElementType()) + "." +
                   number(g->getNumIndices());
      if (auto *alloc = dyn_cast<AllocaInst>(p))
        types[p] = layoutType(alloc->getAllocatedType());
    };
    for (auto *i : left)
      record(i);
    for (auto *i : right)
      record(i);
    auto weight = [&](Inst *p, Inst *q) {
      if (ma.g.key[p] != ma.h.key[q])
        return 0;
      if (types.count(p) && types.at(p) != types.at(q))
        return 0;
      if (auto *c = dyn_cast<CallBase>(p))
        if (!same(m, c->getCalledOperand(),
                  cast<CallBase>(q)->getCalledOperand()))
          return 0;
      int w = 6;
      for (unsigned k = 0;
           k < std::min(p->getNumOperands(), q->getNumOperands()); ++k)
        if (same(m, p->getOperand(k), q->getOperand(k)))
          ++w;
      return w;
    };
    int n = left.size(), r = right.size();
    vector<vector<int>> dp(n + 1, vector<int>(r + 1));
    for (int i = n - 1; i >= 0; --i)
      for (int j = r - 1; j >= 0; --j)
        dp[i][j] = std::max({dp[i + 1][j], dp[i][j + 1],
                             dp[i + 1][j + 1] + weight(left[i], right[j])});
    Map pairs;
    for (int i = 0, j = 0; i < n && j < r;) {
      int w = weight(left[i], right[j]);
      if (w && dp[i][j] == w + dp[i + 1][j + 1]) {
        pairs[right[j]] = left[i];
        ++i;
        ++j;
      } else if (dp[i + 1][j] > dp[i][j + 1])
        ++i;
      else
        ++j;
    }
    return pairs;
  }

  // Follow the complete backward slice until reaching existing matches.
  // Reject conflicting pairs, cycles with inconsistent bindings and
  // unordered PHIs. Do not treat two different callees as one anchor.
  bool trace(Value *a, Value *b, Map &pairs, Map &inverse) {
    if (same(m, a, b)) {
      if (pairs.count(b))
        return false;
      // Reserve already aligned leaves so a sibling cannot displace them.
      if (isa<Inst>(b) && !inverse.emplace(a, b).second)
        return inverse.at(a) == b;
      return true;
    }
    if (pairs.count(b))
      return pairs.at(b) == a;
    auto *p = dyn_cast<Inst>(a), *q = dyn_cast<Inst>(b);
    if (!p || !q || inverse.count(a) || pairs.size() >= 32 || isa<PHINode>(p) ||
        ma.g.key[p] != ma.h.key[q] ||
        !same(m, p->getParent(), q->getParent()) ||
        p->getNumOperands() != q->getNumOperands())
      return false;
    pairs[b] = a;
    inverse[a] = b;
    for (unsigned k = 0; k < p->getNumOperands(); ++k)
      if (!trace(p->getOperand(k), q->getOperand(k), pairs, inverse))
        return false;
    return true;
  }

  // Collect unambiguous case destinations. Shared destinations must agree
  // in both directions, including the default edge.
  Map cases(SwitchInst *a, SwitchInst *b) {
    std::map<string, BB *> targets;
    for (auto c : a->cases())
      targets[operand(c.getCaseValue())] = c.getCaseSuccessor();
    std::map<BB *, std::set<BB *>> left, right;
    auto add = [&](BB *p, BB *q) {
      left[p].insert(q);
      right[q].insert(p);
    };
    add(a->getDefaultDest(), b->getDefaultDest());
    for (auto c : b->cases()) {
      auto it = targets.find(operand(c.getCaseValue()));
      if (it != targets.end())
        add(it->second, c.getCaseSuccessor());
    }
    Map pairs;
    for (auto &[q, choices] : right) {
      auto *p = *choices.begin();
      if (choices.size() != 1 || left[p].size() != 1 || p->isEntryBlock() ||
          q->isEntryBlock())
        continue;
      pairs[q] = p;
      auto seq = sequence(p, q);
      pairs.insert(seq.begin(), seq.end());
    }
    return pairs;
  }

  // Seed a connected region at a unique direct call and extend over
  // compatible CFG edges. Preserve true/false roles for conditional edges.
  Map region(BB *a, BB *b) {
    vector<std::pair<BB *, BB *>> work{{a, b}};
    std::set<BB *> seenA{a}, seenB{b};
    Map pairs;
    for (size_t i = 0; i < work.size() && i < 32; ++i) {
      auto [p, q] = work[i];
      if (p->isEntryBlock() != q->isEntryBlock())
        continue;
      pairs[q] = p;
      auto seq = sequence(p, q);
      pairs.insert(seq.begin(), seq.end());
      auto extend = [&](BB *u, BB *v) {
        if (!u || !v || seenA.count(u) || seenB.count(v) ||
            sim(ma.g.bag[u], ma.h.bag[v], 100) < 65 ||
            u->getTerminator()->getOpcode() != v->getTerminator()->getOpcode())
          return;
        seenA.insert(u);
        seenB.insert(v);
        work.emplace_back(u, v);
      };
      extend(p->getSinglePredecessor(), q->getSinglePredecessor());
      auto *x = dyn_cast<BranchInst>(p->getTerminator());
      auto *y = dyn_cast<BranchInst>(q->getTerminator());
      if (x && y && x->getNumSuccessors() == y->getNumSuccessors())
        for (unsigned k = 0; k < x->getNumSuccessors(); ++k)
          extend(x->getSuccessor(k), y->getSuccessor(k));
    }
    return blockCount(pairs) >= 2 ? pairs : Map{};
  }
  static int blockCount(const Map &pairs) {
    return std::count_if(pairs.begin(), pairs.end(),
                         [](auto &kv) { return isa<BB>(kv.first); });
  }
};

vector<Inst *> unsupportedPairs(Side &side, const Map &m) {
  // An opaque ptr result alone is not evidence for matching allocations.
  // Retain type migrations backed by the same consumer and operand slot.
  vector<Inst *> weak;
  for (auto *q : side.ins) {
    auto *p = dyn_cast_or_null<Inst>(lookup(m, q));
    if (!p)
      continue;
    if (auto *a = dyn_cast<AllocaInst>(p)) {
      auto *b = cast<AllocaInst>(q);
      if (layoutType(a->getAllocatedType()) ==
          layoutType(b->getAllocatedType()))
        continue;
    } else if (auto *a = dyn_cast<CallBase>(p)) {
      auto *b = cast<CallBase>(q);
      if (same(m, a->getCalledOperand(), b->getCalledOperand()) ||
          printIR(*a->getFunctionType()) == printIR(*b->getFunctionType()))
        continue;
    } else
      continue;
    bool support = false;
    for (auto &use : q->uses()) {
      auto *u = dyn_cast<Inst>(use.getUser());
      auto *v = dyn_cast_or_null<Inst>(lookup(m, u));
      if (!v || v->getOpcode() != u->getOpcode() ||
          use.getOperandNo() >= v->getNumOperands() ||
          v->getOperand(use.getOperandNo()) != p)
        continue;
      if (auto *c = dyn_cast<CallBase>(u))
        if (isa<IntrinsicInst>(c) ||
            !same(m, cast<CallBase>(v)->getCalledOperand(),
                  c->getCalledOperand()))
          continue;
      support = true;
      break;
    }
    if (!support)
      weak.push_back(q);
  }
  return weak;
}

template <class Attempt>
void jointSearch(Matcher &ma, const Map &m, Attempt attempt) {
  Joint joint{ma, m};
  auto propose = [&](Map pairs, string label) {
    std::set<Value *> occupied;
    bool changed = false;
    for (auto &[q, p] : pairs) {
      if (!occupied.insert(p).second)
        return;
      changed |= lookup(m, q) != p;
    }
    if (!changed)
      return;
    for (auto &[q, p] : m)
      if (!occupied.count(p))
        pairs.emplace(q, p);
    attempt(std::move(pairs), label);
  };
  auto anchors = [](Side &side) {
    std::map<string, BB *> blocks;
    for (auto *i : side.ins)
      if (auto *c = dyn_cast<CallBase>(i))
        if (auto *f = c->getCalledFunction(); f && !f->isIntrinsic()) {
          string key = f->getName().str();
          if (!blocks.emplace(key, i->getParent()).second)
            blocks[key] = nullptr;
        }
    return blocks;
  };
  auto old = anchors(ma.x), now = anchors(ma.y);
  int regions = 12;
  for (auto &[name, b] : now)
    if (b && old[name] && regions > 0) {
      auto pairs = joint.region(old[name], b);
      if (!pairs.empty()) {
        propose(std::move(pairs), "region_" + number(ma.y.id[b]));
        --regions;
      }
    }
  int blocks = 24, chains = 32;
  Map combined;
  for (auto *b : ma.y.blocks) {
    auto *a = dyn_cast_or_null<BB>(lookup(m, b));
    if (!a)
      continue;
    if (auto *s = dyn_cast<SwitchInst>(a->getTerminator()))
      if (auto *t = dyn_cast<SwitchInst>(b->getTerminator()))
        propose(joint.cases(s, t), "cases_" + number(ma.y.id[b]));
    if (blocks > 0 && a->size() >= 3 && b->size() >= 3) {
      auto seq = joint.sequence(a, b);
      if (llvm::any_of(seq, [&](auto &kv) {
            return lookup(m, kv.first) != kv.second;
          })) {
        combined.insert(seq.begin(), seq.end());
        propose(std::move(seq), "sequence_" + number(ma.y.id[b]));
        --blocks;
      }
    }
    for (auto &i : *b) {
      if (!chains)
        break;
      auto *p = dyn_cast_or_null<Inst>(lookup(m, &i));
      if (!p || isa<PHINode>(p) || p->getOpcode() != i.getOpcode())
        continue;
      for (unsigned k = 0;
           chains && k < std::min(p->getNumOperands(), i.getNumOperands());
           ++k) {
        Map pairs, inv;
        if (joint.trace(p->getOperand(k), i.getOperand(k), pairs, inv) &&
            pairs.size() >= 2) {
          propose(std::move(pairs),
                  "slice_" + number(ma.y.id[&i]) + "_" + number(k));
          --chains;
        }
      }
    }
  }
  propose(std::move(combined), "sequences");
}
