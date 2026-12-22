#include "Matcher.h"
#include "Validator.h"

#include "Optimizer.h"

#include "CompactRenderer.h"

#include "ContextSlicer.h"

#include "CompactValidator.h"

string jsonText(json::Object o) {
  string s;
  raw_string_ostream os(s);
  os << formatv("{0:2}", json::Value(std::move(o))) << "\n";
  return s;
}
string safe(StringRef n) {
  string s;
  for (unsigned char c : n)
    if (isalnum(c) || c == '.' || c == '_' || c == '-')
      s += c;
    else
      s += "%" + utohexstr(c, false, 2);
  return s;
}
json::Array describe(Graph &g) {
  json::Array out;
  for (auto *b : g.s.blocks) {
    json::Array succ, pred, back, carried, induction;
    if (g.back.count(b))
      for (auto *t : g.back.at(b))
        back.push_back(t->getName());
    for (auto &p : b->phis()) {
      if (g.carried[&p])
        carried.push_back(p.getName());
      if (g.carried[&p] == 2)
        induction.push_back(p.getName());
    }
    for (auto *p : successors(b))
      succ.push_back(p->getName());
    for (auto *p : predecessors(b))
      pred.push_back(p->getName());
    auto name = [](BB *p) { return p ? p->getName().str() : ""; };
    out.push_back(json::Object{{"label", b->getName()},
                               {"successors", std::move(succ)},
                               {"predecessors", std::move(pred)},
                               {"idom", name(g.dom[b])},
                               {"post_idom", name(g.post[b])},
                               {"loop", name(g.header[b])},
                               {"depth", g.depth[b]},
                               {"back_edges", std::move(back)},
                               {"carried", std::move(carried)},
                               {"induction", std::move(induction)},
                               {"roles", g.role[b]},
                               {"scc_size", g.scc[b]}});
  }
  return out;
}
void process(Function *a, Function *b) {
  using Clock = std::chrono::steady_clock;
  auto start = Clock::now();
  Side x(a), y(b);
  x.paths.collect(a, sourceBefore.getValue(), x.constants);
  y.paths.collect(b, sourceAfter.getValue(), y.constants);
  ConstantAliases aliases(x, y);
  json::Array normalized;
  x.paths.record(normalized, "before", x.constants);
  y.paths.record(normalized, "after", y.constants);
  auto pathCount = normalized.size();
  Matcher match(x, y);
  Map m = match.run();
  string path = dir.getValue() + "/" + safe((a ? a : b)->getName()) + ".";
  x.assign({}, nullptr);
  y.assign({}, nullptr);
  auto ca = a ? canonical(*a) : Lines{}, cb = b ? canonical(*b) : Lines{};
  Optimizer opt(match, m, path);
  int initial = Diff(opt.l, opt.render(m)).cost();
  auto search = Clock::now();
  if (level > 0)
    opt.run();
  auto elapsed = [](auto t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
  };
  double ms = elapsed(search);
  m = opt.best;
  auto l = opt.l, r = opt.render(m);
  check(r == y.render(layout(x, y, m)), "stale candidate text");
  Diff d(l, r);
  validateDiff(l, r, d);
  if (verify) {
    validateText(x, l, ca);
    validateText(y, r, cb);
  }
  if (iterations)
    save(path + "iterations", join(match.log));
  bool full = outputFormat == "full" || outputFormat == "all";
  if (full)
    compact::publish(path, l, r, d);
  int nb = 0, ni = 0, np = 0;
  json::Array rows;
  auto dump = [&](Side &s, const Map &map, bool old) {
    auto row = [&](Value *v, string key) {
      auto *other = lookup(map, v);
      if (!old && other) {
        nb += isa<BB>(v);
        ni += isa<Inst>(v);
        np += isa<PHINode>(v);
      }
      if (old && other)
        return;
      auto index = [](Side &t, Value *p) -> string {
        if (!p)
          return "";
        if (isa<Inst>(p))
          return "i" + number(t.id.at(p));
        return t.base.at(p);
      };
      rows.push_back(json::Object{
          {"before", old ? index(s, v) : index(x, other)},
          {"after", old ? "" : index(s, v)},
          {"name", v->getName().str()},
          {"kind", key},
          {"before_opcode", !old && isa_and_nonnull<Inst>(other)
                                ? cast<Inst>(other)->getOpcodeName()
                            : old ? key
                                  : ""},
          {"after_block", !old && isa<Inst>(v)
                              ? cast<Inst>(v)->getParent()->getName().str()
                              : ""}});
    };
    if (s.f)
      for (auto &arg : s.f->args())
        row(&arg, "arg");
    for (auto *bb : s.blocks) {
      row(bb, "block");
      for (auto &i : *bb)
        row(&i, i.getOpcodeName());
    }
  };
  Map inv;
  for (auto &kv : m)
    inv[kv.second] = kv.first;
  dump(y, m, false);
  dump(x, inv, true);
  json::Array review;
  for (auto *q : unsupportedPairs(y, m))
    review.push_back("i" + number(y.id.at(q)));
  json::Object report{{"pairs", std::move(rows)},
                      {"constants", std::move(aliases.rows)},
                      {"review_after", std::move(review)},
                      {"layout_shifts", layoutShifts(y, m)},
                      {"moved_regions", movedRegions(x, y, m)}};
  if (pathCount)
    report["path_normalizations"] = std::move(normalized);
  if (outputFormat != "full") {
    auto meta = compact::views(path, x, y, m, d);
    save(path + "compact.mapping.json",
         compact::packMapping(report, std::move(meta)));
  }
  if (full)
    save(path + "mapping.json", jsonText(std::move(report)));
  if (::cfg)
    save(path + "cfg.json",
         jsonText(json::Object{{"before", describe(match.g)},
                               {"after", describe(match.h)}}));
  struct rusage ru {};
  getrusage(RUSAGE_SELF, &ru);
  save(path + "stats.json",
       jsonText(json::Object{
           {"added", d.add},
           {"deleted", d.del},
           {"total", d.cost()},
           {"tokens", edits(d)},
           {"search_level", int(level)},
           {"matched_blocks", nb},
           {"matched_instructions", ni},
           {"matched_phis", np},
           {"unmatched_instructions", x.ins.size() + y.ins.size() - 2 * ni},
           {"before_blocks", x.blocks.size()},
           {"after_blocks", y.blocks.size()},
           {"before_phis", x.phis},
           {"after_phis", y.phis},
           {"initial", initial},
           {"candidates", opt.tried},
           {"accepted", opt.accepted},
           {"search_ms", ms},
           {"runtime_ms", elapsed(start)},
           {"peak_kib", ru.ru_maxrss}}));
  json::Object validation{{"llvm", true},
                          {"bijection_on_matches", true},
                          {"reconstruction", true},
                          {"canonical_roundtrip", bool(verify)},
                          {"status", verify ? "pass" : "basic"}};
  if (outputFormat != "full") {
    validation["format"] = outputFormat.getValue();
    validation["view_projection"] = true;
  }
  if (pathCount || x.paths.unresolved || y.paths.unresolved) {
    validation["normalized_paths"] = pathCount;
    validation["unresolved_paths"] = x.paths.unresolved || y.paths.unresolved;
    validation["empty_diff"] = !d.cost();
  }
  save(path + "validation.json", jsonText(std::move(validation)));
  if (mapping)
    outs() << "mapping " << path
           << (full ? "mapping.json" : "compact.mapping.json") << "\n";
  if (stats)
    outs() << path << " PHI " << x.phis << " " << y.phis << " +" << d.add
           << " -" << d.del << "\n";
}
