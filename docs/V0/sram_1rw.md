# P2 · 同步单端口 SRAM — `sram_1rw`

[目录](README.md) · [RTL](../../rtl/sram_1rw.sv) · [独立测试](../../testbench/tests/sram_1rw.cc) · `make test-sram`

## 1. 一个 SRAM 实例实现什么硬件？

```text
                     ┌────────────────────┐
addr_i ─────────────→│ 64 行存储阵列      │
wdata_i / wmask_i ──→│                    │
en_i / we_i ────────→│ 同步读，停用时保持 ├──→ rdata_o
                     └────────────────────┘
```

1RW 表示读写共用一个端口。每拍只能从空闲、读一个地址、写一个地址中选择一项。P5 和 P6 都使用这个模块。

## 2. 参数和接口

[源码 L2–14](../../rtl/sram_1rw.sv#L2-L14)

```systemverilog
module sram_1rw #(
    parameter int unsigned DEPTH      = 64,
    parameter int unsigned DATA_WIDTH = 32,
    parameter int unsigned MASK_WIDTH = 4
) (
    input  logic                     clk_i,
    input  logic                     en_i,
    input  logic                     we_i,
    input  logic [$clog2(DEPTH)-1:0] addr_i,
    input  logic [DATA_WIDTH-1:0]    wdata_i,
    input  logic [MASK_WIDTH-1:0]    wmask_i,
    output logic [DATA_WIDTH-1:0]    rdata_o
);
```

| 实例 | DEPTH | DATA_WIDTH | MASK_WIDTH | 一位掩码控制 |
|---|---:|---:|---:|---:|
| Tag | 64 | 21 | 1 | 整项 21 bit |
| Data Bank | 64 | 32 | 4 | 一个字节 |

`addr_i` 取 6 bit Set Index。`clk_i` 的上升沿采样 `en_i` 和 `we_i`。写时使用 `wdata_i` 和 `wmask_i`，读时关注沿后的 `rdata_o`。

| 上升沿采样的输入 | 该沿执行的操作 | 沿后的 `rdata_o` |
|---|---|---|
| `en_i=1, we_i=0` | 读 `mem[addr_i]` | 新读出的值 |
| `en_i=1, we_i=1` | 按掩码写入 | 当前实现保持旧值，调用方不依赖它 |
| `en_i=0` | 空闲 | 必须保持旧值 |

## 3. 数组、读写和保持

[源码 L15–16](../../rtl/sram_1rw.sv#L15-L16)

```systemverilog
localparam int unsigned LANE_WIDTH = DATA_WIDTH / MASK_WIDTH;
logic [DATA_WIDTH-1:0] mem [0:DEPTH-1];
```

`mem[5]` 表示第 5 行的完整数据。`mem[5][15:8]` 再选出其中一段。参数决定每次更新的段宽。

[源码 L19–31](../../rtl/sram_1rw.sv#L19-L31)

```systemverilog
always_ff @(posedge clk_i) begin
    if (en_i) begin
        if (we_i) begin
            for (int lane = 0; lane < MASK_WIDTH; lane++) begin
                if (wmask_i[lane])
                    mem[addr_i][lane*LANE_WIDTH +: LANE_WIDTH]
                        <= wdata_i[lane*LANE_WIDTH +: LANE_WIDTH];
            end
        end else begin
            rdata_o <= mem[addr_i];
        end
    end
end
```

从外往里读。`en_i` 决定是否访问，`we_i` 决定走写分支还是读分支。写分支里循环按掩码选择需要更新的段，没有被赋值的位保持原值。

在 Data SRAM 中，固定循环展开后得到 4 组字节写使能。若原值为 `0x12345678`，写数据为 `0x00AB0000`，掩码为 `0100`，只有位 [23:16] 更新，读回 `0x12AB5678`。循环不额外消耗 4 拍。

读分支只有 `rdata_o <= mem[addr_i]`。N 拍给出地址 A，拍末采样，N+1 拍就能使用 A 的数据。若 N+1 拍地址换成 B 但 `en_i=0`，下一拍仍然输出 A 的数据。这也是 [P6](dcache_data_array.md) 冻结流水线时依赖的行为。

## 4. 断言在检查什么？

[源码 L34–39](../../rtl/sram_1rw.sv#L34-L39)

```systemverilog
initial begin
    assert (DEPTH >= 2 && (DEPTH & (DEPTH - 1)) == 0);
    assert (DATA_WIDTH > 0 && MASK_WIDTH > 0 && DATA_WIDTH % MASK_WIDTH == 0);
end
// A stalled cache pipeline relies on disabled banks holding their output.
assert property (@(posedge clk_i) !en_i |=> $stable(rdata_o));
```

前两个立即断言检查深度为不小于 2 的二次幂、掩码能整分数据位宽。最后一条并发断言检查 N 拍禁用时，N+1 的读输出采样值与 N 相同。使用 `|=>` 才能观察到 N 拍末尾的更新结果。

存储内容和输出都没有复位初值。第一次有效读之前不要假定数据为零。测试先写满 64 个地址，Cache 则靠 [Valid](dcache_metadata.md) 屏蔽未安装的行。
