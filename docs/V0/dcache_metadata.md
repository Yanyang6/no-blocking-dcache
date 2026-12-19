# P4 · Valid 与 Dirty — `dcache_metadata`

[目录](README.md) · [RTL](../../rtl/dcache_metadata.sv) · [独立测试](../../testbench/tests/dcache_metadata.cc) · `make test-metadata`

## 1. 这个模块存什么，支持哪些操作？

每组有 4 个 Valid 和 4 个 Dirty，各 64 组，共 512 bit。Valid 决定一条行能否命中，Dirty 参与判断替换时是否需要写回。

```text
                  64 组，每组 4 位
query_index_i ─┬→ valid_q ─→ valid_o
               └→ dirty_q ─→ dirty_o
                    ↑
        update_index_i + update_way_i
          安装写两位，Store Hit 只置脏
```

一拍可以组合查询一组，同时在拍末更新另一组的一个 Way。V0 规定 Store Hit 和安装两种更新互斥。

## 2. 模块接口

[源码 L4–15](../../rtl/dcache_metadata.sv#L4-L15)

```systemverilog
input  logic                clk_i,
input  logic                rst_n_i,
input  index_t              query_index_i,
output logic [NUM_WAYS-1:0] valid_o,
output logic [NUM_WAYS-1:0] dirty_o,

// V0: Store Hit and Refill Install share one write port.
input  index_t              update_index_i,
input  way_t                update_way_i,
input  logic                store_hit_i,
input  logic                install_i,
input  logic                install_dirty_i
```

| 端口组 | 谁使用 | 怎么读 |
|---|---|---|
| `clk_i`、`rst_n_i` | 时序控制 | 上升沿同步复位，低有效 |
| `query_index_i`、`valid_o`、`dirty_o` | S1 或 P8 SELECT | 输入 6 bit 组号，同时返回两组 4 bit 向量 |
| `update_index_i`、`update_way_i` | S2 或 P8 | 确定本次写入的一个位置 |
| `store_hit_i` | S2 | 只在 Store Hit 真正完成时拉高 |
| `install_i`、`install_dirty_i` | P8 | 成功安装时拉高前者，后者提供新 Dirty 值 |

## 3. 组合查询为什么没有 read_en？

[源码 L17–21](../../rtl/dcache_metadata.sv#L17-L21)

```systemverilog
logic [NUM_WAYS-1:0] valid_q [0:NUM_SETS-1];
logic [NUM_WAYS-1:0] dirty_q [0:NUM_SETS-1];

assign valid_o = valid_q[query_index_i];
assign dirty_o = dirty_q[query_index_i];
```

`valid_q[5]` 是 Set 5 的 4 位向量，`valid_q[5][2]` 是其中 Way 2 的有效位。查询是组合逻辑。写端口用独立的 `update_index_i` 和 `update_way_i`，所以 S1 可以查 Set 8，S2 同时更新 Set 5。

这是两套寄存器选择逻辑。改变组号就能选择另一组，不需要像 SRAM 那样发起同步读取。是否采纳当前值由上游决定。

## 4. 同一个写端口怎样处理两种更新？

[源码 L23–33](../../rtl/dcache_metadata.sv#L23-L33)

```systemverilog
always_ff @(posedge clk_i) begin
    if (!rst_n_i) begin
        valid_q <= '{default: '0};
        dirty_q <= '{default: '0};
    end else if (install_i) begin
        valid_q[update_index_i][update_way_i] <= 1'b1;
        dirty_q[update_index_i][update_way_i] <= install_dirty_i;
    end else if (store_hit_i) begin
        dirty_q[update_index_i][update_way_i] <= 1'b1;
    end
end
```

| 条件，按 RTL 优先级 | Valid | Dirty |
|---|---|---|
| `!rst_n_i` | 全部清零 | 全部清零 |
| `install_i` | 指定行置 1 | 指定行写入 `install_dirty_i` |
| `store_hit_i` | 保持 | 指定行置 1 |
| 无更新 | 保持 | 保持 |

`'{default: '0}` 给每个 Set 的 4 位向量都填零。正常写入只改一个 Way。尤其要注意，**Load 安装必须主动写 Dirty=0**，否则新行会继承被替换行的脏位。

## 5. 三条断言各防什么错误？

[源码 L36–41](../../rtl/dcache_metadata.sv#L36-L41)

```systemverilog
assert property (@(posedge clk_i) disable iff (!rst_n_i)
    !(install_i && store_hit_i));
assert property (@(posedge clk_i) disable iff (!rst_n_i)
    store_hit_i |-> valid_q[update_index_i][update_way_i]);
assert property (@(posedge clk_i) disable iff (!rst_n_i)
    (dirty_o & ~valid_o) == '0);
```

- `!(install_i && store_hit_i)` 防止两个来源同时写入。即使有 `else if`，冲突也会导致低优先级操作丢失。
- `store_hit_i |-> valid_q[update_index_i][update_way_i]` 检查写入前的目标行已经有效，不能用查询端口的组号替代更新组号。
- `(dirty_o & ~valid_o) == '0` 检查当前查询组。例如 Valid=1101、Dirty=0111，结果为 0010，说明 Way 1 无效却置脏。

## 6. 为什么不在 S1 一起锁存 Dirty？

假设 Set 5 的 Way 2 有效且干净，Store A 和后续 Load B 访问同组不同 Bank。

| 周期 | 发生的事 | Way 2 的 Dirty |
|---|---|---|
| N | S2 完成 Store A，S1 接收 Load B | 沿前仍为 0 |
| N+1 | Load B 进入 S2，若 Miss 则移交 | 已为 1 |
| N+2 | P8 在 SELECT 重新查询 Set 5 | 读到 1 |

若 N 拍末尾同时锁存 Dirty，B 带走的会是旧值。Store Hit 不改 Valid，所以 B 可以在 S1 锁存 Valid。这个快照由未来的 Core 保存，Metadata 自身只提供组合查询。
