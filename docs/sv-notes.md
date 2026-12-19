# SystemVerilog 语法速查 · V0 P1～P9

## 声明与赋值

| 语法 | 含义 |
|---|---|
| `package p; … endpackage` / `import p::*;` | 定义包 / 导入包内名称 |
| `parameter` / `localparam` | 模块实例可覆盖的参数 / 不可覆盖的局部常量 |
| `$clog2(N)` / `$bits(T)` | log₂(N) 向上取整 / 类型或表达式的总位宽 |
| `logic` | 四态数据类型，取值为 0、1、X、Z |
| `typedef logic [1:0] way_t;` | 定义 2 bit 类型 `way_t` |
| `way_t'(expr)` | 将表达式转换为 `way_t` |
| `typedef struct packed { … } T;` | 定义紧密打包的结构体，首字段在高位 |
| `function automatic` | 默认每次调用独享局部变量，返回后释放 |
| `function static` | 默认局部变量跨调用共享，声明时的初始化只执行一次 |
| `logic [3:0] v [0:63];` | 左侧 packed 位宽，右侧 unpacked 数组。先用 `v[set]` 选元素，再用 `[way]` 选位 |
| `'0` / `'1` / `'x` / `'z` | 按目标位宽填满对应值 |
| `{a, b}` / `'{a, b}` | 位拼接 / 按成员赋值 |
| `'{default: '0}` | 将数组或结构体的各成员全部清零 |
| `\|v` / `^v` | 归约或 / 归约异或，将整个向量归约为 1 bit |
| `assign` / `always_comb` | 连续赋值 / 组合逻辑过程，过程内通常用阻塞赋值 `=` |
| `always_ff @(posedge clk_i)` | 上升沿更新，寄存器用非阻塞赋值 `<=`，未赋值的位保持原值 |

## 模块实例与生成循环

| 语法 | 含义 |
|---|---|
| `for (genvar w = 0; w < NUM_WAYS; w++) begin : gen_way` | 展开时每轮生成一个具名层次，每层可实例化独立 SRAM |
| `sram_1rw #(.DEPTH(NUM_SETS)) u_tag (...);` | 按名称覆盖参数并实例化模块 |
| `.clk_i` / `.addr_i(index)` | 同名端口简写 / 将端口 addr_i 连接到信号 index |
| `word_t bank_data [0:NUM_WAYS-1][0:NUM_BANKS-1]` | 两个 unpacked 维度，按 Way、Bank 索引一个 Word |

## 位切片与硬件

`x[base +: width]` 从 base 向高位号选取 width 位，`-:` 向低位号选取。宽度必须是常量。

| 表达式 | 综合时能确定什么 |
|---|---|
| `line[bank * 32 +: 32]` | bank 是信号，乘 32 可化为固定移位，选 Word 仍需 8 选 1 MUX |
| `wdata_i[lane * 8 +: 8]` | 固定循环展开后，起点为 0、8、16、24，切片是固定连线 |

## SVA

| 语法 | 含义 |
|---|---|
| `assert (expr);` | 执行到此处时立即检查 |
| `assert property (@(posedge clk_i) …);` | 并发断言，默认采样上升沿更新前的值 |
| `disable iff (!rst_n_i)` | 复位时异步终止检查，不清空采样历史 |
| `$past(a, n)` | 前 n 拍的采样值，省略 n 时为 1 |
| `$stable(a)` / `$changed(a)` | 相邻两拍采样值相同 / 不同 |
| `$rose(a)` / `$fell(a)` | 最低位变为 1 / 0 |
| `$onehot(a)` / `$onehot0(a)` | 恰好一位为 1 / 最多一位为 1 |
| `$isunknown(a)` | 是否含 X 或 Z |

### 单拍前提下的时间对齐

```text
A        |-> B    在 N   拍发起，检查 A(N) → B(N)
A        |=> B    在 N   拍发起，检查 A(N) → B(N+1)
$past(A) |-> B    在 N+1 拍发起，检查 A(N) → B(N+1)
```

后两行检查同一对采样值，但复位释放首拍要小心，`$past(A)` 可能取到复位期间的值。

### 项目中的断言

- `!en_i |=> $stable(rdata_o)` 表示 N 拍禁止读取，比较 N 和 N+1 的输出。用 `|->` 会误查 N−1 到 N。
- `store_hit_i |-> valid_q[update_index_i][update_way_i]` 要求写入前，目标行必须已有效。
- `(dirty_o & ~valid_o) == '0` 要求当前组不能有无效却置脏的 Way。结果为 `0010` 表示 Way 1 违规。

```systemverilog
update_en_i |=> tree_q[$past(update_index_i)].root != $past(update_way_i[1])
```

Way 2 编码为 `2'b10`。高位 `[1]` 为 1，根节点向右走。低位 `[0]` 为 0，下一层向左走。

若 N 拍访问 Set 5 的 Way 2，N+1 拍应检查 `tree_q[5].root == 0`。两个 `$past` 分别取旧组号和旧方向，root 读当前值。

## P5～P8 写法索引

| 源码 | 写法 | 作用 |
|---|---|---|
| [P5 Tag](../rtl/dcache_tag_array.sv) | `way_t'(w)` | 把生成循环的常量转成 2 bit Way 编号 |
| [P6 Data](../rtl/dcache_data_array.sv) | `bank_data[w][s2_bank_i]` | w 在展开时确定，S2 Bank 在运行时选取同步读结果 |
| [P7 AXI](../rtl/axi4_line_controller.sv) | `typedef enum logic [1:0] {…} read_state_t;` | 声明 2 bit 枚举状态类型 |
| P7 | `unique case (state_q)` | 要求分支互斥，无 default 时也检查遗漏 |
| P7 | `8'(expr)` | 将表达式调整为 8 bit，保留原有符号属性 |
| P7 | `aw_done_q \|\| aw_fire` | 已完成或本拍握手，避免等寄存器更新后再跳转 |
| P7、P8 | `default clocking` / `default disable iff` | 为模块内并发断言统一指定采样时钟和禁用条件 |
| [P8 Miss](../rtl/dcache_miss_handler.sv) | `'{id: …, rdata: …, error: …}` | 按字段名构造结构体 |
| P8 | `{OFFSET_WIDTH{1'b0}}` | 重复拼接 0，补齐写回地址低位 |
| P8 | `for (int w = NUM_WAYS-1; w >= 0; w--)` | 倒序遍历，用阻塞赋值让最低编号的无效 Way 最后覆盖结果。w 要用有符号类型 |
| P8 | `install_data_o = rd_resp_i.data;` | 组合块先给整行默认值，再覆盖掩码选中的字节，未选中字节保留填充数据 |
