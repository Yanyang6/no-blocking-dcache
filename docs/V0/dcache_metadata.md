# P4 · Valid 与 Dirty — `dcache_metadata`

[目录](README.md) · [RTL](../../rtl/dcache_metadata.sv) · [独立测试](../../testbench/tests/dcache_metadata.cc) · `make test-metadata`

每条 Cache Line 有一个 Valid 和一个 Dirty，分别回答“这条行可否命中”和“替换前是否需要写回”。两个数组各占 64 × 4 bit。

```systemverilog
logic [NUM_WAYS-1:0] valid_q [0:NUM_SETS-1];
assign valid_o = valid_q[query_index_i];
```

`valid_q[5]` 是 Set 5 的 4 位向量，`valid_q[5][2]` 是其中 Way 2 的有效位。查询是组合逻辑。写端口用独立的 `update_index_i` 和 `update_way_i`，所以 S1 可以查 Set 8，S2 同时更新 Set 5。

## 状态在哪个时钟沿改变？

| 条件，按 RTL 优先级 | Valid | Dirty |
|---|---|---|
| `!rst_n_i` | 全部清零 | 全部清零 |
| `install_i` | 指定行置 1 | 指定行写入 `install_dirty_i` |
| `store_hit_i` | 保持 | 指定行置 1 |
| 无更新 | 保持 | 保持 |

`'{default: '0}` 给每个 Set 的 4 位向量都填零。正常写入只改一个 Way。尤其要注意，**Load 安装必须主动写 Dirty=0**，否则新行会继承被替换行的脏位。

## 为什么不在 S1 一起锁存 Dirty？

假设 Set 5 的 Way 2 有效且干净，Store A 和后续 Load B 访问同组不同 Bank。

| 周期 | 发生的事 | Way 2 的 Dirty |
|---|---|---|
| N | S2 完成 Store A，S1 接收 Load B | 沿前仍为 0 |
| N+1 | Load B 进入 S2，若 Miss 则移交 | 已为 1 |
| N+2 | P8 在 SELECT 重新查询 Set 5 | 读到 1 |

若 N 拍末尾同时锁存 Dirty，B 带走的会是旧值。Store Hit 不改 Valid，所以 B 可以在 S1 锁存 Valid。这个快照由未来的 Core 保存，Metadata 自身只提供组合查询。

## 三条断言各抓哪种错误？

- `!(install_i && store_hit_i)` 防止两个来源同时写入。即使有 `else if`，冲突也会导致低优先级操作丢失。
- `store_hit_i |-> valid_q[update_index_i][update_way_i]` 检查写入前的目标行已经有效，不能用查询端口的组号替代更新组号。
- `(dirty_o & ~valid_o) == '0` 检查当前查询组。例如 Valid=1101、Dirty=0111，结果为 0010，说明 Way 1 无效却置脏。
