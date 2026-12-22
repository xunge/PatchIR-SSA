// Read-only display views of a pair whose full round trip already passed.
// LLVM prints all operands, including quoted names, using scoped aliases.
namespace compact {
struct NamesForPair {
  std::map<string, string> locals, strings;
  vector<std::pair<Value *, string>> saved;
  json::Object names;
  NamesForPair(Side &x, Side &y) {
    int next = 0, added = 0, global = 0;
    std::set<string> protectedNames;
    for (auto *s : {&x, &y}) {
      for (auto *i : s->ins) {
        if (!i->hasName())
          continue;
        auto name = i->getName().str();
        if (!locals.count(name))
          locals[name] = i->getName().starts_with("new_")
                             ? "n" + number(added++)
                             : "t" + number(next++);
      }
      for (auto *b : s->blocks)
        if (b->getName().starts_with("new_r"))
          locals[b->getName().str()] = "b" + number(s->id.at(b));
      for (auto &[key, g] : s->constants) {
        auto *data = dyn_cast<ConstantDataArray>(g->getInitializer());
        if (!data || !data->isString() || !g->hasPrivateLinkage() ||
            !g->hasGlobalUnnamedAddr() || g->getAddressSpace() != 0 ||
            g->hasSection() || g->hasComdat() || g->hasMetadata() ||
            g->isThreadLocal() || g->getAlign() != Align(1) || !g->hasName()) {
          protectedNames.insert(g->getName().str());
          continue;
        }
        string name = g->getName().str();
        if (!strings.count(name)) {
          string id;
          do {
            id = "s" + number(global++);
          } while ((x.f && x.f->getParent()->getNamedValue(id)) ||
                   (y.f && y.f->getParent()->getNamedValue(id)));
          strings[name] = id;
        }
      }
    }
    for (auto &name : protectedNames)
      strings.erase(name);
    for (auto &[key, id] : locals)
      names[id] = key;
    for (auto &[key, id] : strings)
      names["@" + id] = "@" + key;
  }
  void apply(Side &s) {
    auto rename = [&](Value *v, const auto &table) {
      auto it = table.find(v->getName().str());
      if (it == table.end())
        return;
      saved.emplace_back(v, it->first);
      v->setName(it->second);
      check(v->getName() == it->second, "compact alias collision");
    };
    for (auto &[v, name] : s.base)
      rename(v, locals);
    for (auto &[key, g] : s.constants)
      rename(g, strings);
  }
  ~NamesForPair() {
    for (auto &[v, n] : saved)
      v->setName(n);
  }
};

string ref(Value *v) {
  string text;
  raw_string_ostream os(text);
  v->printAsOperand(os, false);
  return text;
}
string type(Type *t) {
  string text;
  raw_string_ostream os(text);
  t->print(os, false, true);
  return text;
}

// Only omit whole attribute tokens outside quoted names or string literals.
string trimAttributes(StringRef text) {
  static const std::set<string> hidden = {"noundef",    "nonnull",
                                          "nocapture",  "nounwind",
                                          "willreturn", "nofree",
                                          "nosync",     "readonly",
                                          "writeonly",  "local_unnamed_addr",
                                          "uwtable",    "noinline",
                                          "optnone",    "mustprogress",
                                          "norecurse",  "nocallback"};
  string out;
  bool quoted = false;
  for (size_t i = 0; i < text.size();) {
    if (text[i] == '"')
      quoted = !quoted;
    if (!quoted && text[i] == ' ') {
      auto end = text.find(' ', i + 1);
      if (end != StringRef::npos &&
          hidden.count(text.slice(i + 1, end).str())) {
        i = end;
        continue;
      }
      if (end == StringRef::npos && hidden.count(text.drop_front(i + 1).str()))
        break;
    }
    out += text[i++];
  }
  return out;
}

struct View {
  Lines lines;
  vector<Value *> owners;
  std::map<Value *, vector<unsigned>> index;
  void add(Value *owner, string line) {
    check(!line.empty(), "empty compact line");
    index[owner].push_back(lines.size());
    owners.push_back(owner);
    lines.push_back(std::move(line));
  }
};

// Record the verified display order before changing local names.
struct Source {
  Side &s;
  vector<BB *> order;
  vector<Value *> owners;
  std::set<Value *> changes;
  std::map<BB *, vector<Inst *>> instructions;
  vector<GlobalVariable *> globals;
  std::set<Inst *> fold, multiline;
  Source(Side &side, vector<BB *> layout, const Diff &diff, char sign)
      : s(side), order(std::move(layout)) {
    if (!s.f)
      return;
    for (auto &[key, g] : s.constants)
      globals.push_back(g);
    std::sort(globals.begin(), globals.end(), [&](auto *a, auto *b) {
      return s.paths.render(a) < s.paths.render(b);
    });
    for (auto *g : globals)
      owners.push_back(g);
    owners.push_back(s.f);
    for (auto *b : order) {
      owners.push_back(b);
      auto &list = instructions[b];
      for (auto &i : *b)
        list.push_back(&i);
      std::sort(list.begin(),
                list.begin() +
                    std::distance(b->phis().begin(), b->phis().end()),
                [](auto *a, auto *b) { return a->getName() < b->getName(); });
      for (auto *i : list) {
        auto text = stableInstruction(*i);
        owners.insert(owners.end(),
                      1 + std::count(text.begin(), text.end(), '\n'), i);
      }
    }
    owners.push_back(s.f);
    size_t k = 0;
    for (auto &line : diff.lines)
      if (line.front() == ' ' || line.front() == sign) {
        check(k < owners.size(), "full view owner count");
        if (line.front() == sign)
          changes.insert(owners[k]);
        ++k;
      }
    check(k == owners.size(), "incomplete full view");
  }
};

Inst *foldUser(Inst *i) {
  auto *g = dyn_cast<GetElementPtrInst>(i);
  if (!g || !g->hasOneUse() || g->getPointerAddressSpace() != 0 ||
      address(*g).empty() || g->hasMetadata())
    return nullptr;
  auto *u = dyn_cast<Inst>(*g->user_begin());
  if (!u || u->getParent() != g->getParent() || u->hasMetadata())
    return nullptr;
  if (auto *l = dyn_cast<LoadInst>(u))
    return l->isSimple() ? u : nullptr;
  if (auto *st = dyn_cast<StoreInst>(u))
    return st->isSimple() && st->getPointerOperand() == g ? u : nullptr;
  return nullptr;
}
void pairDisplay(Source &x, Source &y, const Map &m) {
  for (auto *b : y.s.ins) {
    auto *a = dyn_cast_or_null<Inst>(lookup(m, b));
    if (!a)
      continue;
    if (auto *p = dyn_cast<PHINode>(a)) {
      auto *q = dyn_cast<PHINode>(b);
      if (q && (std::set<BB *>(p->block_begin(), p->block_end()).size() > 5 ||
                std::set<BB *>(q->block_begin(), q->block_end()).size() > 5)) {
        x.multiline.insert(a);
        y.multiline.insert(b);
      }
    }
    auto *u = foldUser(a), *v = foldUser(b);
    if (!u || !v || lookup(m, v) != u || u->getOpcode() != v->getOpcode())
      continue;
    // Do not mask a move past another instruction or a change of use site.
    if ((a->getNextNode() != u || b->getNextNode() != v) &&
        (x.changes.count(a) || y.changes.count(b)))
      continue;
    x.fold.insert(a);
    y.fold.insert(b);
  }
}

string addr(GetElementPtrInst &g) {
  auto text = address(g);
  auto pos = text.rfind(", ");
  auto offset = text.substr(pos + 2, text.size() - pos - 3);
  return string(g.isInBounds() ? "ib " : "") + ref(g.getPointerOperand()) +
         (offset[0] == '-' ? "" : "+") + offset;
}
string pointer(Value *v, Source &s) {
  if (auto *i = dyn_cast<Inst>(v); i && s.fold.count(i))
    return addr(*cast<GetElementPtrInst>(i));
  return ref(v);
}

// For an unchanged direct call, an SSA argument already carries its type.
// Match a complete argument, never fragments of names or quoted strings.
string shortCall(CallInst &c, string text) {
  text = trimAttributes(text);
  auto *fn = c.getCalledFunction();
  if (!fn || fn->isIntrinsic() || c.getFunctionType()->isVarArg() ||
      c.hasOperandBundles() || text.find('"') != string::npos)
    return text;
  for (auto &u : c.args()) {
    auto *v = u.get();
    if (!isa<Inst, Argument>(v) || !v->hasName() ||
        !(v->getType()->isIntegerTy() ||
          (v->getType()->isPointerTy() &&
           !v->getType()->getPointerAddressSpace())))
      continue;
    auto arg = operand(v);
    size_t pos = 0;
    while ((pos = text.find(arg, pos)) != string::npos) {
      auto end = pos + arg.size();
      if (pos && end < text.size() &&
          (text[pos - 1] == '(' ||
           (pos >= 2 && text.substr(pos - 2, 2) == ", ")) &&
          (text[end] == ',' || text[end] == ')'))
        text.replace(pos, arg.size(), ref(v));
      ++pos;
    }
  }
  return text;
}
struct Renderer {
  Source &src;
  const std::set<string> &profile;
  View out;
  void phi(PHINode *p, string lhs) {
    vector<std::pair<string, string>> pairs;
    for (unsigned j = 0; j < p->getNumIncomingValues(); ++j)
      pairs.emplace_back(p->getIncomingBlock(j)->getName().str(),
                         ref(p->getIncomingValue(j)));
    std::sort(pairs.begin(), pairs.end());
    Lines parts;
    for (size_t j = 0; j < pairs.size();) {
      size_t end = j + 1;
      while (end < pairs.size() && pairs[end] == pairs[j])
        ++end;
      auto item = pairs[j].first + ":" + pairs[j].second;
      if (end - j > 1)
        item += "*" + number(end - j);
      parts.push_back(item);
      j = end;
    }
    auto head = lhs + "phi." + type(p->getType());
    if (parts.size() > 5 || src.multiline.count(p)) {
      out.add(p, head + " {");
      for (auto &part : parts)
        out.add(p, "  " + part);
      out.add(p, " }");
    } else
      out.add(p, head + "(" + llvm::join(parts, ",") + ")");
  }
  void instruction(Inst *i) {
    if (src.fold.count(i))
      return;
    bool changed = src.changes.count(i);
    string lhs = i->hasName() ? ref(i) + "=" : "";
    auto emit = [&](string text) { out.add(i, " " + lhs + text); };
    auto fallback = [&]() {
      auto text = stableInstruction(*i);
      if (!changed && isa<CallInst>(i))
        text = shortCall(*cast<CallInst>(i), std::move(text));
      SmallVector<StringRef> parts;
      StringRef(text).split(parts, '\n');
      for (auto part : parts)
        out.add(i, " " + part.trim().str());
    };
    if (i->hasMetadata())
      return fallback();
    if (auto *p = dyn_cast<PHINode>(i)) {
      if (isa<FPMathOperator>(p) && p->getFastMathFlags().any())
        return fallback();
      return phi(p, " " + lhs);
    }
    if (auto *c = dyn_cast<CallInst>(i)) {
      if (c->getIntrinsicID() == Intrinsic::lifetime_start ||
          c->getIntrinsicID() == Intrinsic::lifetime_end) {
        if (!changed)
          return;
        // Shorten only the intrinsic name. Keep changed sizes and attributes.
        auto text = stableInstruction(*i);
        string marker = "call void @llvm.lifetime.";
        if (StringRef(text).trim().starts_with(marker)) {
          auto call = text.find(marker);
          text.replace(call, marker.size(), "lifetime.");
          out.add(i, " " + StringRef(text).trim().str());
          return;
        }
      }
      return fallback();
    }
    if (auto *b = dyn_cast<BranchInst>(i)) {
      auto dest = [&](unsigned k) {
        return b->getSuccessor(k)->getName().str();
      };
      emit(b->isConditional()
               ? "br " + ref(b->getCondition()) + "," + dest(0) + "," + dest(1)
               : "jmp " + dest(0));
      return;
    }
    if (auto *sw = dyn_cast<SwitchInst>(i)) {
      emit("switch." + type(sw->getCondition()->getType()) + " " +
           ref(sw->getCondition()) +
           ",default:" + sw->getDefaultDest()->getName().str() + " [");
      for (auto c : sw->cases())
        out.add(i, "  " + ref(c.getCaseValue()) + ":" +
                       c.getCaseSuccessor()->getName().str());
      out.add(i, " ]");
      return;
    }
    if (auto *g = dyn_cast<GetElementPtrInst>(i)) {
      if (g->getPointerAddressSpace() != 0 || !g->getType()->isPointerTy())
        return fallback();
      if (!address(*g).empty()) {
        emit("addr " + addr(*g));
        return;
      }
      auto text = string(g->isInBounds() ? "gep.ib." : "gep.") +
                  type(g->getSourceElementType()) + " " +
                  ref(g->getPointerOperand());
      for (auto &u : g->indices())
        text += "," + operand(u.get());
      emit(text);
      return;
    }
    auto align = [&](Type *t, Align a) {
      return !changed && src.s.f->getParent()->getDataLayout().getABITypeAlign(
                             t) == a
                 ? string()
                 : " align " + number(a.value());
    };
    if (auto *l = dyn_cast<LoadInst>(i);
        l && l->isSimple() && !l->getPointerAddressSpace()) {
      emit("load." + type(l->getType()) + " [" +
           pointer(l->getPointerOperand(), src) + "]" +
           align(l->getType(), l->getAlign()));
      return;
    }
    if (auto *st = dyn_cast<StoreInst>(i);
        st && st->isSimple() && !st->getPointerAddressSpace()) {
      auto *v = st->getValueOperand();
      emit("store." + type(v->getType()) + " [" +
           pointer(st->getPointerOperand(), src) + "]," + ref(v) +
           align(v->getType(), st->getAlign()));
      return;
    }
    if (auto *c = dyn_cast<ICmpInst>(i)) {
      emit(c->getPredicateName(c->getPredicate()).str() + "." +
           type(c->getOperand(0)->getType()) + " " + ref(c->getOperand(0)) +
           "," + ref(c->getOperand(1)));
      return;
    }
    if ((isa<SExtInst, ZExtInst, TruncInst>(i)) &&
        !i->hasPoisonGeneratingFlags()) {
      auto *v = i->getOperand(0);
      emit(string(i->getOpcodeName()) + "." + type(v->getType()) + "." +
           type(i->getType()) + " " + ref(v));
      return;
    }
    if (auto *bin = dyn_cast<BinaryOperator>(i);
        bin && bin->getType()->isIntOrIntVectorTy() &&
        !bin->hasPoisonGeneratingFlags()) {
      emit(string(i->getOpcodeName()) + "." + type(i->getType()) + " " +
           ref(i->getOperand(0)) + "," + ref(i->getOperand(1)));
      return;
    }
    fallback();
  }
  View run() {
    if (!src.s.f)
      return {};
    auto *f = src.s.f;
    for (auto *g : src.globals) {
      auto text = src.s.paths.render(g);
      auto prefix = ref(g) + " = private unnamed_addr constant ";
      auto k = text.find(" c\"");
      if (text.find(prefix) == 0 && k != string::npos &&
          StringRef(text).ends_with(", align 1"))
        text = ref(g) + "=str " + text.substr(k + 2, text.size() - k - 11);
      out.add(g, text);
    }
    auto h = src.s.header;
    for (auto &part : profile) {
      auto pos = h.rfind(" " + part);
      if (pos != string::npos)
        h.erase(pos, 1 + part.size());
    }
    if (!src.changes.count(f))
      h = trimAttributes(h);
    out.add(f, h);
    for (auto *b : src.order) {
      out.add(b, b->getName().str() + ":");
      for (auto *i : src.instructions.at(b))
        instruction(i);
    }
    out.add(f, "}");
    return std::move(out);
  }
};
} // namespace compact
