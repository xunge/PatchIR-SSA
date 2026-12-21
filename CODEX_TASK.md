# PatchIR-SSA：基于双版本 LLVM IR 联合对齐的补丁中间表示生成系统

## 一、总体任务

从零设计并实现一个完整的 LLVM Pass 项目，名称为 PatchIR-SSA。

输入修改前和修改后的两个 LLVM IR 文件，输出经过联合匹配、统一编号后的完整 SSA 风格 PatchIR，以及完整的 PatchIR Diff。

必须实际完成代码开发、编译、运行、测试、结果分析和迭代优化。

禁止只提供设计方案后停止。

当前项目是一个全新空项目。

禁止读取、复制、引用、依赖此前任何 PatchIR、PatchIR-Next、PatchIR-M、PatchIR-DualPass 或其他历史项目的源码、算法实现和输出结果。

只允许使用指定的原始 LLVM IR 数据、LLVM 官方 API、系统标准库和本任务描述进行独立开发。

## 二、开发环境

操作系统：Ubuntu 24.04
LLVM：18.1.3
Clang：18
语言：C++17 或 C++20
构建系统：CMake + Ninja
Pass Manager：LLVM New Pass Manager

使用以下命令检查环境：

llvm-config-18 --version
llvm-config-18 --cmakedir
llvm-config-18 --includedir
clang++-18 --version
cmake --version
ninja --version

CMake 使用：

find_package(LLVM REQUIRED CONFIG)

然后检查 LLVM_VERSION_MAJOR 是否为 18。

不要使用可能导致 LLVM 18.1.3 版本匹配失败的：

find_package(LLVM 18 REQUIRED CONFIG)

## 三、真实测试数据

数据目录：

/home/jiang/projects/patchdec/patch-dataset/expat/expat-addBinding-L138-C11-00402e313be3

目录中包含：

before.c
after.c

before_O0.ll
after_O0.ll

before_O1.ll
after_O1.ll

before_O2.ll
after_O2.ll

before_O3.ll
after_O3.ll

以及对应的目标文件。

目标函数：

addBinding

只使用对应优化级别的两个原始 LLVM IR 文件作为 Pass 输入。

允许读取 before.c 和 after.c 进行人工结果分析及回归测试依据。

禁止使用源代码指导生产匹配算法。
禁止使用 DWARF 源代码行号建立跨版本匹配关系。
禁止使用汇编 Diff。
禁止使用历史 PatchIR 输出。
禁止修改原始数据文件。
禁止重新编译源代码替换输入 LLVM IR。

## 四、真实源代码变化

该样本的主要源代码变化如下：

```diff
 for (len = 0; uri[len]; len++) {
   if (isXML && (len > xmlLen || uri[len] != xmlNamespace[len]))
     isXML = XML_FALSE;

   if (!mustBeXML && isXMLNS &&
       (len > xmlnsLen || uri[len] != xmlnsNamespace[len]))
     isXMLNS = XML_FALSE;

+  if (parser->m_ns && (uri[len] == parser->m_namespaceSeparator)) {
+    return XML_ERROR_SYNTAX;
+  }
 }
```

该样本用于检查：

1. 循环基本块匹配。
2. 循环依赖 SSA 匹配。
3. PHI 节点匹配。
4. 新增基本块识别。
5. 基本块拆分。
6. 循环复制。
7. 提前返回路径。
8. 全局最小 Diff 编号优化。

以上信息只能用于测试和分析，禁止写入通用匹配逻辑。

## 五、项目最终接口

提供独立可执行程序：

build/patchir

执行方式：

build/patchir \
    --before before.ll \
    --after after.ll \
    --function addBinding \
    --out-dir output/O0

支持：

--before
--after
--function
--out-dir
--verify
--stats
--dump-mapping
--dump-cfg
--dump-iterations

不指定 function 时，支持匹配两个 Module 中的全部同名函数，并处理新增和删除函数。

每个函数分别输出：

addBinding.patchir_before
addBinding.patchir_after
addBinding.patchir_diff
addBinding.mapping.json
addBinding.stats.json
addBinding.validation.json

其中前三个文件是核心结果。

其余文件用于调试和验证，不允许污染 PatchIR 文本。

## 六、PatchIR 表示规范

严格使用 LLVM IR 风格的 SSA 表示。

### 6.1 参数

%a0
%a1
%a2
%a3

新增参数：

%new_a4

### 6.2 基本块

修改前：

r0:
r1:
r2:

修改后匹配成功的基本块继承原编号。

新增基本块：

new_r10:
new_r11:

### 6.3 SSA 临时变量

修改前：

%v0_0
%v0_1
%v1_0

修改后匹配成功的指令继承原变量名。

新增指令：

%new_v0_0
%new_v10_1

变量可以跨基本块匹配。

例如，修改前：

r3:
  %v3_0 = load i32, ptr %a0

修改后，该指令由于基本块拆分移动到了 new_r7，仍然允许：

new_r7:
  %v3_0 = load i32, ptr %a0

禁止根据变量当前所在基本块强制重新编号。

### 6.4 内存访问

使用 DataLayout 解析结构体、数组和常量偏移。

例如：

%v1_0 = addr.inbounds(%a0, 456)

%v1_1 = load i8, ptr %v1_0

单次使用且能够安全内联的地址可以表示为：

%v1_1 = load i8, addr.inbounds(%a0, 456)

动态数组索引保留 getelementptr：

%v2_0 = getelementptr inbounds i8, ptr %a3, i64 %v1_0

保持偏移、访问宽度、地址空间及 inbounds 信息。

### 6.5 PHI

保留完整 PHI：

%v4_0 = phi i8 [ 1, %r3 ], [ %v43_0, %r45 ]

禁止抽象成额外的语义事件。

禁止删除真实 PHI 输入。

### 6.6 Diff

输出完整函数上下文。

未变化行使用一个空格作为前缀。
删除行使用 -。
新增行使用 +。

例如：

```diff
 define i32 @example(i32 %a0) {
 r0:
-  %v0_0 = icmp eq i32 %a0, 0
+  %v0_0 = icmp eq i32 %a0, 1
   br i1 %v0_0, label %r1, label %r2
 r1:
   ret i32 1
 r2:
   ret i32 0
 }
```

禁止输出：

- 省略号占位符。
- Semantic Event。
- 抽象伪函数。
- 自定义高级语义摘要。
- 额外的解释性注释。
- @@ hunk 标记。
- --- before 和 +++ after 文件头。

必须输出完整 PatchIR。

## 七、LLVM IR 规范化

在原始 Module 的副本上进行规范化处理。

处理以下非核心信息：

1. Debug metadata。
2. llvm.dbg.*。
3. 源文件路径。
4. 无意义的 metadata 编号。
5. 属性组编号漂移。
6. LLVM 自动生成的局部变量编号。
7. LLVM 自动生成的基本块编号。
8. 基本块 preds 打印注释。
9. 无意义的空白行。
10. 同一结构体类型因 Module 加载导致的名称后缀漂移。

保留具有实际语义影响的信息：

1. 指令 Opcode。
2. 操作数。
3. 数据类型。
4. 整数位宽。
5. 常量。
6. 比较谓词。
7. nsw、nuw、exact。
8. inbounds。
9. volatile 和 atomic。
10. 地址空间。
11. 影响语义的函数属性。
12. 内存访问偏移。
13. 函数调用目标。
14. 分支条件和跳转目标。
15. 返回值。
16. PHI incoming value 和 incoming block。

针对 O0，允许使用 mem2reg 消除可提升的栈变量。

允许进行经过验证的公共返回块简化、冗余跳板消除及表达式规范化。

禁止通过重新执行 O1/O2/O3 优化管线改变输入程序的优化结构。

禁止为了减少 Diff 行数而删除真实指令。

## 八、核心匹配算法

本项目的核心是双版本联合匹配。

禁止分别独立完成编号后直接进行文本 Diff。

必须首先建立跨版本映射，再统一分配编号。

### 8.1 函数匹配

支持：

- 函数名称。
- 函数签名。
- 参数类型。
- 参数顺序。
- 参数新增、删除。
- 返回类型变化。

### 8.2 基本块匹配

构建两个函数的 CFG。

提取：

- 前驱关系。
- 后继关系。
- 支配树。
- 后支配树。
- 循环层级。
- SCC。
- Opcode 分布。
- 指令序列。
- 内存访问特征。
- 函数调用。
- 常量。
- 条件分支。
- 返回行为。

综合建立基本块候选映射。

优先使用高置信度锚点。

对于歧义区域，采用最大权匹配、局部搜索或其他合理的全局优化方法。

禁止单纯依赖基本块顺序或者 LLVM 原始编号。

### 8.3 循环联合匹配

使用 LLVM LoopInfo、DominatorTree 和 SCC 分析。

识别：

- Loop Header。
- Loop Preheader。
- Loop Latch。
- Back Edge。
- Exiting Block。
- Exit Block。
- 循环归纳变量。
- 循环携带依赖。
- 嵌套循环。
- 循环复制。

对循环结构整体建立对应关系。

避免循环头 PHI 未匹配导致整个循环 SSA 链条全部失配。

### 8.4 指令匹配

综合考虑：

- Opcode。
- Type。
- Operand。
- Constant。
- Def-Use。
- Use-Def。
- 直接调用目标。
- 间接调用来源。
- 内存对象。
- 访问偏移。
- 已匹配前驱和后继指令。
- 已匹配基本块。

使用序列对齐作为辅助。

不能仅依赖 Opcode + Type 的 LCS。

### 8.5 SSA 固定点迭代

处理循环依赖：

```llvm
%v4_2 = phi i32 [ 0, %r3 ], [ %v45_1, %r45 ]
%v45_1 = add nsw i32 %v4_2, 1
```

通过联合迭代建立映射。

允许从部分匹配开始，逐步传播定义和使用关系。

使用 SCC 或等价算法处理相互依赖的变量集合。

实现：

- 一对一映射约束。
- 冲突检测。
- 低置信度映射撤销。
- 增量重新匹配。
- 固定点检测。
- 振荡检测。
- 确定性平局处理。

禁止由于变量的操作数之一发生变化，就直接将整个变量判定为新增。

### 8.6 PHI 匹配

PHI 必须按照已经映射的前驱基本块匹配。

不允许直接比较 incoming operand 的原始顺序。

例如：

```llvm
%v1_0 = phi i32 [ 0, %r0 ], [ %v3_0, %r3 ]
```

和：

```llvm
%v1_0 = phi i32 [ %v3_0, %r3 ], [ 0, %r0 ]
```

应当视为相同。

但如果前驱集合真实发生改变，必须保留必要的 PHI 变化。

PHI incoming value 和 predecessor 必须成对处理。

## 九、重点实现基本块拆分与编号优化

这是本项目最重要的功能之一。

例如修改前：

```llvm
r45:
  %v45_0 = phi i8 [ %v4_1, %r43 ], [ %v4_1, %r44 ], [ %v4_1, %r47 ], [ 0, %r48 ]
  %v45_1 = add nsw i32 %v4_2, 1
  br label %r4
```

修改后：

```llvm
r45:
  %v45_0 = phi i8 [ %v4_1, %r43 ], [ %v4_1, %r44 ], [ %v4_1, %r47 ], [ 0, %r48 ]
  %new_v45_2 = load i8, addr.inbounds(%a0, 456)
  %new_v45_3 = zext i8 %new_v45_2 to i32
  %new_v45_4 = icmp eq i32 %new_v45_3, 0
  br i1 %new_v45_4, label %new_r46, label %new_r47

new_r46:
  %v45_1 = add nsw i32 %v4_2, 1
  br label %r4
```

此时存在多个合法的基本块继承方案。

方案 A：

原来的 r45 对应修改后的条件判断块。
循环递增块使用 new_r46。

方案 B：

原来的 r45 对应修改后的循环递增块。
条件判断块使用 new_r45。

需要同时考虑：

1. 前驱基本块的跳转目标。
2. 后继基本块的 PHI 引用。
3. 基本块自身标签。
4. 基本块内部指令。
5. SSA 定义和使用。
6. 指令位置变化。
7. 完整 Diff 行数。

必须实际生成不同候选方案的完整 Diff。

选择总修改行数更少且满足合法性约束的方案。

禁止只依据某一个 PHI 或某一个基本块的局部最优结果决定映射。

## 十、全局最小 Diff 优化

在初始匹配完成后，增加独立的全局优化阶段。

定义：

Added = 新增行数
Deleted = 删除行数

主目标：

Cost = Added + Deleted

在所有合法候选中，尽量最小化 Cost。

允许的优化：

1. 基本块编号重新分配。
2. 基本块继承关系调整。
3. SSA 编号重新分配。
4. PHI incoming pair 排序。
5. 非入口基本块输出顺序调整。
6. 基本块拆分后的继承策略选择。
7. 基本块合并后的继承策略选择。
8. 循环复制后的主副本选择。
9. 跨基本块变量身份匹配。
10. 局部映射交换。
11. 冲突区域重新匹配。
12. 纯引用重命名二次验证。

每次优化都必须满足：

- 修改前语义不变。
- 修改后语义不变。
- CFG 等价。
- SSA 定义唯一。
- PHI 前驱合法。
- 操作数一致。
- 支配关系正确。
- 不丢失真实指令。
- 不改变基本块内部指令执行顺序。

禁止为了降低 Cost 随意交换不相关变量的身份。

主目标相同的情况下，优先选择：

1. 语义匹配置信度更高。
2. 原有 SSA 身份保留更多。
3. 基本块身份保留更多。
4. 修改 Token 数量更少。
5. 输出结果稳定且确定。

实现迭代优化流程：

Initial Matching
    -> Render
    -> Diff
    -> Analyze Changed Lines
    -> Generate Alternative Mappings
    -> Validate
    -> Evaluate Cost
    -> Accept Better Mapping
    -> Repeat

直到不存在更优的已搜索合法方案。

避免无界穷举。

小规模歧义区域可以进行穷举搜索。
大规模区域使用局部搜索、分支限界或其他可扩展方法。

记录搜索次数、候选数量、接受次数、耗时和最终结果。

## 十一、各优化级别参考目标

当前样本已有结果的统计信息：

O0：+22/-6，总计28行。
O1：+28/-17，总计45行。
O2：+17/-8，总计25行。
O3：+155/-68，总计223行。

独立重新对齐得到的参考目标：

O0：+19/-3，总计22行。
O1：+18/-7，总计25行。
O2：+15/-6，总计21行。
O3：+105/-18，总计123行。

这些数值仅作为同等规范化和输出粒度下的优化目标，禁止硬编码在生产算法中。

要求尽可能达到或超过以下目标：

O0 <= 22
O1 <= 25
O2 <= 21
O3 <= 123

达到目标后仍然继续检查是否存在可以消除的纯 SSA 重命名和基本块编号漂移。

如果规范化策略导致行数口径不同，必须明确报告差异，并在固定规范化策略下比较优化前后的结果。

不得通过改变统计口径、缩短表达式、删除指令或合并多行来达到目标。

## 十二、O0 专项要求

检查：

1. 原有循环下标 SSA 是否稳定。
2. 原有 XML 和 XMLNS 比较状态是否稳定。
3. 基本块拆分后 r45 继承关系是否最优。
4. 循环头三个 PHI 的引用变化。
5. 四个前驱基本块的跳转目标变化。
6. 比较不同基本块映射方案的完整 Diff 代价。

必须保留：

- m_ns 的读取。
- URI 当前字符的读取。
- namespaceSeparator 的读取。
- 字符比较。
- 条件分支。
- 错误返回值。

不得人为消除 O0 中实际存在的重复 Load、sext 和 zext。

## 十三、O1 专项要求

重点检查：

1. 循环前置块新增。
2. 循环不变量提升。
3. PHI 前驱变化。
4. 循环变量跨版本身份。
5. 原有 XMLNS 状态 PHI 的跨块匹配。
6. 错误返回 PHI 的新增输入。
7. add nuw nsw 到 add nuw 的真实变化。

## 十四、O2 专项要求

重点检查：

1. 复用原有循环前置块。
2. 复用原有循环下标。
3. 复用当前 URI 字符 SSA。
4. 跨基本块匹配 XMLNS 状态 PHI。
5. 保留 nsw 标志变化。
6. 减少仅由 PHI 定义位置变化导致的后续 SSA 引用漂移。

## 十五、O3 专项要求

原始 LLVM IR 中：

修改前基本块数量为47。
修改后基本块数量为68。

修改前 PHI 数量为19。
修改后 PHI 数量为29。

必须通过实际 LLVM API 重新统计并确认。

本样本存在明显的循环复制和 CFG 重组。

要求：

1. 找到修改前的原有循环。
2. 找到修改后对应的循环副本。
3. 分析开启和关闭 Namespace 检查的不同路径。
4. 对循环进行整体匹配。
5. 同一个原始循环只能有一个主要副本继承原有 SSA 身份。
6. 其他真实新增的循环副本完整保留。
7. 尝试不同主副本继承方案。
8. 根据最终完整 Diff 选择更优方案。
9. 保留两处分隔符检查。
10. 保留两条新增错误返回输入。
11. 保留真实 PHI 前驱集合变化。
12. 保留 i1 和 i8 之间的真实类型变化。

禁止将 O3 强制还原成 O0 的 CFG。

禁止将两个真实循环副本合并以人为降低 Diff。

## 十六、正确性验证

开发独立的验证器。

至少包括：

1. LLVM verifyModule 验证。
2. 原始输入文件完整性检查。
3. 基本块映射一对一检查。
4. SSA 映射一对一检查。
5. SSA 重复定义检测。
6. SSA 未定义引用检测。
7. CFG 跳转目标检查。
8. PHI 前驱集合检查。
9. PHI incoming value 检查。
10. Dominance 检查。
11. 指令完整性检查。
12. 操作数完整性检查。
13. 常量一致性检查。
14. 内存访问偏移检查。
15. 函数调用目标检查。
16. 返回值检查。
17. Diff 双向重建检查。
18. 重复运行确定性检查。

要求：

从 patchir_diff 删除所有新增行并去掉首字符，
必须逐字节重建 patchir_before。

从 patchir_diff 删除所有删除行并去掉首字符，
必须逐字节重建 patchir_after。

建立独立的结构规范化比较器。

在统一编号前后，按照固定 CFG 遍历顺序重新编号，检查：

- CFG。
- 指令顺序。
- SSA 定义与引用。
- PHI incoming pair。
- 常量。
- 语义标志。

验证器不能直接复用匹配器给出的匹配结论作为正确性依据。

PatchIR 使用自定义 addr.inbounds 等表达式，
因此对原生 LLVM IR 和 PatchIR 分别进行适合其格式的验证。

## 十七、自动化测试

必须自行构造并运行以下测试：

1. 完全相同的 IR。
2. 仅 SSA 编号不同。
3. 仅基本块编号不同。
4. 仅 PHI incoming 顺序变化。
5. 新增一条算术指令。
6. 修改整数常量。
7. 修改比较谓词。
8. 修改函数调用目标。
9. 修改函数参数。
10. 修改结构体字段偏移。
11. 基本块拆分。
12. 基本块合并。
13. 循环新增判断。
14. 循环携带依赖。
15. 多个相互依赖 PHI。
16. 嵌套循环。
17. 循环复制。
18. 新增提前返回。
19. 删除原有分支。
20. 修改字符串常量。
21. 新增函数。
22. 删除函数。
23. switch 分支变化。
24. nsw 和 nuw 标志变化。
25. 同一输入重复执行。
26. 大函数性能测试。
27. 无效 LLVM IR 输入。
28. 非法 PHI 输入。
29. 相同 Opcode 但不同内存对象。
30. expat addBinding O0-O3 真实回归测试。

其中：

纯 SSA 重命名的 Diff 修改行数必须为0。
纯基本块重命名的 Diff 修改行数必须为0。
等价 PHI 输入重排的 Diff 修改行数必须为0。

真实操作数变化必须保留。

不得通过修改测试预期掩盖实现错误。

## 十八、迭代开发要求

按以下阶段实际实施。

阶段一：完成双 Module 解析和 Pass 框架。
阶段二：完成 PatchIR 规范化输出。
阶段三：完成初始 CFG 和指令匹配。
阶段四：完成 PHI、SSA 和循环联合匹配。
阶段五：完成跨基本块映射。
阶段六：完成全局最小 Diff 优化。
阶段七：完成真实样本回归。
阶段八：分析剩余多余修改并继续改进。

每个阶段均需编译和运行。

每轮优化后生成：

results/iteration_001/
results/iteration_002/
results/iteration_003/

每轮保存 O0、O1、O2、O3 的结果。

记录：

- Added Lines。
- Deleted Lines。
- Total Changed Lines。
- Changed Tokens。
- Matched Basic Blocks。
- Matched Instructions。
- Matched PHIs。
- Unmatched Instructions。
- SSA Rename Only Changes。
- Runtime。
- Peak Memory。
- Validation Status。

建立 results/iterations.csv。

发现不理想结果后，必须主动：

1. 阅读完整 PatchIR。
2. 阅读完整 Diff。
3. 定位多余修改的具体原因。
4. 分析匹配错误。
5. 修改通用算法。
6. 重新编译。
7. 重新执行全部测试。
8. 对比结果。
9. 保留更优且正确的版本。

不允许仅运行一轮后直接结束。

不允许将分析结果留给用户继续处理。

优先保证正确性，其次最小化修改行数。

达到参考目标后，至少再进行一轮全局映射优化和剩余误差分析。

若存在明确的算法改进方向，继续实施。

若已无法进一步改善，必须给出剩余每类 Diff 的原因和证据。

## 十九、推荐项目结构

PatchIR-SSA/
├── CMakeLists.txt
├── README.md
├── include/
│   └── patchir/
├── src/
│   ├── main.cpp
│   ├── PatchIRPass.cpp
│   ├── Normalizer.cpp
│   ├── FunctionMatcher.cpp
│   ├── CFGMatcher.cpp
│   ├── LoopMatcher.cpp
│   ├── SCCMatcher.cpp
│   ├── InstructionMatcher.cpp
│   ├── PHIMatcher.cpp
│   ├── SSAMatcher.cpp
│   ├── MemoryMatcher.cpp
│   ├── MappingOptimizer.cpp
│   ├── Renderer.cpp
│   ├── DiffEngine.cpp
│   └── Validator.cpp
├── tests/
├── scripts/
│   ├── build.sh
│   ├── run_expat.sh
│   ├── run_tests.sh
│   └── evaluate.py
├── docs/
│   ├── DESIGN.md
│   ├── ALGORITHM.md
│   ├── FORMAT.md
│   └── EXPAT_ANALYSIS.md
└── results/
    ├── baseline/
    ├── best/
    └── iterations.csv

可以根据实际实现合理调整项目结构，避免空壳模块。

## 二十、最终交付

必须提供：

1. 完整可编译的 C++ 项目。
2. LLVM 18 New Pass Manager 实现。
3. CMakeLists.txt。
4. 一键编译脚本。
5. 一键执行脚本。
6. 完整自动化测试。
7. 四个优化级别的 patchir_before。
8. 四个优化级别的 patchir_after。
9. 四个优化级别的 patchir_diff。
10. 完整匹配关系。
11. 正确性验证报告。
12. 每轮迭代统计。
13. 最优结果。
14. 算法设计文档。
15. 使用说明。
16. 剩余问题分析。
17. 不包含 build 缓存的项目源码压缩包。

最终执行独立的全新构建和测试。

使用新的构建目录，避免缓存影响。

不要修改项目目录之外的任何原始文件。
不要提交或推送 Git。
不要依赖历史项目。
不要硬编码 expat、addBinding、特定编号、特定常量或参考结果。

请立即开始实际开发。

无需等待我确认技术方案。
自主完成设计、实现、编译、测试、分析和迭代优化。

最终使用中文汇报真实运行结果。
