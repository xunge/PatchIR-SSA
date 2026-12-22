// Repeated deltas suggest a layout shift but do not prove field identity.
auto shiftGroups(Side &y, const Map &m) {
  using Key = std::tuple<string, string, int64_t, unsigned>;
  std::map<Key, Lines> groups;
  for (auto *i : y.ins) {
    auto *b = dyn_cast<GetElementPtrInst>(i);
    auto *a = dyn_cast_or_null<GetElementPtrInst>(lookup(m, i));
    if (!a || !b || !a->hasAllConstantIndices() ||
        !b->hasAllConstantIndices() || !a->getType()->isPointerTy() ||
        !b->getType()->isPointerTy() ||
        !same(m, a->getPointerOperand(), b->getPointerOperand()) ||
        a->getPointerAddressSpace() != b->getPointerAddressSpace() ||
        layoutType(a->getSourceElementType()) !=
            layoutType(b->getSourceElementType()))
      continue;
    auto offset = [](GetElementPtrInst *g) {
      auto &dl = g->getModule()->getDataLayout();
      APInt n(dl.getIndexSizeInBits(g->getPointerAddressSpace()), 0);
      if (!g->accumulateConstantOffset(dl, n) || !n.isSignedIntN(63))
        return std::optional<int64_t>{};
      return std::optional<int64_t>{n.getSExtValue()};
    };
    auto xoff = offset(a), yoff = offset(b);
    if (!xoff || !yoff || *xoff == *yoff)
      continue;
    groups[{operand(b->getPointerOperand()),
            layoutType(b->getSourceElementType()), *yoff - *xoff,
            b->getPointerAddressSpace()}]
        .push_back(b->getName().str());
  }
  return groups;
}

json::Array layoutShifts(Side &y, const Map &m) {
  json::Array result;
  for (auto &[key, names] : shiftGroups(y, m)) {
    if (names.size() < 3)
      continue;
    auto &[base, type, delta, space] = key;
    json::Array accesses;
    for (auto &name : names)
      accesses.push_back(name);
    result.push_back(json::Object{{"base", base},
                                  {"source_type", type},
                                  {"address_space", space},
                                  {"delta", delta},
                                  {"accesses", std::move(accesses)}});
  }
  return result;
}

// Detect relative order reversals in the original block lists, not in the
// aligned rendering. Group blocks only across CFG edges present on both sides.
json::Array movedRegions(Side &x, Side &y, const Map &m) {
  std::map<BB *, int> direction;
  int high = -1, low = x.blocks.size();
  for (auto *b : y.blocks)
    if (auto *a = lookup(m, b)) {
      int rank = x.id.at(a);
      if (rank < high)
        direction[b] = 1;
      high = std::max(high, rank);
    }
  for (auto *b : llvm::reverse(y.blocks))
    if (auto *a = lookup(m, b)) {
      int rank = x.id.at(a);
      if (rank > low && !direction.count(b))
        direction[b] = -1;
      low = std::min(low, rank);
    }
  std::set<BB *> seen;
  json::Array result;
  for (auto *root : y.blocks) {
    if (!direction.count(root) || !seen.insert(root).second)
      continue;
    vector<BB *> queue{root};
    json::Array labels, calls;
    for (size_t i = 0; i < queue.size(); ++i) {
      auto *b = queue[i], *a = cast<BB>(lookup(m, b));
      labels.push_back(b->getName().str());
      for (auto &inst : *b)
        if (auto *c = dyn_cast<CallBase>(&inst))
          if (auto *f = c->getCalledFunction(); f && !f->isIntrinsic())
            calls.push_back(f->getName().str());
      auto extend = [&](BB *q, bool forward) {
        if (!direction.count(q) || direction.at(q) != direction.at(root))
          return;
        auto *p = cast<BB>(lookup(m, q));
        if (is_contained(successors(forward ? a : p), forward ? p : a) &&
            seen.insert(q).second)
          queue.push_back(q);
      };
      for (auto *q : successors(b))
        extend(q, true);
      for (auto *q : predecessors(b))
        extend(q, false);
    }
    if (queue.size() > 1)
      result.push_back(json::Object{
          {"blocks", std::move(labels)},
          {"calls", std::move(calls)},
          {"relative_order", direction.at(root) > 0 ? "later" : "earlier"}});
  }
  return result;
}
