#include "Renderer.h"
using Bag = std::map<string, int>;
int sim(const Bag &a, const Bag &b, int w) {
  int n = 0, d = 0;
  for (auto &[k, v] : a) {
    d += v;
    if (b.count(k))
      n += std::min(v, b.at(k));
  }
  for (auto &[k, v] : b)
    d += v;
  return d ? 2 * w * n / d : 0;
}
struct Graph {
  Side &s;
  std::map<BB *, Bag> bag;
  std::map<Inst *, string> key, offsets;
  std::map<BB *, BB *> dom, post, header;
  std::map<BB *, int> depth, scc, role;
  std::map<BB *, Bag> loops;
  std::map<Inst *, int> carried; // 1 loop-carried, 2 constant-step induction
  std::map<BB *, vector<BB *>> back;
  Graph(Side &t) : s(t) {
    if (!s.f)
      return;
    DominatorTree dt(*s.f);
    PostDominatorTree pt(*s.f);
    LoopInfo li(dt);
    for (auto it = scc_begin(s.f); !it.isAtEnd(); ++it)
      for (auto *b : *it)
        scc[b] = it.hasCycle() ? it->size() : 0;
    for (auto *b : s.blocks) {
      auto parent = [&](auto &tree) {
        auto *n = tree.getNode(b);
        return n && n->getIDom() ? n->getIDom()->getBlock() : nullptr;
      };
      dom[b] = parent(dt);
      post[b] = parent(pt);
      string prev;
      for (auto &i : *b) {
        string k = string(i.getOpcodeName()) + " " + printIR(*i.getType());
        key[&i] = k;
        bag[b][k]++;
        bag[b][prev + "/" + k]++;
        prev = k;
        if (auto *c = dyn_cast<CmpInst>(&i))
          bag[b]["pred" + number(c->getPredicate())]++;
        for (auto &u : i.operands())
          if (isa<Constant>(u))
            bag[b][operand(u)]++;
        auto a = address(i);
        if (!a.empty()) {
          offsets[&i] = a.substr(a.rfind(','));
          bag[b][offsets.at(&i)]++;
        }
      }
      if (auto *l = li.getLoopFor(b)) {
        depth[b] = l->getLoopDepth();
        header[b] = l->getHeader();
        role[b] =
            (header[b] == b) + 2 * l->isLoopLatch(b) + 4 * l->isLoopExiting(b);
        for (auto &[k, v] : bag[b])
          loops[header[b]][k] += v;
      }
    }
    for (auto *l : li.getLoopsInPreorder()) {
      BB *head = l->getHeader();
      for (auto *pred : predecessors(head))
        if (l->contains(pred))
          back[pred].push_back(head);
      for (auto &p : head->phis()) {
        for (unsigned k = 0; k < p.getNumIncomingValues(); k++)
          if (l->contains(p.getIncomingBlock(k))) {
            carried[&p] = std::max(1, carried[&p]);
            if (auto *op = dyn_cast<BinaryOperator>(p.getIncomingValue(k)))
              if ((op->getOpcode() == Inst::Add ||
                   op->getOpcode() == Inst::Sub) &&
                  op->getOperand(0) == &p &&
                  isa<ConstantInt>(op->getOperand(1)))
                carried[&p] = 2;
          }
      }
      if (auto *p = l->getLoopPreheader())
        role[p] |= 8;
      SmallVector<BB *> exits;
      l->getExitBlocks(exits);
      for (auto *p : exits)
        role[p] |= 16;
    }
  }
};
Value *lookup(const Map &m, Value *v) {
  auto it = m.find(v);
  return it == m.end() ? nullptr : it->second;
}
bool same(const Map &m, Value *a, Value *b) {
  if (!a || !b)
    return false;
  if (isa<Constant>(a) && isa<Constant>(b))
    return operand(a) == operand(b);
  return lookup(m, b) == a;
}
struct Edge {
  int score, i, j;
  bool operator<(const Edge &o) const {
    if (score != o.score)
      return score > o.score;
    if (abs(i - j) != abs(o.i - o.j))
      return abs(i - j) < abs(o.i - o.j);
    return std::tie(i, j) < std::tie(o.i, o.j);
  }
};
template <class T>
void selectEdges(vector<Edge> &es, vector<T *> &x, vector<T *> &y, Map &m) {
  std::sort(es.begin(), es.end());
  std::set<T *> used;
  for (auto e : es)
    if (!m.count(y[e.j]) && used.insert(x[e.i]).second)
      m[y[e.j]] = x[e.i];
}
struct Matcher {
  Side &x, &y;
  Graph g, h;
  Lines log;
  // Bag scores do not change when local names or candidate pairs change.
  vector<int8_t> similarities;
  Matcher(Side &a, Side &b) : x(a), y(b), g(x), h(y) {
    auto count = x.blocks.size() * y.blocks.size();
    if (count <= 1024 * 1024)
      similarities.assign(count, -1);
  }
  int similarity(BB *a, BB *b) {
    if (similarities.empty())
      return sim(g.bag[a], h.bag[b], 60);
    auto &value = similarities[x.id.at(a) * y.blocks.size() + y.id.at(b)];
    if (value < 0)
      value = sim(g.bag[a], h.bag[b], 60);
    return value;
  }
  Map args() {
    Map m;
    if (!x.f || !y.f)
      return m;
    int n = x.f->arg_size(), p = y.f->arg_size();
    vector<vector<int>> dp(n + 1, vector<int>(p + 1));
    auto useBag = [](Argument *arg) {
      Bag bag;
      for (auto &u : arg->uses())
        if (auto *i = dyn_cast<Inst>(u.getUser()))
          bag[string(i->getOpcodeName()) + "." + number(u.getOperandNo())]++;
      return bag;
    };
    auto weight = [&](int i, int j) {
      auto *a = x.f->getArg(i);
      auto *b = y.f->getArg(j);
      if (printIR(*a->getType()) != printIR(*b->getType()))
        return 0;
      return 100 + sim(useBag(a), useBag(b), 10);
    };
    for (int i = n - 1; i >= 0; i--)
      for (int j = p - 1; j >= 0; j--)
        dp[i][j] = std::max(
            {dp[i + 1][j], dp[i][j + 1], dp[i + 1][j + 1] + weight(i, j)});
    for (int i = 0, j = 0; i < n && j < p;)
      if (weight(i, j) && dp[i][j] == dp[i + 1][j + 1] + weight(i, j))
        m[y.f->getArg(j++)] = x.f->getArg(i++);
      else if (dp[i + 1][j] > dp[i][j + 1])
        i++;
      else
        j++;
    return m;
  }
  int block(BB *a, BB *b, const Map &m) {
    int w = similarity(a, b);
    if (a->getTerminator()->getOpcode() == b->getTerminator()->getOpcode())
      w += 6;
    for (auto *p : predecessors(b))
      if (auto *q = dyn_cast_or_null<BB>(lookup(m, p)))
        if (is_contained(predecessors(a), q))
          w += 12;
    for (auto *p : successors(b))
      if (auto *q = dyn_cast_or_null<BB>(lookup(m, p)))
        if (is_contained(successors(a), q))
          w += 14;
    w += 9 * same(m, g.dom[a], h.dom[b]) + 8 * same(m, g.post[a], h.post[b]);
    w += 4 * (g.depth[a] == h.depth[b]) + 5 * (g.role[a] == h.role[b]) +
         3 * (g.scc[a] == h.scc[b]);
    if (g.header[a] && h.header[b])
      w += sim(g.loops[g.header[a]], h.loops[h.header[b]], 10) +
           18 * same(m, g.header[a], h.header[b]);
    for (auto &i : *b)
      if (auto *v = dyn_cast_or_null<Inst>(lookup(m, &i)))
        w += 3 * (v->getParent() == a);
    return w;
  }
  int inst(Inst *a, Inst *b, const Map &m, bool detailed = false) {
    if (g.key[a] != h.key[b])
      return -1000;
    int w = 24 * same(m, a->getParent(), b->getParent());
    if (level >= 4) {
      if (auto *la = dyn_cast<LoadInst>(a)) {
        auto *lb = cast<LoadInst>(b);
        if (lookup(m, lb->getPointerOperand()))
          w += same(m, la->getPointerOperand(), lb->getPointerOperand()) ? 14
                                                                         : -14;
      }
      if (isa<GetElementPtrInst>(a)) {
        auto pa = g.offsets.find(a), pb = h.offsets.find(b);
        if (pa != g.offsets.end() && pb != h.offsets.end())
          w += pa->second == pb->second ? 12 : -8;
      }
      if (auto *ca = dyn_cast<CallBase>(a)) {
        auto *cb = cast<CallBase>(b);
        if (same(m, ca->getCalledOperand(), cb->getCalledOperand()))
          w += 12;
        else if (detailed) {
          // Permit a renamed API when the signature and uses support it.
          w -=
              printIR(*ca->getFunctionType()) == printIR(*cb->getFunctionType())
                  ? 8
                  : 28;
        }
      }
      if (detailed) {
        if (auto *alloc = dyn_cast<AllocaInst>(a)) {
          auto *other = cast<AllocaInst>(b);
          w += alloc->getAlign() == other->getAlign() ? 4 : -4;
          w += printIR(*alloc->getAllocatedType()) ==
                       printIR(*other->getAllocatedType())
                   ? 24
                   : -28;
        }
        if (auto *st = dyn_cast<StoreInst>(a))
          w += same(m, st->getPointerOperand(),
                    cast<StoreInst>(b)->getPointerOperand())
                   ? 6
                   : -4;
      }
    }
    if (auto *c = dyn_cast<CmpInst>(a))
      w += 5 * (c->getPredicate() == cast<CmpInst>(b)->getPredicate());
    w += 7 * same(m, a->getPrevNode(), b->getPrevNode()) +
         7 * same(m, a->getNextNode(), b->getNextNode());
    w += 5 * (x.id[a] - x.id[&a->getParent()->front()] ==
              y.id[b] - y.id[&b->getParent()->front()]);
    for (auto *u : b->users())
      if (auto *z = lookup(m, u))
        if (is_contained(a->users(), z))
          w += 10;
    if (auto *p = dyn_cast<PHINode>(a)) {
      auto *q = cast<PHINode>(b);
      if (level >= 5 && g.carried[a])
        w += g.carried[a] == h.carried[b] ? 10 : -10;
      for (unsigned j = 0; j < q->getNumIncomingValues(); j++) {
        auto *pred = dyn_cast_or_null<BB>(lookup(m, q->getIncomingBlock(j)));
        if (!pred)
          continue;
        int k = p->getBasicBlockIndex(pred);
        if (k >= 0)
          w += 4 + 14 * same(m, p->getIncomingValue(k), q->getIncomingValue(j));
      }
    }
    for (unsigned k = 0; k < std::min(a->getNumOperands(), b->getNumOperands());
         k++)
      if (!isa<PHINode>(a))
        w += same(m, a->getOperand(k), b->getOperand(k)) ? 12 : -2;
    return w;
  }
  Map run(BB *origin = nullptr, BB *copy = nullptr, BB *second = nullptr,
          BB *dest = nullptr) {
    auto compatible = [&](BB *a, BB *b) {
      if (!origin)
        return true;
      if (second && ((g.header[a] == second) != (h.header[b] == dest) ||
                     (a == second) != (b == dest)))
        return false;
      return (g.header[a] == origin) == (h.header[b] == copy) &&
             (a == origin) == (b == copy);
    };
    Map m = args();
    // Bound dense opcode buckets on large functions. Preserve sparse
    // candidates.
    std::map<string, vector<Inst *>> buckets;
    for (auto *b : y.ins)
      buckets[h.key[b]].push_back(b);
    vector<Map> seen;
    for (int t = 0; t < 24; t++) {
      Map next = args();
      vector<Edge> e;
      for (auto *a : x.blocks)
        for (auto *b : y.blocks) {
          int i = x.id[a], j = y.id[b];
          if (!compatible(a, b) || (!i) != (!j))
            continue;
          int w = i ? block(a, b, m) : 10000;
          if (w >= 32)
            e.push_back({w, i, j});
        }
      selectEdges(e, x.blocks, y.blocks, next);
      e.clear();
      Map ctx = m;
      for (auto *b : y.blocks)
        ctx.erase(b);
      for (auto &kv : next)
        ctx[kv.first] = kv.second;
      for (auto *a : x.ins)
        for (auto *b : buckets[g.key[a]]) {
          if (buckets[g.key[a]].size() > 256 && abs(x.id[a] - y.id[b]) > 48 &&
              !same(ctx, a->getPrevNode(), b->getPrevNode()) &&
              !same(ctx, a->getNextNode(), b->getNextNode()))
            continue;
          if (!compatible(a->getParent(), b->getParent()))
            continue;
          bool local = same(ctx, a->getParent(), b->getParent());
          if (!local &&
              (a->isTerminator() || g.key[a] != h.key[b] ||
               (g.header[a->getParent()] && h.header[b->getParent()] &&
                !same(ctx, g.header[a->getParent()],
                      h.header[b->getParent()]))))
            continue;
          int w = inst(a, b, ctx);
          if (w >= (local ? 14 : 26))
            e.push_back({w, x.id[a], y.id[b]});
        }
      selectEdges(e, x.ins, y.ins, next);
      log.push_back("round " + number(t) + " matches " + number(next.size()));
      if (next == m) {
        log.push_back("fixed");
        break;
      }
      if (is_contained(seen, next)) {
        log.push_back("cycle");
        break;
      }
      seen.push_back(m);
      m = next;
    }
    return m;
  }
};
vector<BB *> layout(Side &x, Side &y, const Map &m) {
  auto order = y.blocks;
  std::map<BB *, int> rank;
  int cur = -1;
  for (auto *b : order) {
    if (auto *v = lookup(m, b))
      cur = x.id.at(v);
    rank[b] = cur;
  }
  std::stable_sort(order.begin(), order.end(),
                   [&](BB *a, BB *b) { return rank[a] < rank[b]; });
  return order;
}
