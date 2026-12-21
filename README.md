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

每个函数固定输出 `.patchir_before`、`.patchir_after`、`.patchir_diff` 和 `.mapping.json`、`.stats.json`、`.validation.json`。默认检查原始和规范化 Module、映射、输入字节及 Diff 重建。`--verify` 额外反解析、重新验证和结构比较。`--stats` 打印摘要，`--dump-mapping` 打印映射文件路径，`--dump-cfg` 导出图，`--dump-iterations` 输出迭代记录和块、循环等备选方案的完整 Diff。LLVM 本身注册了 stats，入口将此选项转给本工具。

`--search-level=0..5` 依次启用初始联合匹配、拆分搜索、循环副本与 SSA 交换、合并与比较下沉、内存增强与块交换、归纳变量及多循环组合。默认 5。脚本支持环境变量 BIN 和 LEVEL。全新构建可执行以下命令。

```bash
scripts/build.sh build-clean
BIN=build-clean/patchir REFERENCE=results/best scripts/run_tests.sh
```

回归脚本只读取任务指定目录下的八份原始 .ll。源码包不含外部输入，单独运行合成测试可用 `python3 tests/test.py`。测试会先后运行两个进程，比较核心字节、映射、CFG、验证和搜索日志。耗时和内存不要求一致。

[设计、算法与限制](docs/DESIGN.md) · [格式与指标](docs/FORMAT.md) · [样本分析](docs/EXPAT_ANALYSIS.md) · [迭代数据](results/iterations.csv) · [最终输出](results/best)
