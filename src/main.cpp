#include <chrono>
#include <filesystem>
#include <fstream>
#include <llvm/ADT/SCCIterator.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/PostDominators.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/Mem2Reg.h>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <sys/resource.h>
using namespace llvm;
using std::string;
using std::vector;
namespace fs = std::filesystem;
cl::opt<string> before("before", cl::Required), after("after", cl::Required),
    fn("function"), dir("out-dir", cl::Required);
cl::opt<string> pathMode("normalize-paths", cl::init("auto"),
                         cl::desc("off, auto or strict")),
    sourceBefore("file-before"), sourceAfter("file-after");
cl::opt<string> outputFormat("format", cl::init("full"),
                             cl::desc("full, compact, focused or all"));
cl::opt<bool> verify("verify"), stats("patchir-stats"), mapping("dump-mapping"),
    cfg("dump-cfg"), iterations("dump-iterations");
void check(bool ok, string msg) {
  if (!ok)
    throw std::runtime_error(msg);
}
string readFile(string path) {
  auto b = MemoryBuffer::getFile(path);
  check(bool(b), path);
  return (*b)->getBuffer().str();
}
struct Input {
  LLVMContext c;
  string path, data;
  std::unique_ptr<Module> m;
  Input(string p) : path(p), data(readFile(p)) {
    SMDiagnostic e;
    auto raw = parseIR(MemoryBufferRef(data, p), e, c);
    if (!raw)
      e.print("patchir", errs());
    check(raw && !verifyModule(*raw, &errs()), "invalid input " + p);
    m = CloneModule(*raw);
    StripDebugInfo(*m);
    for (auto &f : *m) {
      f.clearMetadata();
      for (auto &b : f)
        for (auto &i : b) {
          SmallVector<std::pair<unsigned, MDNode *>> md;
          i.getAllMetadata(md);
          for (auto kv : md) {
            switch (kv.first) {
            case LLVMContext::MD_range:
            case LLVMContext::MD_nonnull:
            case LLVMContext::MD_invariant_load:
            case LLVMContext::MD_noundef:
            case LLVMContext::MD_dereferenceable:
            case LLVMContext::MD_dereferenceable_or_null:
            case LLVMContext::MD_align:
              break;
            default:
              i.setMetadata(kv.first, nullptr);
            }
          }
        }
    }
  }
};
cl::opt<int> level("search-level", cl::init(5));
#include "Driver.h"
struct PatchIRPass : PassInfoMixin<PatchIRPass> {
  Module &other;
  explicit PatchIRPass(Module &o) : other(o) {}
  PreservedAnalyses run(Module &m, ModuleAnalysisManager &) {
    std::set<string> names;
    for (auto *p : {&m, &other})
      for (auto &f : *p)
        if (!f.isDeclaration() && (fn.empty() || fn == f.getName()))
          names.insert(f.getName().str());
    check(fn.empty() || !names.empty(), "function missing");
    for (auto &n : names) {
      auto get = [&](Module &mod) -> Function * {
        auto *f = mod.getFunction(n);
        return f && !f->isDeclaration() ? f : nullptr;
      };
      process(get(m), get(other));
    }
    return PreservedAnalyses::none();
  }
};
int main(int argc, char **argv) try {
  for (int i = 1; i < argc; i++)
    if (StringRef(argv[i]) == "--stats")
      argv[i] = const_cast<char *>("--patchir-stats");
  cl::ParseCommandLineOptions(argc, argv);
  check(pathMode == "off" || pathMode == "auto" || pathMode == "strict",
        "invalid --normalize-paths (off, auto, strict)");
  check(outputFormat == "full" || outputFormat == "compact" ||
            outputFormat == "focused" || outputFormat == "all",
        "invalid --format (full, compact, focused, all)");
  if (outputFormat != "full")
    verify = true;
  Input a(before), b(after);
  fs::create_directories(dir.getValue());
  PassBuilder pb;
  ModuleAnalysisManager mam;
  FunctionAnalysisManager fam;
  LoopAnalysisManager lam;
  CGSCCAnalysisManager cam;
  pb.registerModuleAnalyses(mam);
  pb.registerFunctionAnalyses(fam);
  pb.registerLoopAnalyses(lam);
  pb.registerCGSCCAnalyses(cam);
  pb.crossRegisterProxies(lam, fam, cam, mam);
  for (auto *m : {a.m.get(), b.m.get()}) {
    for (auto &f : *m)
      if (!f.isDeclaration() && (fn.empty() || fn == f.getName()) &&
          f.hasOptNone())
        PromotePass().run(f, fam);
    check(!verifyModule(*m, &errs()), "normalization");
  }
  ModulePassManager pm;
  pm.addPass(PatchIRPass(*b.m));
  pm.run(*a.m, mam);
  for (auto *i : {&a, &b})
    check(i->data == readFile(i->path) && !verifyModule(*i->m, &errs()),
          "integrity");
  return 0;
} catch (std::exception &e) {
  errs() << e.what() << "\n";
  return 1;
}
