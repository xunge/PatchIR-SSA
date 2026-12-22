// Only project paths under the compiler's workspace are candidates. Keep the
// original globals in the module, including their array types and addresses.
struct PathNormalizer {
  std::map<GlobalVariable *, string> paths;
  string root;
  bool unresolved = false;
  static constexpr StringLiteral marker = "/workspace/work/";

  static string sourceRoot(StringRef file, StringRef hint) {
    auto pos = file.rfind(marker);
    if (!file.starts_with("/") || pos == StringRef::npos)
      return {};
    auto start = pos + marker.size();
    auto end = file.find('/', start);
    if (end == StringRef::npos || end == start)
      return {};
    auto tail = file.drop_front(end);
    if (!tail.starts_with("/src/"))
      return {};
    // An indexed path can also identify the source tree inside a nested
    // checkout. Never infer a prefix outside this workspace.
    if (!hint.empty() && !hint.starts_with("/") && !hint.contains("..") &&
        tail.ends_with(("/" + hint).str()))
      return file.drop_back(hint.size()).str();
    return file.take_front(end + 5).str();
  }

  static bool sourcePath(StringRef name, StringRef hint) {
    if (name.empty() || name.starts_with("/") || name.contains(marker) ||
        !llvm::all_of(name, [](char c) {
          return isAlnum(c) || StringRef("_-./+").contains(c);
        }))
      return false;
    // A header can be included as t/../lib/rand.h. Preserve its spelling
    // but reject traversal above the source root.
    auto clean = fs::path(name.str()).lexically_normal();
    if (*clean.begin() == "..")
      return false;
    auto ext = clean.extension().string();
    return name == hint || ext == ".c" || ext == ".h" || ext == ".cc" ||
           ext == ".cpp" || ext == ".hpp" || ext == ".inc";
  }

  static bool safeUses(GlobalVariable *g) {
    for (auto *user : g->users()) {
      auto *call = dyn_cast<CallBase>(user);
      if (!call || call->isInlineAsm() || call->getCalledOperand() == g)
        return false;
      if (auto *f = call->getCalledFunction()) {
        auto name = f->getName();
        if (f->isIntrinsic() || name.starts_with("mem") ||
            name.starts_with("str") || name.starts_with("bcmp"))
          return false;
      }
    }
    return true;
  }

  void collect(Function *f, StringRef hint,
               const std::map<string, GlobalVariable *> &constants) {
    if (!f || pathMode == "off")
      return;
    root = sourceRoot(f->getParent()->getSourceFileName(), hint);
    for (auto &[key, g] : constants) {
      auto *data = dyn_cast<ConstantDataArray>(g->getInitializer());
      if (!data || !data->isString() || !data->getAsString().contains(marker))
        continue;
      auto raw = data->getAsString();
      auto relative = raw;
      if (!root.empty() && data->isCString() && relative.consume_front(root) &&
          g->hasPrivateLinkage() && g->hasGlobalUnnamedAddr() &&
          !g->hasSection() && !g->hasComdat() && !g->isThreadLocal() &&
          !g->hasMetadata() && !g->getAddressSpace() && safeUses(g)) {
        relative = relative.drop_back();
        if (sourcePath(relative, hint)) {
          paths[g] = relative.str();
          continue;
        }
      }
      unresolved = true;
      check(pathMode != "strict", "unresolved workspace string in " + key);
    }
  }

  string render(GlobalVariable *g) const {
    auto text = printIR(*g);
    auto it = paths.find(g);
    if (it == paths.end())
      return text;
    auto original = operand(g->getInitializer());
    auto pos = text.rfind(original);
    check(pos != string::npos, "source path initializer");
    auto *display = ConstantDataArray::getString(g->getContext(), it->second);
    text.replace(pos, original.size(), operand(display));
    return text;
  }

  void record(json::Array &rows, StringRef side,
              const std::map<string, GlobalVariable *> &constants) const {
    for (auto &[key, g] : constants) {
      auto it = paths.find(g);
      if (it == paths.end())
        continue;
      auto *data = cast<ConstantDataArray>(g->getInitializer());
      check(data->getAsCString() == root + it->second, "source path inverse");
      rows.push_back(json::Object{{"side", side.str()},
                                  {"original", key},
                                  {"name", g->getName().str()},
                                  {"normalized", it->second}});
    }
  }
};
