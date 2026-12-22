namespace compact {
// Each selected line belongs to the compact diff itself. Shared lines are
// always kept on both sides, even when a dependency exists on just one side.
struct Context {
  View &view;
  Source &src;
  vector<size_t> rows;
  std::set<size_t> &keep;
  std::set<Value *> changed;
  std::map<BB *, std::set<BB *>> control;

  Context(View &v, Source &s, const Diff &d, char sign, std::set<size_t> &k)
      : view(v), src(s), keep(k) {
    for (size_t j = 0; j < d.lines.size(); ++j) {
      char c = d.lines[j][0];
      if (c != ' ' && c != sign)
        continue;
      if (c == sign) {
        changed.insert(view.owners.at(rows.size()));
        keep.insert(j);
      }
      rows.push_back(j);
    }
  }
  void select(Value *v) {
    auto it = view.index.find(v);
    if (it == view.index.end())
      return;
    for (auto j : it->second)
      keep.insert(rows.at(j));
  }
  void inputs(Inst *i) {
    for (auto &u : i->operands()) {
      if (auto *g = dyn_cast<Inst>(u.get()); g && src.fold.count(g))
        inputs(g);
      else
        select(u.get());
    }
  }
  void seed() {
    if (!src.s.f)
      return;
    select(src.s.f);
    std::set<BB *> blocks;
    for (auto *v : changed) {
      select(v);
      if (auto *i = dyn_cast<Inst>(v))
        blocks.insert(i->getParent());
      if (auto *b = dyn_cast<BB>(v))
        blocks.insert(b);
      if (!isa<Inst, GlobalVariable>(v))
        continue;
      SmallVector<User *> users(v->users());
      std::set<User *> seen;
      while (!users.empty()) {
        auto *u = users.pop_back_val();
        if (!seen.insert(u).second)
          continue;
        if (isa<ConstantExpr>(u)) {
          users.append(u->user_begin(), u->user_end());
          continue;
        }
        if (auto *i = dyn_cast<Inst>(u); i && src.fold.count(i))
          select(*i->user_begin());
        else
          select(u);
      }
    }
    if (blocks.empty())
      return;
    // A branch controls the nodes on each successor's postdominator path
    // up to (but excluding) the branch's immediate postdominator.
    PostDominatorTree tree(*src.s.f);
    for (auto *b : src.order) {
      if (b->getTerminator()->getNumSuccessors() < 2 || !tree.getNode(b))
        continue;
      auto *stop = tree.getNode(b)->getIDom();
      for (auto *q : successors(b))
        for (auto *p = tree.getNode(q); p && p != stop; p = p->getIDom())
          if (p->getBlock())
            control[p->getBlock()].insert(b);
    }
    for (auto *b : blocks) {
      select(b);
      for (auto &i : *b) {
        select(&i);
        inputs(&i);
        if (auto *p = dyn_cast<PHINode>(&i))
          for (auto *pred : p->blocks())
            select(pred->getTerminator());
      }
      for (auto *p : control[b]) {
        select(p->getTerminator());
        inputs(p->getTerminator());
      }
    }
  }
  // Keep multiline statements whole. Include labels and global data used
  // through constant expressions, without recursively expanding all blocks.
  void close() {
    for (size_t i = 0; i < rows.size(); ++i) {
      if (!keep.count(rows[i]))
        continue;
      auto *v = view.owners[i];
      select(v);
      auto *inst = dyn_cast<Inst>(v);
      if (!inst)
        continue;
      select(inst->getParent());
      SmallVector<Value *> work(inst->operand_values());
      while (!work.empty()) {
        auto *w = work.pop_back_val();
        if (isa<GlobalVariable>(w))
          select(w);
        if (auto *e = dyn_cast<ConstantExpr>(w))
          for (auto &u : e->operands())
            work.push_back(u);
        if (auto *g = dyn_cast<Inst>(w); g && src.fold.count(g))
          work.push_back(g->getOperand(0));
      }
    }
  }
};

std::set<size_t> slice(Source &x, Source &y, View &a, View &b, const Diff &d) {
  std::set<size_t> keep;
  Context left(a, x, d, '-', keep), right(b, y, d, '+', keep);
  left.seed();
  right.seed();
  size_t prev;
  do {
    prev = keep.size();
    left.close();
    right.close();
  } while (prev != keep.size());
  return keep;
}
} // namespace compact
