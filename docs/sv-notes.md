# SystemVerilog 学习笔记 · V0 P1～P4

阅读 RTL 时先问两个问题。**哪个量在综合时就能确定？哪个值要到下一个时钟沿才能观察到？** 前者帮助判断切片需要什么硬件，后者帮助写对时序断言。

| 想复习的语法 | 项目源码 |
|---|---|
| 公共类型、位宽、函数、动态切片 | [P1 · dcache_pkg.sv](../rtl/dcache_pkg.sv) |
| 参数化、同步读、掩码写、输出保持 | [P2 · sram_1rw.sv](../rtl/sram_1rw.sv) |
| 结构体数组、Way 编码、跨拍检查 | [P3 · dcache_plru.sv](../rtl/dcache_plru.sv) |
| 数组复位、局部更新、状态约束 | [P4 · dcache_metadata.sv](../rtl/dcache_metadata.sv) |

## 1. 参数、类型和函数

```systemverilog
localparam int unsigned NUM_WAYS  = 4;
localparam int unsigned WAY_WIDTH = $clog2(NUM_WAYS);
typedef logic [WAY_WIDTH-1:0] way_t;
```

- `package dcache_pkg;` 集中定义公共常量、类型和函数。`import dcache_pkg::*;` 让模块能直接使用包里的名字。放在模块名之后、端口列表之前，端口声明就能使用 `way_t`。
- 模块的 `parameter` 可在实例化时覆盖，例如 SRAM 的深度和掩码宽度。`localparam` 不能从实例外部覆盖，适合定义派生常量。
- `$clog2(4)` 得到 2，类似 Chisel 的 `log2Ceil`。`way_t` 因此是 2 bit 的二进制编号。若以后参数取 1，要注意 `$clog2(1)` 为 0。
- `typedef` 给类型命名。`logic` 是四态数据类型，可表示 0、1、X、Z。信号是否需要寄存器取决于驱动它的逻辑。

```systemverilog
function automatic bank_t get_bank(input addr_t addr);
    return bank_t'(addr >> BYTE_WIDTH);
endfunction
```

`automatic` 让每次调用拥有独立的局部变量。`bank_t'(...)` 是类型转换。这里先把地址右移 2 位，再按 3 bit 无符号类型截取低位，结果就是 `addr[4:2]`。这个函数只计算当前输入，不引入时钟周期。

## 2. 同样写了乘法，为什么一个要 MUX，另一个只需连线？

对本项目的降序向量，`data[base +: width]` 从位号 base 开始向高位选取 width 位。宽度必须为常量，起点可以是信号。例如 `data[8 +: 8]` 就是 `data[15:8]`。

```systemverilog
// P1：bank 是运行时信号
return line[bank * CPU_DATA_WIDTH +: CPU_DATA_WIDTH];

// P2：lane 是固定边界循环中的迭代变量
for (int lane = 0; lane < MASK_WIDTH; lane++) begin
    if (wmask_i[lane])
        mem[addr_i][lane*LANE_WIDTH +: LANE_WIDTH]
            <= wdata_i[lane*LANE_WIDTH +: LANE_WIDTH];
end
```

| 场景 | 起点如何确定 | 预期硬件 |
|---|---|---|
| P1 选 Word | bank 每拍可变，乘 32 相当于在低位补 5 个零 | 从 8 个 Word 中选 1 个，通常为 MUX，无需通用乘法器 |
| P2 写字节 | 循环展开后起点固定为 0、8、16、24 | 切片为固定连线，各字节受写掩码控制 |

P2 的循环类似 Chisel 在生成硬件时展开的 Scala `for`，4 个字节可以在同一个时钟沿写入。即使每段宽度不是 2 的幂，只要起点在展开后是常量，也无需动态乘法。以上是逻辑推导，具体资源以综合报告为准。

## 3. Packed、Unpacked 和数组复位

```systemverilog
logic [3:0] valid_q [0:63];
```

名字左侧的 `[3:0]` 是 packed 维度，表示一组 4 bit 的有效位。名字右侧的 `[0:63]` 是 unpacked 维度，表示 64 个 Set。访问时先选数组元素，再选其中的位。

- `valid_q[5]` 返回 Set 5 的 4 个 Valid 位。
- `valid_q[5][2]` 返回 Set 5、Way 2 的 1 个 Valid 位。
- `valid_q <= '{default: '0};` 在复位时将 64 个元素同时清零，类似 Chisel 的 `VecInit(Seq.fill(64)(0.U(4.W)))` 配合 `RegInit`。

| 写法 | 含义 |
|---|---|
| `'0`、`'1` | 按目标位宽填充全零、全一。8 bit 目标赋 `1` 得到 0x01，赋 `'1` 得到 0xFF |
| `'x`、`'z` | 按目标位宽填充未知值或高阻态 |
| `{4'hA, 4'hB}` | 位拼接，得到 `8'hAB` |
| `'{0: 4'hA, default: '0}` | 赋值模式，数组第 0 项为 A，其余项清零 |
| `'{default: '0}` | 外层给每个数组元素赋值，内层按元素位宽填零 |

## 4. 组合读取与时钟沿更新

```systemverilog
assign valid_o = valid_q[query_index_i];

always_ff @(posedge clk_i) begin
    if (!rst_n_i)
        valid_q <= '{default: '0};
    else if (install_i)
        valid_q[update_index_i][update_way_i] <= 1'b1;
end
```

- `assign` 连续驱动组合逻辑，查询地址变了，输出随之变化。较复杂的组合逻辑可用 `always_comb` 和阻塞赋值 `=`，确保所有分支都有赋值。
- `always_ff @(posedge clk_i)` 在上升沿执行。这里复位只在上升沿生效，因此是低有效同步复位。
- 非阻塞赋值 `<=` 先计算右侧，再更新寄存器。同一时钟沿采样的其他寄存器看到旧值。
- 时序逻辑中没有赋值的位保持原值。P2 在 `en_i = 0` 时不更新 `rdata_o`，因此可冻结 S2 的读结果。组合逻辑漏赋值则可能推断锁存器。

## 5. Tree-PLRU 中的 `update_way_i[1]`

```systemverilog
typedef struct packed {
    logic root;
    logic left;
    logic right;
} tree_t;
tree_t tree_q [0:NUM_SETS-1];
```

`struct packed` 类似有命名字段的 Chisel Bundle，字段紧密排成一个位向量。这里每个 Set 有 3 bit，`tree_q[5].root` 取第 5 组的根节点。

`update_way_i[1]` 取 **Way 编号的高位**。高位决定从根进入哪棵子树，低位决定在该子树内选哪个孩子。One-Hot 命中向量中的 `hit_vec[1]` 才表示 Way 1 是否命中。

| Way | 二进制 | 访问路径 | 更新后 root | 更新后 left | 更新后 right |
|---|---|---|---|---|---|
| 0 | 00 | 左、左 | 1 | 1 | 保持 |
| 1 | 01 | 左、右 | 1 | 0 | 保持 |
| 2 | 10 | 右、左 | 0 | 保持 | 1 |
| 3 | 11 | 右、右 | 0 | 保持 | 0 |

树节点指向优先替换的方向。每次访问让路径上的节点指向另一侧，所以根节点写入 `~update_way_i[1]`。若原本就指向另一侧，根节点可以保持原值。

## 6. SVA 时序对齐

`initial assert (...)` 可在仿真启动时检查参数。`assert property` 是并发断言。项目用 Verilator 的 `--assert` 启用检查，定义 `SYNTHESIS` 宏时，预处理器会移除对应的条件编译段。

### 当前拍与下一拍

以下 A 和 B 都是单拍条件。先固定要检查的两个时钟沿，避免把“当前拍”混用。

| 表达式 | 从哪个时钟沿发起检查 | 实际关系 |
|---|---|---|
| `A \|-> B` | N | A(N) 成立时检查 B(N) |
| `A \|=> B` | N | A(N) 成立时检查 B(N+1) |
| `$past(A) \|-> B` | N+1 | A(N) 成立时检查 B(N+1) |

后两行的检查时间一致，因为第三行把前提也向前回看了一拍。这个等价关系需要连续有效的采样历史。复位释放后的首拍，`$past(A)` 可能取到复位期间的值。

`disable iff (!rst_n_i)` 在复位有效时异步禁用并终止正在进行的检查。它不会清空 `$past` 的历史，也不改变 RTL 自身的同步复位方式。

### SRAM 为什么用下一拍检查？

```systemverilog
assert property (@(posedge clk_i) !en_i |=> $stable(rdata_o));
```

并发断言默认采样上升沿更新前的信号。假设 N−1 沿读出 100，N 沿关闭使能。

| 上升沿 | N−1 | N | N+1 |
|---|---:|---:|---:|
| en_i | 1 | 0 | 1 |
| 采样到的 rdata_o | 0 | 100 | 100 |
| $stable(rdata_o) | — | 0 | 1 |

N 沿关闭使能，检查的是 N 到 N+1 之间是否保持 100。若用 `|->`，会比较 N−1 和 N，误把上一次正常读取判成失败。

### Metadata 检查什么？

下面省略公共的时钟和复位条件。

```systemverilog
!(install_i && store_hit_i)
store_hit_i |-> valid_q[update_index_i][update_way_i]
(dirty_o & ~valid_o) == '0
```

1. 两个写来源必须互斥，否则 RTL 的 `else if` 优先级可能掩盖丢失的 Store 更新。
2. 发生 Store Hit 时，该行在写入前就必须有效，因此检查当前拍。
3. `~` 逐位取反，`&` 逐位与。若 Valid 为 1101、Dirty 为 0111，结果为 0010，说明 Way 1 无效却置脏。V0 禁止这种状态。这条断言每拍只检查查询到的 Set。

### PLRU 为什么出现两次 $past？

```systemverilog
assert property (@(posedge clk_i) disable iff (!rst_n_i)
    update_en_i |=> tree_q[$past(update_index_i)].root != $past(update_way_i[1]));
```

N 拍访问 Set 5 的 Way 0，N+1 拍又访问 Set 8 的 Way 3。N+1 拍检查的仍是 Set 5，期望 root 为 1。

- 第一个 `$past` 取回上一拍的 Set 编号 5。
- 第二个 `$past` 取回上一拍访问方向 0。
- `tree_q[5].root` 读取当前采样值，才能看到 N 沿写入的结果。

这里的 `!=` 比较根节点与上次访问方向。它只检查根节点，不覆盖两个子节点。

### 内置函数速查

| 函数 | 含义 |
|---|---|
| `$past(a, n)` | 前 n 个采样周期的值，省略 n 时为 1 |
| `$stable(a)` / `$changed(a)` | 相邻采样值相同 / 不同 |
| `$rose(a)` / `$fell(a)` | 最低位变为 1 / 0 |
| `$onehot(a)` / `$onehot0(a)` | 恰好一位为 1 / 最多一位为 1 |
| `$isunknown(a)` | 是否含 X 或 Z |

这些都是 SystemVerilog 内置系统函数，无需导入包。检查向量是否有未知位时，单独使用 `$isunknown`，不能只靠 One-Hot 检查。
