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
