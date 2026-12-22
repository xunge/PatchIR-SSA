#include "Joint.h"

#include "Evidence.h"

#include "Refinement.h"
Lines tokens(const Diff &d, char sign) {
  Lines out;
  for (auto &l : d.lines)
    if (l[0] == sign) {
      for (size_t k = 1; k < l.size();) {
        if (isspace((unsigned char)l[k])) {
          k++;
          continue;
        }
        size_t j = k++;
        auto word = [](unsigned char c) {
          return isalnum(c) || c == '_' || c == '%' || c == '@' || c == '.';
        };
        if (word(l[j]))
          while (k < l.size() && word(l[k]))
            k++;
        out.push_back(l.substr(j, k - j));
      }
    }
  return out;
}
// Token scoring needs only the LCS length. Never build a reconstruction
// node for every pair of repeated tokens (commas, types, parentheses...).
int edits(const Diff &d) {
  auto a = tokens(d, '-'), b = tokens(d, '+');
  if (a.size() < b.size())
    a.swap(b);
  std::map<string, vector<int>> positions;
  for (int j = int(b.size()) - 1; j >= 0; --j)
    positions[b[j]].push_back(j);
  vector<int> tail;
  for (auto &t : a) {
    auto it = positions.find(t);
    if (it == positions.end())
      continue;
    for (int j : it->second) {
      auto end = std::lower_bound(tail.begin(), tail.end(), j);
      if (end == tail.end())
        tail.push_back(j);
      else
        *end = j;
    }
  }
  return int(a.size() + b.size() - 2 * tail.size());
}
Lines tokensForLine(const string &line) {
  Lines l;
  for (size_t k = 0; k < line.size(); k++)
    if (line[k] == '%') {
      auto end = line.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_",
                                        k + 1);
      l.push_back(line.substr(k, end - k));
    }
  return l;
}
struct Optimizer {
  Matcher &ma;
  Side &x, &y;
  Lines l;
  Map best;
  int tried = 0, accepted = 0;
  string path;
  Optimizer(Matcher &m, Map initial, string p)
      : ma(m), x(m.x), y(m.y), best(initial), path(p) {
    x.assign({}, nullptr);
    l = x.render(x.blocks);
  }
  Lines render(const Map &m) {
    validateMap(m);
    y.assign(m, &x);
    return y.render(layout(x, y, m), true);
  }
  auto rank(const Map &m, const Diff &d) {
    int confidence = 0, bb = 0, ssa = 0;
    for (auto *b : y.blocks)
      if (auto *a = lookup(m, b)) {
        bb++;
        confidence += ma.block(cast<BB>(a), b, m);
      }
    for (auto *i : y.ins)
      if (auto *a = lookup(m, i)) {
        ssa += !i->getType()->isVoidTy();
        confidence += sunk(a, i, m) ? 40 : ma.inst(cast<Inst>(a), i, m, true);
      }
    if (level >= 4) {
      // Repeated evidence can outweigh a coincidentally equal byte offset.
      for (auto &[key, accesses] : shiftGroups(y, m))
        if (accesses.size() >= 3)
          confidence += 32 * int(accesses.size());
      confidence -= 96 * int(unsupportedPairs(y, m).size());
    }
    return std::make_tuple(d.cost(), -confidence, -ssa, -bb, edits(d));
  }
  // Run last so replacements never displace exact matches or influence
  // the opcode-specific scoring in Matcher::inst.
  void alignReplacements() {
    std::set<Value *> used;
    for (auto &kv : best)
      used.insert(kv.second);
    int cost = -1, budget = 128;
    for (auto *b : y.ins) {
      if (best.count(b))
        continue;
      auto *a = replacementSource(b, best);
      if (!a || used.count(a))
        continue;
      if (cost < 0)
        cost = Diff(l, render(best)).cost();
      Map candidate = best;
      candidate[b] = a;
      int next = Diff(l, render(candidate)).cost();
      ++tried;
      if (next < cost) {
        best = std::move(candidate);
        used.insert(a);
        cost = next;
        ++accepted;
        ma.log.push_back("replacement " + number(x.id[a]) + " to " +
                         number(y.id[b]) + " cost " + number(cost));
      }
      if (--budget == 0)
        break;
    }
  }
  // A group of speculative matches can be introduced even in the last
  // search round. Reconsider them together before opcode replacements.
  void refineStorage() {
    auto weak = unsupportedPairs(y, best);
    if (weak.empty())
      return;
    Map filtered = best;
    for (auto *q : weak)
      filtered.erase(q);
    auto score = rank(best, Diff(l, render(best)));
    auto consider = [&](Map candidate) {
      for (auto it = candidate.begin(); it != candidate.end();) {
        auto [b, a] = *it;
        if (a->getValueID() != b->getValueID() && !sunk(a, b, candidate))
          it = candidate.erase(it);
        else
          ++it;
      }
      auto right = render(candidate);
      Diff d(l, right);
      validateDiff(l, right, d);
      ++tried;
      auto next = rank(candidate, d);
      if (next < score) {
        score = next;
        best = std::move(candidate);
        ++accepted;
        ma.log.push_back("improved storage cost " + number(d.cost()));
      }
    };
    consider(filtered);
    // Reassign released slots by allocated type and aligned consumers.
    vector<Edge> edges;
    std::set<Value *> used;
    for (auto &[b, a] : filtered)
      used.insert(a);
    for (auto *q : weak)
      if (auto *b = dyn_cast<AllocaInst>(q))
        for (auto *p : x.ins)
          if (auto *a = dyn_cast<AllocaInst>(p))
            if (!used.count(a) &&
                same(filtered, a->getParent(), b->getParent()) &&
                ma.g.key[a] == ma.h.key[b] &&
                layoutType(a->getAllocatedType()) ==
                    layoutType(b->getAllocatedType()))
              edges.push_back(
                  {ma.inst(a, b, filtered, true), x.id[a], y.id[b]});
    if (!edges.empty()) {
      selectEdges(edges, x.ins, y.ins, filtered);
      consider(filtered);
      // A batch can hide a better individual choice among repeated slots.
      int remaining = 16;
      for (auto edge : edges) {
        auto *a = x.ins[edge.i], *b = y.ins[edge.j];
        if (lookup(best, b) == a ||
            llvm::any_of(best, [&](const auto &kv) { return kv.second == a; }))
          continue;
        Map single = best;
        single[b] = a;
        consider(std::move(single));
        if (!--remaining)
          break;
      }
    }
    int budget = 16;
    for (auto *q : weak) {
      if (!budget--)
        break;
      if (lookup(best, q)) {
        Map single = best;
        single.erase(q);
        consider(std::move(single));
      }
    }
  }
  void refineAlignment() {
    if (!x.f || !y.f)
      return;
    Refinement search(ma);
    Diff current(l, render(best));
    int cost = current.cost();
    if (!cost)
      return;
    auto propose = [&](const Map &pairs, StringRef name) {
      if (pairs.empty())
        return;
      Map next = pairs;
      std::set<Value *> claimed;
      for (auto &[b, a] : pairs)
        if (!claimed.insert(a).second)
          return;
      for (auto &[b, a] : best)
        if (!claimed.count(a))
          next.emplace(b, a);
      // Do not invalidate earlier cross-opcode proofs.
      for (auto &[b, a] : next)
        if (a->getValueID() != b->getValueID() && !sunk(a, b, next) &&
            replacementSource(cast<Inst>(b), next) != a)
          return;
      if (next == best)
        return;
      auto candidate = render(next);
      Diff diff(l, candidate);
      ++tried;
      validateDiff(l, candidate, diff);
      if (diff.cost() >= cost || edits(diff) > edits(current))
        return;
      current = std::move(diff);
      ++accepted;
      best = std::move(next);
      cost = current.cost();
      ma.log.push_back("improved " + name.str() + " cost " + number(cost));
    };
    auto alignBlocks = [&](const Map &blocks, StringRef label) {
      if (blocks.empty())
        return;
      Map combined = blocks;
      Joint joint{ma, best};
      for (auto &[b, a] : blocks) {
        if (!isa<BB>(b))
          continue;
        auto seq = joint.sequence(cast<BB>(a), cast<BB>(b));
        combined.insert(seq.begin(), seq.end());
      }
      propose(combined, (label + " sequences").str());
      propose(blocks, (label + " labels").str());
    };
    alignBlocks(search.ordered(best), "ordered");
    if (x.blocks.size() != y.blocks.size() &&
        x.blocks.front()->getTerminator()->getOpcode() !=
            y.blocks.front()->getTerminator()->getOpcode())
      alignBlocks(search.ordered(best, true), "entry split");
    alignBlocks(search.branches(best), "branch");
    for (int round = 0; round < 4 && cost; ++round) {
      y.assign(best, &x);
      auto pairs = search.expressions(best, current);
      int prev = cost;
      propose(pairs, "equal expressions");
      if (prev == cost && pairs.size() > 1) {
        int budget = 12;
        for (auto *b : y.ins)
          if (pairs.count(b) && budget > 0) {
            propose(Map{{b, pairs.at(b)}}, "equal expression");
            --budget;
          }
      }
      if (prev == cost)
        break;
    }
  }
  void run() {
    for (int round = 0; round < 12; round++) {
      Map m = best;
      auto r = render(m);
      Diff d(l, r);
      auto score = rank(m, d);
      if (!d.cost())
        break;
      auto attempt = [&](Map c, string label) {
        for (auto it = c.begin(); it != c.end();) {
          auto [b, a] = *it;
          if (a->getValueID() != b->getValueID() && !sunk(a, b, c))
            it = c.erase(it);
          else
            ++it;
        }
        auto next = render(c);
        Diff alt(l, next);
        validateDiff(l, next, alt);
        tried++;
        ma.log.push_back(label + " cost " + number(alt.cost()));
        if (iterations && label.find("ssa") != 0)
          save(path + number(round) + "_" + label + ".diff", join(alt.lines));
        if (alt.cost() > std::get<0>(score))
          return;
        auto val = rank(c, alt);
        if (val < score) {
          score = val;
          best = c;
          ma.log.push_back("improved " + label);
        }
      };
      if (level >= 4 && round < 3)
        jointSearch(ma, m, attempt);
      for (auto *b : y.blocks)
        if (!m.count(b) && !b->isEntryBlock()) {
          for (auto *q : y.blocks)
            if (m.count(q) && !q->isEntryBlock()) {
              if (!is_contained(successors(q), b) &&
                  !is_contained(successors(b), q) &&
                  !is_contained(successors(ma.h.dom[b] ? ma.h.dom[b] : b), q))
                continue;
              Map c = m;
              c[b] = c.at(q);
              c.erase(q);
              attempt(c, "split_" + number(y.id[q]) + "_to_" + number(y.id[b]));
            }
        }
      if (level >= 2) {
        // Re-solve both assignment problems with an entire loop pinned.
        for (auto *b : y.blocks)
          if (ma.h.header[b] == b && !m.count(b))
            for (auto *a : x.blocks)
              if (ma.g.header[a] == a &&
                  sim(ma.g.loops[a], ma.h.loops[b], 100) >= 55) {
                attempt(ma.run(a, b),
                        "loop_" + number(x.id[a]) + "_to_" + number(y.id[b]));
              }
        Map inv;
        for (auto &kv : m)
          inv[kv.second] = kv.first;
        std::set<string> touched;
        for (auto &line : d.lines)
          if (line[0] != ' ') {
            for (auto &t : tokensForLine(line))
              if (t[0] == '%')
                touched.insert(t.substr(1));
          }
        int budget = 128;
        for (auto *a : x.ins) {
          if (a->getType()->isVoidTy() || !touched.count(a->getName().str()) ||
              budget <= 0)
            continue;
          for (auto *b : y.ins) {
            if (budget <= 0 || lookup(m, b) == a || ma.g.key[a] != ma.h.key[b])
              continue;
            if (ma.g.header[a->getParent()] &&
                !same(m, ma.g.header[a->getParent()],
                      ma.h.header[b->getParent()]))
              continue;
            auto *peer = dyn_cast_or_null<Inst>(lookup(inv, a));
            auto *prior = dyn_cast_or_null<Inst>(lookup(m, b));
            bool user = false;
            for (auto *u : b->users())
              if (auto *v = lookup(m, u))
                user |= is_contained(a->users(), v);
            bool related = same(m, a->getParent(), b->getParent());
            if (!related && !user)
              continue;
            if (!related && (a->mayReadOrWriteMemory() || isa<CallBase>(a)))
              continue;
            if (ma.inst(a, b, m) < (related ? 22 : 20))
              continue;
            if (peer && prior && ma.inst(prior, peer, m) < 18)
              continue;
            Map c = m;
            if (peer)
              c.erase(peer);
            if (peer && prior)
              c[peer] = prior;
            c[b] = a;
            attempt(c, "ssa_" + number(x.id[a]) + "_to_" + number(y.id[b]));
            budget--;
          }
        }
      }
      if (level >= 3) {
        Map inverse;
        for (auto &kv : m)
          inverse[kv.second] = kv.first;
        for (auto *a : x.ins)
          if (isa<PHINode>(a) && !inverse.count(a))
            for (auto *b : y.ins)
              if (!m.count(b) && sunk(a, b, m)) {
                Map c = m;
                c[b] = a;
                attempt(c,
                        "sunk_" + number(x.id[a]) + "_to_" + number(y.id[b]));
              }
        // Symmetric merge: let either predecessor or successor supply the
        // label.
        for (auto *a : x.blocks)
          if (!a->isEntryBlock() && !inverse.count(a))
            for (auto *b : y.blocks)
              if (!b->isEntryBlock() && m.count(b)) {
                auto *q = cast<BB>(m.at(b));
                if (!is_contained(successors(q), a) &&
                    !is_contained(successors(a), q))
                  continue;
                Map c = m;
                c[b] = a;
                attempt(c,
                        "merge_" + number(x.id[a]) + "_to_" + number(y.id[b]));
              }
      }
      if (level >= 4) {
        // Evaluate nearby competing labels and their effects on all references.
        int remaining = 64;
        for (auto *b : y.blocks)
          if (!b->isEntryBlock() && m.count(b)) {
            auto *a = cast<BB>(m.at(b));
            if (ma.g.bag[a] == ma.h.bag[b])
              continue;
            for (auto *q : y.blocks)
              if (y.id[q] > y.id[b] && m.count(q) && remaining > 0) {
                auto *z = cast<BB>(m.at(q));
                if (ma.h.header[b] != ma.h.header[q] ||
                    sim(ma.g.bag[a], ma.h.bag[q], 100) < 45 ||
                    sim(ma.g.bag[z], ma.h.bag[b], 100) < 45)
                  continue;
                Map c = m;
                std::swap(c[b], c[q]);
                remaining--;
                attempt(c,
                        "swap_" + number(y.id[b]) + "_with_" + number(y.id[q]));
              }
          }
      }
      if (level >= 5) {
        // Two independent loop duplications can interact at a common exit.
        vector<std::pair<BB *, BB *>> options;
        for (auto *b : y.blocks)
          if (ma.h.header[b] == b && !m.count(b))
            for (auto *a : x.blocks)
              if (ma.g.header[a] == a &&
                  sim(ma.g.loops[a], ma.h.loops[b], 100) >= 55)
                options.emplace_back(a, b);
        int budget = 12;
        for (auto [a, b] : options)
          for (auto [p, q] : options)
            if (a != p && y.id[b] < y.id[q] && budget > 0) {
              budget--;
              attempt(ma.run(a, b, p, q),
                      "loops_" + number(x.id[a]) + "_" + number(y.id[b]) + "_" +
                          number(x.id[p]) + "_" + number(y.id[q]));
            }
        // Let the last piece of a split chain inherit the earlier label.
        for (auto *b : y.blocks)
          if (!m.count(b) && ma.h.dom[b] && m.count(ma.h.dom[b])) {
            auto *p = ma.h.dom[b];
            if (p->isEntryBlock())
              continue;
            for (auto *q : successors(b))
              if (m.count(q) && q != p && !q->isEntryBlock() &&
                  ma.h.header[p] && ma.h.header[p] == ma.h.header[q] &&
                  ma.h.back.count(q)) {
                Map c = m;
                std::swap(c[p], c[q]);
                attempt(c, "latch_" + number(y.id[p]) + "_with_" +
                               number(y.id[q]));
              }
          }
      }
      if (best == m)
        break;
      accepted++;
    }
    if (level >= 4)
      refineStorage();
    if (level >= 2)
      alignReplacements();
    if (level >= 5)
      refineAlignment();
  }
};
