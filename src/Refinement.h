// Recover alignments obscured by inserted guards, duplicated error paths
// and short block splits. Keep the existing mapping outside the proposal.
struct Refinement {
  Matcher &ma;
  Side &x, &y;
  explicit Refinement(Matcher &matcher) : ma(matcher), x(ma.x), y(ma.y) {}

  // Align ordered runs of similar blocks. Similarity and matching terminator
  // opcodes support a pair; unrelated blocks can be skipped on either side.
  Map ordered(const Map &m, bool splitEntry = false) {
    size_t n = x.blocks.size(), k = y.blocks.size();
    if (n < 2 || k < 2 || n * k > 65536)
      return {};
    vector<vector<int>> dp(n + 1, vector<int>(k + 1));
    vector<vector<int>> weight(n, vector<int>(k));
    size_t start = splitEntry ? 0 : 1;
    for (size_t i = n; i-- > start;)
      for (size_t j = k; j-- > start;) {
        auto *a = x.blocks[i], *b = y.blocks[j];
        int score = sim(ma.g.bag[a], ma.h.bag[b], 100);
        if (score >= 52) {
          score += 10 * (a->getTerminator()->getOpcode() ==
                         b->getTerminator()->getOpcode());
          // An entry split can shift every existing match by an entire run.
          if (!splitEntry)
            score += 10 * same(m, a, b);
          weight[i][j] = score - 42;
        }
        dp[i][j] = std::max(
            {dp[i + 1][j], dp[i][j + 1], dp[i + 1][j + 1] + weight[i][j]});
      }
    Map result;
    for (size_t i = start, j = start; i < n && j < k;) {
      if (weight[i][j] && dp[i][j] == dp[i + 1][j + 1] + weight[i][j]) {
        auto *a = x.blocks[i++], *b = y.blocks[j++];
        if (splitEntry && (a->isEntryBlock() || b->isEntryBlock())) {
          // A guard may move the old entry's computations into a successor.
          // Only the instructions can inherit names across this boundary.
          if (a->isEntryBlock() != b->isEntryBlock()) {
            auto seq = Joint{ma, m}.sequence(a, b);
            result.insert(seq.begin(), seq.end());
          }
        } else if (!same(m, a, b))
          result[b] = a;
      } else if (dp[i + 1][j] > dp[i][j + 1])
        ++i;
      else
        ++j;
    }
    return result;
  }

  // Propagate both edges of matched conditions through guard-heavy regions.
  // A join is eligible only if all contributing pairs agree in both directions.
  Map branches(const Map &m) {
    std::map<BB *, std::set<BB *>> forward, inverse;
    for (auto *b : y.blocks) {
      auto *a = dyn_cast_or_null<BB>(lookup(m, b));
      if (!a)
        continue;
      auto *p = dyn_cast<BranchInst>(a->getTerminator());
      auto *q = dyn_cast<BranchInst>(b->getTerminator());
      if (!p || !q || p->isConditional() != q->isConditional())
        continue;
      if (p->isConditional() && !same(m, p->getCondition(), q->getCondition()))
        continue;
      for (unsigned i = 0; i < p->getNumSuccessors(); ++i) {
        auto *u = p->getSuccessor(i), *v = q->getSuccessor(i);
        forward[v].insert(u);
        inverse[u].insert(v);
      }
    }
    Map pairs;
    for (auto &[b, choices] : forward) {
      auto *a = *choices.begin();
      if (choices.size() == 1 && inverse[a].size() == 1 && !a->isEntryBlock() &&
          !b->isEntryBlock() && !same(m, a, b) && ma.similarity(a, b) >= 36)
        pairs[b] = a;
    }
    return pairs;
  }

  // Match unique, identical expression bodies after substituting the current
  // names. A pure computation may move across an inserted guard. For memory
  // instructions require both block and consumer evidence.
  Map expressions(const Map &m, const Diff &diff) {
    std::map<string, Inst *> old, now;
    for (auto *i : x.ins)
      if (i->hasName())
        old.emplace(i->getName().str(), i);
    for (auto *i : y.ins)
      if (i->hasName())
        now.emplace(i->getName().str(), i);
    std::map<string, Inst *> removed, added;
    for (auto &line : diff.lines) {
      if (line[0] == ' ' || line.compare(1, 3, "  %"))
        continue;
      auto pos = line.find(" = ", 4);
      if (pos == string::npos)
        continue;
      auto &names = line[0] == '-' ? old : now;
      auto it = names.find(line.substr(4, pos - 4));
      if (it == names.end())
        continue;
      auto *i = it->second;
      if (isa<PHINode, CallBase, AllocaInst>(i) || i->isTerminator())
        continue;
      auto &table = line[0] == '-' ? removed : added;
      auto [entry, unique] = table.emplace(line.substr(pos + 3), i);
      if (!unique)
        entry->second = nullptr;
    }
    Map pairs;
    for (auto &[body, b] : added) {
      auto it = removed.find(body);
      if (!b || it == removed.end() || !it->second)
        continue;
      auto *a = it->second;
      if (same(m, a, b) || ma.g.key[a] != ma.h.key[b])
        continue;
      bool local = same(m, a->getParent(), b->getParent());
      bool user = false;
      for (auto &use : b->uses())
        if (auto *u = dyn_cast_or_null<Inst>(lookup(m, use.getUser())))
          if (use.getOperandNo() < u->getNumOperands() &&
              u->getOperand(use.getOperandNo()) == a)
            user = true;
      if (b->mayReadOrWriteMemory() && (!local || !user))
        continue;
      if (!local && !user) {
        // Distinct loop copies can compute the same expression independently.
        if (!same(m, ma.g.header[a->getParent()],
                  ma.h.header[b->getParent()]) &&
            (ma.g.header[a->getParent()] || ma.h.header[b->getParent()]))
          continue;
        auto *prior = dyn_cast_or_null<BB>(lookup(m, b->getParent()));
        bool adjacent =
            prior && (is_contained(successors(prior), a->getParent()) ||
                      is_contained(successors(a->getParent()), prior));
        for (auto *p : predecessors(b->getParent()))
          adjacent |= same(m, a->getParent(), p);
        for (auto *p : successors(b->getParent()))
          adjacent |= same(m, a->getParent(), p);
        // Two consecutive guard insertions can separate the old comparison
        // from its block. The original two destinations still identify it.
        auto *p = dyn_cast<BranchInst>(a->getParent()->getTerminator());
        auto *q = dyn_cast<BranchInst>(b->getParent()->getTerminator());
        bool guard = p && q && p->isConditional() && q->isConditional() &&
                     p->getCondition() == a && q->getCondition() == b &&
                     same(m, p->getSuccessor(0), q->getSuccessor(0)) &&
                     same(m, p->getSuccessor(1), q->getSuccessor(1));
        if (!adjacent && !guard)
          continue;
      }
      pairs[b] = a;
    }
    return pairs;
  }
};
