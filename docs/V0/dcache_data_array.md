# P6 · 分 Bank 的数据阵列 — `dcache_data_array`

[目录](README.md) · [RTL](../../rtl/dcache_data_array.sv) · [独立测试](../../testbench/tests/dcache_data_array.cc) · `make test-data`

读这个模块时，最有用的办法是**先盯住一个 SRAM 实例，逐项决定它本拍是否工作、用哪个地址、写哪些字节，再看 32 个读输出怎样拼起来**。

## 1. 找到存储位置

先看 Way 2。每列是一个 [64 × 32 bit SRAM](sram_1rw.md)，每格是一个 32 bit Word。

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

```systemverilog
word_t bank_data [0:NUM_WAYS-1][0:NUM_BANKS-1];
```

`bank_data[w][b]` 接的是第 w 路第 b 个 SRAM 的 `rdata_o`。这里只有 32 份输出，共 1024 bit。8 KiB 存在各实例内部的 `mem` 中。不同 Bank 上次读取的 Set 可能不同，不能随时把 8 个输出当成同一条行。

## 2. 四种请求如何落到一个 1RW 端口？

两层 `genvar` 循环展开 4 × 8 个实例。以固定的 `w=2, b=2` 为例，先看四个局部使能。

| 局部信号 | 除全局使能外的条件 | 操作覆盖范围 |
|---|---|---|
| `read_word` | 读 Bank 等于 2 | 目标 Bank 的全部 4 路 |
| `write_word` | 写 Way 和 Bank 均为 2 | 单个 SRAM |
| `read_line` | Victim Way 等于 2 | 目标 Way 的全部 8 个 Bank |
| `write_line` | Victim Way 等于 2 | 目标 Way 的全部 8 个 Bank |

`read_line`、`write_line` 定义在外层，因为同一 Way 内 8 个 Bank 的判断相同。`read_word` 不检查 Way，S1 还不知道哪一路会命中。`write_word` 同时检查 Way 和 Bank，S2 此时已经知道命中结果。

```systemverilog
assign index = write_line ? line_write_index_i :
               read_line  ? line_read_index_i  :
               write_word ? word_write_index_i : word_read_index_i;
```

四个来源各有自己的 Set Index。每个实例单独选地址，所以一个 Bank 能写 Set 5，另一个 Bank 同时读 Set 6。没有任何访问时，默认地址仍接到读地址，但 `en_i=0`，SRAM 不会读取。

| SRAM 端口 | 连接逻辑 |
|---|---|
| `en_i` | 四个局部使能取或 |
| `we_i` | `write_word` 和 `write_line` 取或 |
| `addr_i` | 上述 `index` |
| `wdata_i` | 整行安装取本 Bank 的 Word，Store Hit 取 `word_write_data_i` |
| `wmask_i` | 整行安装固定 1111，Store Hit 使用上游字节掩码 |
| `rdata_o` | 接到 `bank_data[w][b]` |

地址选择有语法上的优先级。若两个访问真的撞在同一实例，低优先级访问会丢失。**Core 必须先授权，再拉高使能。** 这个模块没有 Ready 或请求队列。

## 3. 为什么读口需要两个 Bank 号？

```systemverilog
assign read_words_o[w] = bank_data[w][s2_bank_i];
```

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

## 4. 从相同输出中读一个 Word 或整行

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

```systemverilog
assign read_line_o[b*CPU_DATA_WIDTH +: CPU_DATA_WIDTH] = bank_data[victim_way_i][b];
```

这里 b 是展开常量，左边 Bank 2 固定接 `[95:64]`。右边 `victim_way_i` 在运行时选择 Way。P8 在 VICTIM_READ 一次读同一 Way、同一 Set 的 8 个 Bank。下一拍 WB_REQ 才有完整的旧行。在写请求被接收之前，须保持 Victim Way 和所有相关 SRAM 输出。

反方向安装时，`get_word(line_write_data_i, bank_t'(b))` 的 b 也是常量，因此取出本 Bank 的 32 bit 只需固定切片。若是 Store Miss，[P8](dcache_miss_handler.md) 已经把目标字节合入行内，所有 Bank 此时都要全字节写。

## 5. 看波形排查端口冲突

假设 S2 要把 A 写到 Way 2、Bank 2。

| S1 请求 | 同周期能否发起 | 原因 |
|---|---|---|
| Load `0x8000_00AC` | 能 | 同 Set，Bank 3 的全部读口都空闲 |
| Load `0x8000_00C8` | 不能 | 不同 Set，但 Bank 2 的四路读包含正在写的实例 |
| Store 任意地址 | 从 Data 端口看能 | S1 Store 仅读 Tag 和 Valid |

两处断言的职责不同。每个实例的 `$onehot0` 检查四种局部访问最多一种有效。模块末尾的断言要求 V0 整行访问与流水线访问互斥。前者来自端口数，后者来自 Blocking 策略。

运行 `make wave TOP=dcache_data_array`。若 Word 错位，先比对上一拍 `word_read_bank_i` 和本拍 `s2_bank_i`。若写回整行错位，改看 `line_read_index_i`、`victim_way_i` 和下一拍 `read_line_o`。
