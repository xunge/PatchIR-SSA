# PatchIR 与报告

每侧文本包含直接引用或经常量表达式引用的常量数据序列定义，以及完整函数。LLVM 的 define、属性、分支、返回和多行 switch 保持文本形式。属性组改为内联，PHI 按前驱名字排序并保留重复输入。常量指针 GEP 以 `addr.inbounds(ptr %a0, 456)` 或 `addr(...)` 表示，带符号字节偏移来自本侧 DataLayout。地址空间在指针类型上。动态索引保留 GEP，所有地址定义独立成行，没有地址折叠。PatchIR 依赖本侧类型和全局定义环境。

before 的参数、基本块及非 void 结果按规范化后的原始遍历编号，分别为 aN、rN、v块序号_结果序号。after 的匹配值继承旧名，未匹配者使用 new_ 加本侧位置。打印顺序不影响编号。Diff 每行有空格、减号或加号之一，保留末尾换行。去掉加行或减行及其余行的首字节即可分别重建 before 或 after。

mapping.json 中 before、after 是各侧规范化 IR 的局部索引，空字符串表示无对应项。指令 iN 从零起算，包含 void。name 是最终名字，void 为空。CFG 的 roles 位值 1、2、4、8、16 依次代表头、回边源、循环内退出块、前置、外部出口。候选文件名中的数字使用本侧原始索引，split_Q_to_B 将 after 的 Q 所继承的旧标签交给 B，loop_A_to_B 指定 before 头 A 与 after 头 B。文件名前缀为搜索轮次，从零开始。

iterations.csv 汇总六轮。added 与 deleted 为增删物理行，total 为两者之和。tokens 为增删两串词法单元的插入删除距离，连续字母数字和 _ % @ . 合作一个词，标点分开。matched_instructions 含 void，matched_phis 仅计 PHI 到 PHI，unmatched_instructions 是两侧未配对指令总数。ssa_shape_pairs 为忽略 SSA 名的相同形状对数，ssa_rename_only_pairs 进一步检查不同引用的递归定义与一对一关系。后者为诊断启发式。runtime_ms 记录单函数处理，包括图、搜索与已启用的验证，不含输入解析和预处理。peak_kib 为进程至该时刻的最大常驻内存。initial 为搜索前代价，candidates 为实际评估的完整方案数，accepted 为接受的轮数。前四轮当时尚无 search_level 统计字段，按目录依次对应 0 至 3。
