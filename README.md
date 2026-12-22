# PatchIR-SSA

LLVM 18 New Pass Manager 双版本函数对齐器。独立可执行文件使用两个 LLVMContext，输入始终只读。需要 Ubuntu、LLVM 18 开发包、Clang 18、CMake、Ninja。测试使用 Python 3 标准库。

## 构建和运行

```bash
scripts/build.sh
build/patchir --before before.ll --after after.ll --function addBinding \
  --out-dir output/O0 --verify --stats --dump-mapping --dump-cfg --dump-iterations
scripts/run_expat.sh output
scripts/run_tests.sh
python3 scripts/evaluate.py
```

省略 `--function` 处理两侧所有有函数体的符号的并集，按名称排序。只有声明的符号不生成文件。新增或删除函数的空侧为零字节。指定两侧均不存在的函数、解析失败或验证失败返回非零。输出目录请与输入文件分开，建议每次使用新目录避免遗留候选。

默认格式下每个函数输出 `.patchir_before`、`.patchir_after`、`.patchir_diff` 和 `.mapping.json`、`.stats.json`、`.validation.json`。默认检查原始和规范化 Module、映射、输入字节及 Diff 重建。`--verify` 额外反解析、重新验证和结构比较。`--stats` 打印摘要，`--dump-mapping` 打印映射文件路径，`--dump-cfg` 导出图，`--dump-iterations` 输出迭代记录和块、循环等备选方案的完整 Diff。LLVM 本身注册了 stats，入口将此选项转给本工具。

`--search-level=0..5` 依次启用初始联合匹配、拆分搜索、循环副本与 SSA 交换、合并与比较下沉、内存增强与块交换、归纳变量及多循环组合。默认 5。脚本支持环境变量 BIN 和 LEVEL。全新构建可执行以下命令。

```bash
scripts/build.sh build-clean
BIN=build-clean/patchir REFERENCE=results/best scripts/run_tests.sh
```

回归脚本只读取任务指定目录下的八份原始 .ll。源码包不含外部输入，单独运行合成测试可用 `python3 tests/test.py`。测试会先后运行两个进程，比较核心字节、映射、CFG、验证和搜索日志。耗时和内存不要求一致。

[设计、算法与限制](docs/DESIGN.md) · [格式与指标](docs/FORMAT.md) · [样本分析](docs/EXPAT_ANALYSIS.md) · [迭代数据](results/iterations.csv) · [最终输出](results/best)

## 精简视图和训练数据

单函数命令和批量生成脚本都支持 `--format full|compact|focused|all`。默认 `full` 兼容原文件和验证流程。`compact` 保留全部基本块，缩短指令和名称。`focused` 保留精简版的所有增删行及相关上下文。需要对照或审计时用 `all` 生成三种视图。精简视图会自动启用完整验证，适合阅读和训练，不能独立还原 LLVM 模块。

```bash
build/patchir --before before.ll --after after.ll --function addBinding \
  --format all --out-dir output/example
python3 scripts/generate_dataset.py --format all --limit 1000 --jobs 16 \
  --output output/views-1000
python3 scripts/export_dataset.py --dataset output/views-1000 --limit 1000 \
  --format focused --output output/focused-1000.jsonl.zst \
  --mapping-output output/mappings-1000.jsonl.zst
```

两个 Python 脚本都可用 `--source ../patch-dataset` 指定含有 `index.jsonl` 的输入目录，`--limit` 按索引中的样本计数，每个样本包含 O0 到 O3。重跑会跳过已验证且所需文件齐全的任务。输入或程序变化后使用新目录或加 `--force`。建议不同格式分目录存放，重新生成不会清理其他格式的旧文件。

导出只选一种视图，默认 `focused`。导出路径应在输入和生成目录之外。`.zst` 需要安装 zstd 命令行工具，改用 `.jsonl` 可输出普通文本。默认合并单个样本内完全相同的 diff，`--no-dedup` 可逐优化级别导出。详见[格式说明](docs/FORMAT.md)。

## 增量规范化已有数据的源码路径

等原生成进程结束后执行以下命令。编译时避免覆盖正在使用的二进制，可用 `scripts/build.sh build-next` 和 `--binary build-next/patchir`。

```bash
python3 scripts/generate_dataset.py --source ../patch-dataset \
  --output ../patchir-dataset --format all --normalize-paths strict \
  --jobs 16 --timeout 600 --retry-timeouts
```

这会检查已验证任务的 Full Diff，包括未变的字符串定义。重新生成包含工作区路径的任务，同时补齐缺失或未通过验证的任务。不要加 `--force`。本轮失败记录写入 `failures.jsonl`，保留旧记录时请事先备份。

若只处理已有且通过验证的三视图任务，可再加 `--paths-only`。该模式不会补齐缺失任务，遇到无法规范化的工作区字符串时保留原结果，另写 `path-failures.jsonl`。两种模式都会保留修复后没有增删行的任务，将从有增删变为无增删的记录追加到 `path-empty.jsonl`。每条记录对应一个样本的一个优化级别。
