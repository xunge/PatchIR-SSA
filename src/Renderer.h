using Lines = vector<string>;
using Map = std::map<Value *, Value *>; // after -> before
using Names = std::map<Value *, string>;
using BB = BasicBlock;
using Inst = Instruction;
template <class T> string printIR(T &v) {
  string s;
  raw_string_ostream o(s);
  v.print(o);
  return s;
}
string operand(Value *v) {
  string s;
  raw_string_ostream o(s);
  v->printAsOperand(o, true);
  return s;
}
void save(string path, StringRef data) {
  std::ofstream f(path);
  f << data.str();
  f.close();
  check(bool(f), "write " + path);
}
string join(const Lines &v) {
  string s;
  for (auto &l : v)
    s += l + "\n";
  return s;
}
string number(int i) { return std::to_string(i); }
string address(Inst &i) {
  auto *g = dyn_cast<GetElementPtrInst>(&i);
  if (!g || !g->hasAllConstantIndices() || !g->getType()->isPointerTy())
    return "";
  APInt off(g->getModule()->getDataLayout().getIndexSizeInBits(
                g->getPointerAddressSpace()),
            0);
  if (!g->accumulateConstantOffset(g->getModule()->getDataLayout(), off))
    return "";
  SmallString<32> s;
  off.toString(s, 10, true);
  return string(g->isInBounds() ? "addr.inbounds(" : "addr(") +
         operand(g->getPointerOperand()) + ", " + s.str().str() + ")";
}
// Attribute group numbers depend on the printer's slot tracker.
string expandAttributes(string s, AttributeSet attrs) {
  if (!attrs.hasAttributes())
    return s;
  // Ignore literal " #123" in quoted names, inline asm and operand bundles.
  bool quoted = false;
  for (size_t k = 0; k + 2 < s.size(); ++k) {
    if (s[k] == '"')
      quoted = !quoted;
    if (!quoted && s[k] == ' ' && s[k + 1] == '#' && isDigit(s[k + 2])) {
      s.replace(k + 1, s.find_first_not_of("0123456789", k + 2) - k - 1,
                attrs.getAsString());
      break;
    }
  }
  return s;
}
// Expand scalar metadata so that module-specific slot IDs never determine
// equality.
string stableInstruction(Inst &i) {
  string s = printIR(i);
  if (auto *c = dyn_cast<CallBase>(&i))
    s = expandAttributes(std::move(s), c->getAttributes().getFnAttrs());
  if (!i.hasMetadata())
    return s;
  SmallVector<std::pair<unsigned, MDNode *>> md;
  i.getAllMetadata(md);
  SmallVector<StringRef> names;
  i.getContext().getMDKindNames(names);
  for (auto &[kind, node] : md) {
    string marker = ", !" + names[kind].str() + " !";
    size_t pos = s.rfind(marker);
    check(pos != string::npos, "metadata slot");
    pos += marker.size();
    string values = "{";
    for (auto &op : node->operands()) {
      if (values.size() > 1)
        values += ", ";
      values += operand(cast<ConstantAsMetadata>(op.get())->getValue());
    }
    s.replace(pos, s.find_first_not_of("0123456789", pos) - pos, values + "}");
  }
  return s;
}
#include "PathNormalizer.h"
struct Side {
  PathNormalizer paths;
  Function *f;
  vector<BB *> blocks;
  vector<Inst *> ins;
  Names base;
  std::map<Value *, int> id;
  Lines globals;
  std::map<string, GlobalVariable *> constants;
  int phis = 0;
  explicit Side(Function *func) : f(func) {
    if (!f)
      return;
    for (auto &a : f->args())
      base[&a] = "a" + number(a.getArgNo());

    for (auto &b : *f) {
      int k = blocks.size(), j = 0;
      id[&b] = k;
      blocks.push_back(&b);
      base[&b] = "r" + number(k);
      for (auto &i : b) {
        id[&i] = ins.size();
        ins.push_back(&i);
        phis += isa<PHINode>(i);
        if (!i.getType()->isVoidTy())
          base[&i] = "v" + number(k) + "_" + number(j++);
        SmallVector<Value *> work;
        for (auto &u : i.operands())
          work.push_back(u.get());
        while (!work.empty()) {
          auto *v = work.pop_back_val();
          if (auto *c = dyn_cast<ConstantExpr>(v))
            for (auto &u : c->operands())
              work.push_back(u.get());
          if (auto *g = dyn_cast<GlobalVariable>(v))
            if (g->isConstant() && g->hasInitializer() &&
                isa<ConstantDataSequential>(g->getInitializer()))
              constants.emplace(g->getName().str(), g);
        }
      }
    }
  }
  void refreshGlobals() {
    globals.clear();
    for (auto &[name, g] : constants)
      globals.push_back(paths.render(g));
    std::sort(globals.begin(), globals.end());
  }
  // Candidates only rename local values. Clear the changed names in a
  // separate pass so swaps cannot trigger LLVM's automatic suffixes.
  void assign(const Map &m, Side *old) {
    vector<std::pair<Value *, string>> changed;
    for (auto &[v, s] : base) {
      auto it = m.find(v);
      auto name =
          old ? (it == m.end() ? "new_" + s : old->base.at(it->second)) : s;
      if (v->getName() != name) {
        v->setName("");
        changed.emplace_back(v, std::move(name));
      }
    }
    for (auto &[v, name] : changed) {
      v->setName(name);
      check(v->getName() == name, "duplicate name");
    }
  }
  struct Printed {
    string names;
    Lines lines;
  };
  std::map<Inst *, Printed> printed;
  string header, arguments;
  bool cacheable = true;
  Lines render(const vector<BB *> &order, bool reuse = false) {
    if (!f)
      return {};
    Lines out = globals;
    // Address-taken labels can occur inside arbitrary constant expressions.
    if (header.empty())
      cacheable =
          llvm::none_of(blocks, [](BB *b) { return b->hasAddressTaken(); });
    reuse &= cacheable;
    string args;
    for (auto &a : f->args()) {
      args += a.getName();
      args += '\0';
    }
    if (!reuse || header.empty() || args != arguments) {
      auto text = printIR(*f);
      string head =
          StringRef(text).substr(text.find("define ")).split('\n').first.str();
      header = expandAttributes(head, f->getAttributes().getFnAttrs());
      arguments = std::move(args);
    }
    out.push_back(header);
    for (auto *b : order) {
      out.push_back(b->getName().str() + ":");
      size_t first = out.size();
      for (auto &i : *b) {
        // PHI predecessor labels are not ordinary LLVM operands.
        Printed *entry = nullptr;
        if (reuse && !llvm::any_of(i.operands(), [](Value *v) {
              return isa<MetadataAsValue>(v);
            })) {
          entry = &printed[&i];
          string key;
          auto add = [&](Value *v) {
            key += v->getName();
            key += '\0';
          };
          add(&i);
          for (auto &u : i.operands())
            add(u.get());
          if (auto *p = dyn_cast<PHINode>(&i))
            for (auto *pred : p->blocks())
              add(pred);
          if (entry->names == key) {
            out.insert(out.end(), entry->lines.begin(), entry->lines.end());
            continue;
          }
          entry->names = std::move(key);
        }
        size_t start = out.size();
        string s = stableInstruction(i);
        if (auto *p = dyn_cast<PHINode>(&i)) {
          Lines pairs;
          for (unsigned j = 0; j < p->getNumIncomingValues(); j++) {
            string t;
            raw_string_ostream os(t);
            p->getIncomingValue(j)->printAsOperand(os, false);
            pairs.push_back("[ " + t + ", %" +
                            p->getIncomingBlock(j)->getName().str() + " ]");
          }
          std::sort(pairs.begin(), pairs.end(), [](auto &a, auto &b) {
            return a.substr(a.rfind('%')) < b.substr(b.rfind('%'));
          });
          s.resize(s.find(" [ "));
          for (unsigned j = 0; j < pairs.size(); j++)
            s += (j ? ", " : " ") + pairs[j];
        }
        auto a = address(i);
        if (!a.empty())
          s = "  %" + i.getName().str() + " = " + a;
        while (true) {
          auto pos = s.find('\n');
          out.push_back(s.substr(0, pos));
          if (pos == string::npos)
            break;
          s.erase(0, pos + 1);
        }
        if (entry)
          entry->lines.assign(out.begin() + start, out.end());
      }
      // PHIs execute simultaneously. Never sort ordinary instructions.
      std::sort(out.begin() + first,
                out.begin() + first +
                    std::distance(b->phis().begin(), b->phis().end()));
    }
    out.push_back("}");
    return out;
  }
};
// Rename in the cloned modules so constant expressions and PHIs also see
// the aliases. Restore original names before processing the next function.
struct ConstantAliases {
  vector<std::pair<GlobalVariable *, string>> saved;
  json::Array rows;
  ConstantAliases(Side &x, Side &y) {
    auto group = [](Side &s) {
      std::map<string, vector<GlobalVariable *>> groups;
      for (auto &[name, g] : s.constants)
        if (g->hasPrivateLinkage() && g->hasGlobalUnnamedAddr() &&
            g->hasName() && !g->hasSection() && !g->hasComdat() &&
            !g->isThreadLocal() && !g->hasMetadata()) {
          auto text = s.paths.render(g);
          string symbol;
          raw_string_ostream os(symbol);
          g->printAsOperand(os, false);
          groups[text.substr(symbol.size())].push_back(g);
        }
      return groups;
    };
    auto left = group(x), right = group(y);
    int serial = 0;
    for (auto &[key, values] : left) {
      if (values.size() != 1 || right[key].size() != 1)
        continue;
      auto *a = values.front(), *b = right[key].front();
      if (a->getName() == b->getName())
        continue;
      string alias;
      do {
        alias = "patchir.const." + number(serial++);
      } while (a->getParent()->getNamedValue(alias) ||
               b->getParent()->getNamedValue(alias));
      rows.push_back(json::Object{{"name", alias},
                                  {"before", a->getName().str()},
                                  {"after", b->getName().str()}});
      for (auto *g : {a, b}) {
        saved.emplace_back(g, g->getName().str());
        g->setName(alias);
      }
    }
    x.refreshGlobals();
    y.refreshGlobals();
  }
  ~ConstantAliases() {
    for (auto &[g, name] : saved)
      g->setName(name);
  }
};
struct Diff {
  int add = 0, del = 0;
  Lines lines;
  int cost() const { return add + del; }
  Diff(const Lines &a, const Lines &b) {
    // Hunt-Szymanski: LIS of matching column indices.
    std::map<string, vector<int>> pos;
    for (int j = int(b.size()) - 1; j >= 0; j--)
      pos[b[j]].push_back(j);
    struct Node {
      int i, j, prev;
    };
    vector<Node> nodes;
    vector<int> tail, last;
    for (int i = 0; i < int(a.size()); i++)
      for (int j : pos[a[i]]) {
        int k = std::lower_bound(tail.begin(), tail.end(), j) - tail.begin();
        if (k == int(tail.size())) {
          tail.push_back(j);
          last.push_back(-1);
        }
        nodes.push_back({i, j, k ? last[k - 1] : -1});
        tail[k] = j;
        last[k] = nodes.size() - 1;
      }
    vector<Node> path = {{int(a.size()), int(b.size()), -1}};
    for (int l = last.empty() ? -1 : last.back(); l != -1; l = nodes[l].prev)
      path.push_back(nodes[l]);
    int i = 0, j = 0;
    for (auto n : llvm::reverse(path)) {
      while (i < n.i) {
        lines.push_back("-" + a[i++]);
        del++;
      }
      while (j < n.j) {
        lines.push_back("+" + b[j++]);
        add++;
      }
      if (i < int(a.size())) {
        lines.push_back(" " + a[i++]);
        j++;
      }
    }
  }
};
