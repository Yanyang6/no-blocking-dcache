# P6 · 分 Bank 的数据阵列 — `dcache_data_array`

[目录](README.md) · [RTL](../../rtl/dcache_data_array.sv) · [独立测试](../../testbench/tests/dcache_data_array.cc) · `make test-data`

[接口](#ports) · [S1 与 S2 选 Bank](#bank) · [SRAM 接线](#sram) · [整行拼接](#victim) · [冲突](#conflict)

## 1. 先明确要实现什么硬件

整个 Data Array 有 32 个独立的单端口 SRAM。下图中每一个方格都是一个完整的 `64 × 32 bit` SRAM。假设要读 Bank 2，图中竖向的 R 表示同时读出的 4 个候选 Word。

```text
          Bank0 Bank1 Bank2 Bank3 Bank4 Bank5 Bank6 Bank7
Way 0      [ ]   [ ]   [R]   [ ]   [ ]   [ ]   [ ]   [ ]
Way 1      [ ]   [ ]   [R]   [ ]   [ ]   [ ]   [ ]   [ ]
Way 2      [ ]   [ ]   [R]   [ ]   [ ]   [ ]   [ ]   [ ]
Way 3      [ ]   [ ]   [R]   [ ]   [ ]   [ ]   [ ]   [ ]
```

再把图中的 **Way 2 单独展开**。这一次每格只代表 32 bit，纵向 64 格构成一个 SRAM。

```text
             Bank0  Bank1  Bank2  Bank3  Bank4  Bank5  Bank6  Bank7
Set 0          ·      ·      ·      ·      ·      ·      ·      ·
  …                          │
Set 5          ·      ·      A      ·      ·      ·      ·      ·   ← 32 B 行
Set 6          ·      ·      B      ·      ·      ·      ·      ·
  …                          │
Set 63         ·      ·      ·      ·      ·      ·      ·      ·
                             ↑
                   gen_way[2].gen_bank[2].u_data
```

假设 A 和 B 都命中 Way 2。A 为 `0x8000_00A8`，B 为 `0x8000_00C8`。两地址相差 32 B，Set 由 5 变成 6，Bank 都是 2。两者实际位于**同一个 SRAM 的不同行**。一拍只能向这个 SRAM 提交一个地址。

| 操作 | 谁发起 | 访问范围 | 激活实例数 |
|---|---|---|---:|
| Word Read | S1 Load | 竖着选一个 Bank，读所有 Way | 4 |
| Word Write | S2 Store Hit | 只写命中的 Way 和目标 Bank | 1 |
| Line Read | P8 读取旧行 | 横着选一个 Way，读全部 Bank | 8 |
| Line Write | P8 安装新行 | 横着选一个 Way，写全部 Bank | 8 |

接下来可以带着一个问题看代码。四种操作都想使用 SRAM，但每个 SRAM 只有一套控制线，模块怎么决定每根线接什么？

<a id="ports"></a>

## 2. 按使用者拆开接口

### 2.1 S1 发起 Load，S2 取结果

[源码 L8–12](../../rtl/dcache_data_array.sv#L8-L12)

```systemverilog
input  logic   word_read_en_i,
input  index_t word_read_index_i,
input  bank_t  word_read_bank_i,
input  bank_t  s2_bank_i,
output word_t  read_words_o [0:NUM_WAYS-1],
```

`word_read_en_i` 在接收 Load 时有效，`word_read_index_i` 给出 6 bit 行地址。`word_read_bank_i` 选本拍准备读取的 4 个实例。`s2_bank_i` 选上拍读出的数据。输出 `read_words_o` 包含 4 个 32 bit Word，后面还要由 S2 的命中结果选出其中一个。

### 2.2 S2 执行 Store Hit

[源码 L14–19](../../rtl/dcache_data_array.sv#L14-L19)

```systemverilog
input  logic   word_write_en_i,
input  index_t word_write_index_i,
input  way_t   word_write_way_i,
input  bank_t  word_write_bank_i,
input  word_t  word_write_data_i,
input  strb_t  word_write_mask_i,
```

此时已有命中 Way。例如 Set 5、Way 2、Bank 3、写数据 `0x12345678`、掩码 `0011`。只有 `gen_way[2].gen_bank[3].u_data` 的第 5 行发生写入，低 16 位变为 `0x5678`，高 16 位保持。`word_write_en_i` 应在 Store 真正完成时才有效。

### 2.3 Miss Handler 访问整行

[源码 L22–28](../../rtl/dcache_data_array.sv#L22-L28)

```systemverilog
input  way_t   victim_way_i,
input  logic   line_read_en_i,
input  index_t line_read_index_i,
output line_t  read_line_o,
input  logic   line_write_en_i,
input  index_t line_write_index_i,
input  line_t  line_write_data_i
```

`line_read_en_i` 和 `line_read_index_i` 让整条旧行在下一拍出现在 `read_line_o`。`line_write_en_i` 有效时，把 `line_write_data_i` 写到 `line_write_index_i`。这两次操作都使用 `victim_way_i`，因为新行会占用旧行的同一位置。

模块只接收已经授权的使能，没有 Ready 输出。`clk_i` 接所有 SRAM。阵列没有复位端口，未安装的数据由 [Valid](dcache_metadata.md) 屏蔽。

## 3. 读输出为什么没有 Set 维度？

[源码 L30–30](../../rtl/dcache_data_array.sv#L30-L30)

```systemverilog
word_t bank_data [0:NUM_WAYS-1][0:NUM_BANKS-1];
```

`bank_data[w][b]` 接的是第 w 路第 b 个 SRAM 的 `rdata_o`。这里只有 32 份输出，共 1024 bit。8 KiB 存在各实例内部的 `mem` 中。不同 Bank 上次读取的 Set 可能不同，不能随时把 8 个输出当成同一条行。

```text
gen_way[2].gen_bank[3].u_data
┌───────────────────────────┐
│  mem[0:63]     每行 32 bit │
│  addr_i=5 → 第 5 行        ├─ rdata_o → bank_data[2][3]
└───────────────────────────┘
```

Set 已经由 `addr_i` 在 SRAM 内部选过。若把这里的数组理解成 Chisel 的 `Wire(Vec(4, Vec(8, UInt(32.W))))`，就容易区分输出连线和真正存数据的 `mem`。

<a id="bank"></a>

## 4. 外层 gen_way，哪些逻辑每路只需要一份？

[源码 L32–36](../../rtl/dcache_data_array.sv#L32-L36)

```systemverilog
for (genvar w = 0; w < NUM_WAYS; w++) begin : gen_way
    logic read_line, write_line;
    assign read_line  = line_read_en_i  && victim_way_i == way_t'(w);
    assign write_line = line_write_en_i && victim_way_i == way_t'(w);
    assign read_words_o[w] = bank_data[w][s2_bank_i];
```

- `w` 从 0 到 3 展开，产生四个独立作用域。`way_t'(w)` 是该作用域的 2 bit 常量。
- `read_line` 和 `write_line` 都只比较 Way。若读取 Way 2，只有 `gen_way[2].read_line` 为 1，这个信号会同时驱动下面的 8 个 Bank。
- `read_words_o[w]` 中的 w 在生成时已确定，右侧 `s2_bank_i` 却是运行时信号。每个 Way 因此需要一个 32 bit 的 8 选 1 MUX。

```text
bank_data[2][0] ─┐
bank_data[2][1] ─┤
       …         ├──→ 8:1 MUX ──→ read_words_o[2]
bank_data[2][7] ─┘       ↑
                     s2_bank_i
```

### 如果直接用 word_read_bank_i 选输出会怎样？

假设连续 Load A、C。A 读 Set 5、Bank 2，C 读 Set 8、Bank 6。

| 信号 | N | N+1 | N+2 |
|---|---|---|---|
| S1 请求 | A | C | 空 |
| `word_read_bank_i` | 2 | 6 | 忽略 |
| S2 请求 | 空 | A | C |
| `s2_bank_i` | 忽略 | 2 | 6 |
| `read_words_o` | 忽略 | A 的 4 份候选 | C 的 4 份候选 |

N+1 拍，S1 正准备在该拍末尾让 Bank 6 更新输出。此时 S2 要取 Bank 2 上一拍读出的数据。如果误接 `word_read_bank_i`，MUX 会选到 Bank 6 更早一次访问留下的旧结果。

**反压时有两处都要保持。** 暂停 SRAM 访问，保留已读数据。同时保持 S2 请求地址，使 `s2_bank_i` 不变。只冻结 SRAM 仍可能因输出 MUX 换路而返回错误数据。

## 5. 内层 gen_bank，逐个决定 SRAM 本拍干什么

[源码 L38–44](../../rtl/dcache_data_array.sv#L38-L44)

```systemverilog
for (genvar b = 0; b < NUM_BANKS; b++) begin : gen_bank
    logic read_word, write_word;
    index_t index;

    assign read_word = word_read_en_i && word_read_bank_i == bank_t'(b);
    assign write_word = word_write_en_i && word_write_way_i == way_t'(w)
                        && word_write_bank_i == bank_t'(b);
```

两层 `genvar` 循环展开 4 × 8 个实例。以固定的 `w=2, b=2` 为例，先看四个局部使能。

| 局部信号 | 除全局使能外的条件 | 操作覆盖范围 |
|---|---|---|
| `read_word` | 读 Bank 等于 2 | 目标 Bank 的全部 4 路 |
| `write_word` | 写 Way 和 Bank 均为 2 | 单个 SRAM |
| `read_line` | Victim Way 等于 2 | 目标 Way 的全部 8 个 Bank |
| `write_line` | Victim Way 等于 2 | 目标 Way 的全部 8 个 Bank |

例如 S1 读 Bank 3 时，四个 `gen_way[w].gen_bank[3].read_word` 都为 1。S2 写 Way 2、Bank 3 时，只有 `gen_way[2].gen_bank[3].write_word` 为 1。前者尚未得到命中结果，后者已经确定要更新的那个 Word。

### 单个 SRAM 只有一个地址端口

[源码 L45–48](../../rtl/dcache_data_array.sv#L45-L48)

```systemverilog
assign index = write_line ? line_write_index_i :
               read_line  ? line_read_index_i  :
               write_word ? word_write_index_i : word_read_index_i;

```

四个来源各有自己的 Set Index。每个实例单独选地址，所以一个 Bank 能写 Set 5，另一个 Bank 同时读 Set 6。没有任何访问时，默认地址仍接到读地址，但 `en_i=0`，SRAM 不会读取。

<a id="sram"></a>

## 6. 把局部控制信号接到 sram_1rw

[源码 L49–59](../../rtl/dcache_data_array.sv#L49-L59)

```systemverilog
sram_1rw #(
    .DEPTH(NUM_SETS), .DATA_WIDTH(CPU_DATA_WIDTH), .MASK_WIDTH(WORD_BYTES)
) u_data (
    .clk_i,
    .en_i    (read_word || write_word || read_line || write_line),
    .we_i    (write_word || write_line),
    .addr_i  (index),
    .wdata_i (write_line ? get_word(line_write_data_i, bank_t'(b)) : word_write_data_i),
    .wmask_i (write_line ? '1 : word_write_mask_i),
    .rdata_o (bank_data[w][b])
);
```

| SRAM 端口 | 连接逻辑 |
|---|---|
| `en_i` | 四个局部使能取或 |
| `we_i` | `write_word` 和 `write_line` 取或 |
| `addr_i` | 上述 `index` |
| `wdata_i` | 整行安装取本 Bank 的 Word，Store Hit 取 `word_write_data_i` |
| `wmask_i` | 整行安装固定 1111，Store Hit 使用上游字节掩码 |
| `rdata_o` | 接到 `bank_data[w][b]` |

地址选择有语法上的优先级。若两个访问真的撞在同一实例，低优先级访问会丢失。**Core 必须先授权，再拉高使能。** 这个模块没有 Ready 或请求队列。

`write_line` 为 1 时，`get_word(line_write_data_i, bank_t'(b))` 的 b 是生成常量。以 Bank 2 为例，综合时已经知道取 `[95:64]`。这里真正需要动态选择的是“取整行中的固定切片，还是取 CPU 的写数据”。对应一个 32 bit 的二选一 MUX。

每个实例后面紧跟一条断言。

[源码 L62–63](../../rtl/dcache_data_array.sv#L62-L63)

```systemverilog
assert property (@(posedge clk_i)
    $onehot0({read_word, write_word, read_line, write_line}));
```

`$onehot0` 允许空闲，也允许一个局部使能为 1。这条断言在两层生成循环内，一共展开 32 份。若仿真报告 `gen_way[2].gen_bank[3]`，就去看该实例的四个局部使能，不必先检查整片阵列。

<a id="victim"></a>

## 7. gen_victim 怎样从同一批读输出拼出旧行？

[源码 L68–70](../../rtl/dcache_data_array.sv#L68-L70)

```systemverilog
for (genvar b = 0; b < NUM_BANKS; b++) begin : gen_victim
    assign read_line_o[b*CPU_DATA_WIDTH +: CPU_DATA_WIDTH] = bank_data[victim_way_i][b];
end
```

```text
                       bank_data[4][8]
                        /            \
           每个 Way 选一个 Bank       每个 Bank 选一个 Way
              4 个 8 选 1               8 个 4 选 1
                     ↓                       ↓
             read_words_o[0:3]          read_line_o
                4 × 32 bit                256 bit
```

左边交给 S2 按命中 Way 最终选一个 Word。右边用于脏行写回。

这里 b 是展开常量，左边 Bank 2 固定接 `[95:64]`。右边 `victim_way_i` 在运行时选择 Way。P8 在 VICTIM_READ 一次读同一 Way、同一 Set 的 8 个 Bank。下一拍 WB_REQ 才有完整的旧行。在写请求被接收之前，须保持 Victim Way 和所有相关 SRAM 输出。

在循环里固定 b、动态选 Way，与 `read_words_o` 的选择方向正好相反。两组 MUX 只处理 SRAM 已有的输出，不会增加物理读端口。

[源码 L74–75](../../rtl/dcache_data_array.sv#L74-L75)

```systemverilog
assert property (@(posedge clk_i)
    (line_read_en_i || line_write_en_i) |-> !(word_read_en_i || word_write_en_i));
```

这里检查 V0 的全局策略。即使某一笔 Store 和整行访问恰好没有碰到同一实例，V0 也禁止流水线与整行操作并发。

<a id="conflict"></a>

## 8. 用两个地址检查 Bank 冲突

假设 S2 要把 A 写到 Way 2、Bank 2。

| S1 请求 | 同周期能否发起 | 原因 |
|---|---|---|
| Load `0x8000_00AC` | 能 | 同 Set，Bank 3 的全部读口都空闲 |
| Load `0x8000_00C8` | 不能 | 不同 Set，但 Bank 2 的四路读包含正在写的实例 |
| Store 任意地址 | 从 Data 端口看能 | S1 Store 仅读 Tag 和 Valid |

运行 `make wave TOP=dcache_data_array`。若 Word 错位，先比对上一拍 `word_read_bank_i` 和本拍 `s2_bank_i`。若写回整行错位，改看 `line_read_index_i`、`victim_way_i` 和下一拍 `read_line_o`。
