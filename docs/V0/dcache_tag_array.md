# P5 · Tag 阵列 — `dcache_tag_array`

[目录](README.md) · [RTL](../../rtl/dcache_tag_array.sv) · [独立测试](../../testbench/tests/dcache_tag_array.cc) · `make test-tag`

## 1. 先看硬件结构和支持的操作

Tag Array 用 4 个 [1RW SRAM](sram_1rw.md) 保存 4 路标签。每个实例深度 64、宽度 21 bit。读时还不知道命中哪一路，因此一次取出同组的 4 个 Tag。写时已经确定 Victim，只更新一路。

```text
                       read_index_i = 5
              ┌──────────┬──────────┬──────────┐
             Way 0      Way 1      Way 2      Way 3
              ↓          ↓          ↓          ↓
read_tags_o  [0]        [1]        [2]        [3]     各 21 bit
```

同一拍可以读 4 个不同的 SRAM，但每个实例只接收一个地址。安装新行时目标 Way 的 SRAM 正在写入，因此必须暂停并行读。

## 2. 读写接口

[源码 L2–14](../../rtl/dcache_tag_array.sv#L2-L14)

```systemverilog
module dcache_tag_array
    import dcache_pkg::*;
(
    input  logic   clk_i,
    input  logic   read_en_i,
    input  index_t read_index_i,
    output tag_t   read_tags_o [0:NUM_WAYS-1],

    input  logic   write_en_i,
    input  index_t write_index_i,
    input  way_t   write_way_i,
    input  tag_t   write_tag_i
);
```

| 操作 | 上游提供 | 模块行为 |
|---|---|---|
| S1 查询 | `read_en_i` 和 `read_index_i` | 拍末读对应 Set，下一拍 4 个 Tag 可用 |
| Refill 安装 | `write_en_i`、`write_index_i`、`write_way_i`、`write_tag_i` | 上升沿将 21 bit 新 Tag 写入指定位置 |
| 空闲 | 两个使能都为 0 | 保持之前的读输出 |

展开类型后相当于 `output logic [20:0] read_tags_o [0:3]`。名字右边是 4 个独立元素，左边是每个元素的位宽。类似 Chisel 的 `Output(Vec(4, UInt(21.W)))`。

`read_tags_o[2]` 取 Way 2 的完整 Tag，`read_tags_o[2][5]` 再取其中的 bit 5。数组下标 2 表示 Way，Set 已由 SRAM 行地址选定。

## 3. 同一行代码怎样产生四份写使能？

[源码 L15–17](../../rtl/dcache_tag_array.sv#L15-L17)

```systemverilog
for (genvar w = 0; w < NUM_WAYS; w++) begin : gen_way
    logic write_way;
    assign write_way = write_en_i && write_way_i == way_t'(w);
```

展开后有 4 个独立的 `write_way` 信号。`way_t'(w)` 将常量转成 2 bit。对 `gen_way[2]` 来说，比较条件就是 `write_way_i == 2'd2`。

例如 `write_en_i=1`、`write_way_i=2'b10`，实例 0、1、2、3 分别得到 0、0、1、0。四个同名局部信号分属四个 `gen_way[w]` 层次，相互独立。

## 4. 跟着一个实例看端口连接

[源码 L19–29](../../rtl/dcache_tag_array.sv#L19-L29)

```systemverilog
sram_1rw #(
    .DEPTH(NUM_SETS), .DATA_WIDTH(TAG_WIDTH), .MASK_WIDTH(1)
) u_tag (
    .clk_i,
    .en_i    (read_en_i || write_way),
    .we_i    (write_way),
    .addr_i  (write_way ? write_index_i : read_index_i),
    .wdata_i (write_tag_i),
    .wmask_i (1'b1),
    .rdata_o (read_tags_o[w])
);
```

- 参数把 SRAM 配成 64 行，每行 21 bit，只有一个写入段。`.clk_i` 是 `.clk_i(clk_i)` 的简写。
- `.en_i` 看到全局读或本路写才激活。`.we_i` 只接本路写使能，不能直接接全局写使能。
- `.addr_i` 在写入时选择安装组号，其余时间选择读组号。空闲时使能为 0，地址变化不会更新输出。
- 四路共用 `write_tag_i`，只有目标路会写入。`.rdata_o` 分别接到各自的输出数组元素。

| 操作 | Way 2 的 en | we | 使用的地址 |
|---|---:|---:|---|
| 读任意 Set | 1 | 0 | `read_index_i` |
| 安装到 Way 2 | 1 | 1 | `write_index_i` |
| 安装到其他 Way 或空闲 | 0 | 0 | 忽略 |

`.wmask_i(1'b1)` 对应唯一的 21 bit 写入段。写入时整个 Tag 一起改变。由于读会使用全部 4 路，任何写都会与并发读争用一个 1RW 端口，断言禁止同时拉高两个使能。

## 5. 追踪一次读取和后续 Miss

Load 或 Store 访问 `0x8000_00A8`，S1 发起 Set 5 的同步读。S2 用 `0x100000` 与 4 个输出分别比较，再由各路 Valid 过滤。Tag Array 本身不产生 Hit Vector。

如果全部未命中，V0 必须在该拍禁止下一次 Tag 读取。[P8 的 SELECT](dcache_miss_handler.md) 还要从保留的 4 个输出中选择旧 Tag 来构造写回地址。若波形里写回地址高位出错，先查 Miss 移交后 `read_en_i` 是否被错误拉高。
