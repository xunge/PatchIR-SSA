# PatchIR 与报告

每侧文本包含直接引用或经常量表达式引用的常量数据序列定义，以及完整函数。LLVM 的 define、属性、分支、返回和多行 switch 保持文本形式。属性组改为内联，PHI 按前驱名字排序并保留重复输入。常量指针 GEP 以 `addr.inbounds(ptr %a0, 456)` 或 `addr(...)` 表示，带符号字节偏移来自本侧 DataLayout。地址空间在指针类型上。动态索引保留 GEP，所有地址定义独立成行，没有地址折叠。PatchIR 依赖本侧类型和全局定义环境。

before 的参数、基本块及非 void 结果按规范化后的原始遍历编号，分别为 aN、rN、v块序号_结果序号。after 的匹配值继承旧名，未匹配者使用 new_ 加本侧位置。打印顺序不影响编号。Diff 每行有空格、减号或加号之一，保留末尾换行。去掉加行或减行及其余行的首字节即可分别重建 before 或 after。

mapping.json 中 before、after 是各侧规范化 IR 的局部索引，空字符串表示无对应项。指令 iN 从零起算，包含 void。name 是最终名字，void 为空。CFG 的 roles 位值 1、2、4、8、16 依次代表头、回边源、循环内退出块、前置、外部出口。候选文件名中的数字使用本侧原始索引，split_Q_to_B 将 after 的 Q 所继承的旧标签交给 B，loop_A_to_B 指定 before 头 A 与 after 头 B。文件名前缀为搜索轮次，从零开始。

iterations.csv 汇总六轮。added 与 deleted 为增删物理行，total 为两者之和。tokens 为增删两串词法单元的插入删除距离，连续字母数字和 _ % @ . 合作一个词，标点分开。matched_instructions 含 void，matched_phis 仅计 PHI 到 PHI，unmatched_instructions 是两侧未配对指令总数。ssa_shape_pairs 为忽略 SSA 名的相同形状对数，ssa_rename_only_pairs 进一步检查不同引用的递归定义与一对一关系。后者为诊断启发式。runtime_ms 记录单函数处理，包括图、搜索与已启用的验证，不含输入解析和预处理。peak_kib 为进程至该时刻的最大常驻内存。initial 为搜索前代价，candidates 为实际评估的完整方案数，accepted 为接受的轮数。前四轮当时尚无 search_level 统计字段，按目录依次对应 0 至 3。

## 补充映射信息

映射文件保留原有的 `pairs`，另有四个数组。缺少候选时数组为空。

- `constants` 记录共同名称 `name` 及两侧原始私有常量名 `before` 和 `after`。需要引用原模块时，按对应侧还原别名。
- `layout_shifts` 记录基地址 `base`、GEP 源类型 `source_type`、地址空间 `address_space`、字节偏移差 `delta`（after 减 before）及 SSA 名列表 `accesses`。相同分组至少包含三条已对齐的常量 GEP，且偏移差非零。文本仍保留每侧真实偏移。
- `moved_regions` 在原始块顺序发生相对反转时，记录两侧都保持 CFG 连接的多块区域。包含块名 `blocks`、after 中的直接调用 `calls` 和相对顺序 `relative_order`。该标记反映块的排列变化，不能单独证明运行时执行顺序变化。
- `review_after` 列出仍保留但使用证据不足的 after 指令索引，可关联 `pairs[].after` 复查。当前检测分配类型变化，以及调用目标和签名同时变化的情况。仅有生命周期 intrinsic 相同不算使用证据。

## 可选精简视图

上文描述默认的 `full`。指定 `--format compact` 或 `focused` 时，在函数名和 `patchir_before`、`patchir_after`、`patchir_diff` 之间加入对应格式名，例如 `f.focused.patchir_diff`。两种模式都写 `f.compact.mapping.json`。`all` 同时写三组文本和两份映射。统计和搜索仍按完整版本计算。非默认模式的验证报告额外记录 `format` 和 `view_projection`。每份 diff 可用相同的行前缀规则恢复本视图的两侧文本。完整规范化 IR 的往返验证在生成精简视图前完成，精简文本本身不承诺 LLVM 往返。

### compact

- 已配对结果共享旧侧的 `%tN`，新增结果使用 `%nN`，新增标签使用 `bN`。参数和已有块沿用原编号。符合条件的私有匿名地址字节串简写为 `@sN=str "..."`，保留转义和结尾零字节。
- 两侧相同的 CPU、特性和部分编译配置移入 `view.profile`。相同函数头和调用省略部分常见属性。简单直接调用可省略局部整数和默认地址空间指针实参的类型。发生变化的调用保留实参类型和属性。隐藏未变的生命周期指令，变化时保留参数。
- 例如 `%t2=sext.i8.i64 %t1`、`%t3=slt.i64 %t2,0`、`br %t3,r1,r2` 和 `jmp r3`。switch 按分支逐行输出。PHI 使用 `前驱:值`，重复项追加 `*次数`，超过五个不同前驱时展开。配对 PHI 同步展开。
- `load.i32 [ib %a0+4]` 中 `ib` 表示 inbounds，偏移为本侧 DataLayout 计算的有符号字节数。只折叠两侧均配对、同块单次使用且指向对应普通访存的常量地址。变化的地址还要求紧邻访存。未变普通访存可省略 ABI 默认对齐。原子、volatile、非默认地址空间访存和带特殊标志的运算保留详细形式。

### focused

从 compact diff 选择行，保留所有增删、函数边界、变化块、直接输入、变化值的直接用户、PHI 前驱终结指令、基于后支配树的直接控制依赖以及相关常量。多行语句完整保留。未修改函数通常只剩函数头和结束行。上下文可能省略定义或跳转目标，分析完整控制流请使用 full。映射的 `view.focused_ranges` 按顺序列出从零开始的 `[起始行, 行数]`，作用于带前缀的 compact diff。

### 映射和导出

压缩映射版本 1 使用 `runs` 记录 `[before, after, 连续长度]`，整数代表指令索引，空值代表缺失。其余列按原 pairs 顺序存储，`kind`、`before_opcode`、`after_block` 引用同一字典。其他报告数组原样保留。`view.aliases` 从短名指向完整名称，局部名不带百分号。`view` 还记录折叠对数及精简增删行总数。`scripts/export_dataset.py` 的 `unpack_mapping` 可恢复原映射对象。

导出器校验行投影并解包映射。读取 all 时还比较原映射和解包结果，按行区间重建 focused 并检查所有增删行。训练 JSONL 每条含 `folder`、`function`、`optimization_levels`、`format`、`patchir_diff`，遍历优化级别列表即可展开。可选映射流每个优化级别一条，以 `folder`、`function` 和 `level` 关联，`mapping` 是压缩映射对象。仅生成 full 时没有压缩映射。

## 源码路径规范化

默认 `--normalize-paths auto`。按各侧 LLVM 的 `source_filename` 识别 `/workspace/work/<构建目录>/src/`，批处理还通过 `--file-before`、`--file-after` 传入索引里的项目相对文件名。仅在已识别根目录内，对符合条件、直接传入调用的私有匿名地址 C 字符串做相对路径显示。保留文件名、目录层次、行号和终止零字节。通过内部偏移访问、部分内存或字符串操作、越出根目录等情况保留原值。该规则用于消除已知构建环境的差异，无法证明字符串来自宏，也不覆盖任意本机绝对路径。

常量对齐和三种视图使用相同的规范化表示，Full 的数组长度按显示内容计算。LLVM 模块和输入文件保持原值，往返检查使用原始全局定义。需要原始路径差异时使用 `--normalize-paths off`。`strict` 会拒绝仍含已知工作区标记且不能安全处理的字符串。

两种映射中的可选 `path_normalizations` 记录侧别、原始符号、对齐后符号和相对路径。验证报告中的 `normalized_paths` 统计两侧合计的规范化常量数，`unresolved_paths` 表示仍有工作区路径未处理，`empty_diff` 表示 Full 没有增删行。增量生成时 `diff_disappeared` 标记本次从有变化变为无变化的任务。空差异保留上下文，导出器不会自动过滤。
