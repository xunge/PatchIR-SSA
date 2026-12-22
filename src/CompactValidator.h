namespace compact {
void validateView(const Source &s, const View &v) {
  if (!s.s.f) {
    check(v.lines.empty(), "missing compact side");
    return;
  }
  check(v.index.at(s.s.f).size() == 2, "compact function boundaries");
  for (auto *b : s.order)
    check(v.index.at(b).size() == 1, "compact label");
  for (auto *i : s.s.ins) {
    if (v.index.count(i))
      continue;
    if (s.fold.count(i)) {
      auto *u = foldUser(i);
      check(u && v.index.count(u) &&
                (i->getNextNode() == u || !s.changes.count(i)),
            "invalid folded address");
      continue;
    }
    auto *c = dyn_cast<CallInst>(i);
    check(c && !s.changes.count(i) &&
              (c->getIntrinsicID() == Intrinsic::lifetime_start ||
               c->getIntrinsicID() == Intrinsic::lifetime_end),
          "missing compact instruction");
  }
}

void publish(string path, const Lines &a, const Lines &b, const Diff &d) {
  validateDiff(a, b, d);
  save(path + "patchir_before", join(a));
  save(path + "patchir_after", join(b));
  save(path + "patchir_diff", join(d.lines));
}

// Use compact line numbers for reversible selection from the compact view.
json::Object views(string path, Side &x, Side &y, const Map &m,
                   const Diff &full) {
  Source left(x, x.blocks, full, '-'), right(y, layout(x, y, m), full, '+');
  pairDisplay(left, right, m);
  std::set<string> common;
  json::Array attrs;
  if (x.f && y.f)
    for (auto attr : x.f->getAttributes().getFnAttrs()) {
      if (!attr.isStringAttribute())
        continue;
      auto key = attr.getKindAsString();
      if (key != "target-cpu" && key != "target-features" &&
          key != "tune-cpu" && key != "no-trapping-math" &&
          key != "min-legal-vector-width" &&
          key != "stack-protector-buffer-size" && key != "frame-pointer")
        continue;
      auto other = y.f->getFnAttribute(key);
      if (other.isValid() && attr.getAsString() == other.getAsString()) {
        common.insert(attr.getAsString());
        attrs.push_back(attr.getAsString());
      }
    }
  NamesForPair names(x, y);
  names.apply(x);
  names.apply(y);
  auto a = Renderer{left, common, {}}.run(),
       b = Renderer{right, common, {}}.run();
  validateView(left, a);
  validateView(right, b);
  Diff d(a.lines, b.lines);
  validateDiff(a.lines, b.lines, d);
  check(!full.cost() || d.cost(), "compact suppressed all changes");
  json::Object meta{{"aliases", std::move(names.names)},
                    {"profile", std::move(attrs)},
                    {"folded_pairs", left.fold.size()},
                    {"compact_changes", d.cost()}};
  if (outputFormat != "focused")
    publish(path + "compact.", a.lines, b.lines, d);
  if (outputFormat != "compact") {
    auto keep = slice(left, right, a, b, d);
    Lines before, after;
    Diff focused({}, {});
    json::Array ranges;
    for (size_t i = 0; i < d.lines.size();) {
      if (!keep.count(i)) {
        check(d.lines[i][0] == ' ', "focused omitted change");
        ++i;
        continue;
      }
      size_t start = i;
      while (i < d.lines.size() && keep.count(i)) {
        auto &l = d.lines[i++];
        focused.lines.push_back(l);
        if (l[0] != '+')
          before.push_back(l.substr(1));
        if (l[0] != '-')
          after.push_back(l.substr(1));
        focused.add += l[0] == '+';
        focused.del += l[0] == '-';
      }
      ranges.push_back(json::Array{start, i - start});
    }
    check(focused.cost() == d.cost(), "focused changed projection");
    publish(path + "focused.", before, after, focused);
    meta["focused_ranges"] = std::move(ranges);
  }
  return meta;
}
} // namespace compact

namespace compact {
// Keep every original field. Only instruction indices are integers; block
// and argument indices keep their prefixes. A run is [old,new,length].
string packMapping(const json::Object &mapping, json::Object meta) {
  std::map<string, int> ids;
  json::Array dictionary, runs, names, kinds, oldKinds, blocks;
  auto intern = [&](StringRef value) {
    auto [it, inserted] = ids.emplace(value.str(), ids.size());
    if (inserted)
      dictionary.push_back(value.str());
    return it->second;
  };
  auto index = [](StringRef v) -> json::Value {
    if (v.empty())
      return nullptr;
    int n;
    if (v.consume_front("i") && !v.getAsInteger(10, n))
      return n;
    return v.str();
  };
  for (auto &item : *mapping.getArray("pairs")) {
    auto &r = *item.getAsObject();
    auto a = index(*r.getString("before")), b = index(*r.getString("after"));
    names.push_back(r.getString("name")->str());
    kinds.push_back(intern(*r.getString("kind")));
    oldKinds.push_back(intern(*r.getString("before_opcode")));
    blocks.push_back(intern(*r.getString("after_block")));
    if (!runs.empty() && a.getAsInteger() && b.getAsInteger()) {
      auto &last = *runs.back().getAsArray();
      auto n = *last[2].getAsInteger();
      if (last[0].getAsInteger() && last[1].getAsInteger() &&
          *last[0].getAsInteger() + n == *a.getAsInteger() &&
          *last[1].getAsInteger() + n == *b.getAsInteger()) {
        last[2] = n + 1;
        continue;
      }
    }
    runs.push_back(json::Array{std::move(a), std::move(b), 1});
  }
  json::Object packed{{"version", 1},
                      {"view", std::move(meta)},
                      {"dictionary", std::move(dictionary)},
                      {"runs", std::move(runs)},
                      {"name", std::move(names)},
                      {"kind", std::move(kinds)},
                      {"before_opcode", std::move(oldKinds)},
                      {"after_block", std::move(blocks)}};
  for (auto &entry : mapping)
    if (entry.first != "pairs")
      packed[entry.first] = entry.second;
  string result;
  raw_string_ostream os(result);
  os << json::Value(std::move(packed)) << "\n";
  return result;
}
} // namespace compact
