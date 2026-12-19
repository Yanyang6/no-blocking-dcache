# V1 · dcache_core 如何放行后来的 Hit

[RTL](../../rtl/dcache_core.sv) · [V0 流水线讲解](../V0/dcache_core.md) · [Core 测试](../../testbench/tests/dcache_core.cc) · `make test-core`

## 1. 要实现什么硬件

假设 A（ID 3，Set 5）发生 Miss。内存还没有返回时，B（ID 7，Set 6）命中。我们要让 CPU 先拿到 B 的数据，同时保证 A 不丢失。

```text
CPU 请求 B ──► 准入逻辑 ─► S1 查阵列 ─► S2 寄存器 ─► Hit 响应 ─┐
                ▲                         │                  │
                │                      Miss 移交             ├─► MUX ─► CPU
                │                         ▼                  │
                └── 组号、Busy、阻塞 ── 单项 MSHR ─► Miss 响应 ─┘
                                         ▲
                              S2 没有 Hit 才允许结束 Miss
```

V0 已经有两处能保存请求的寄存器。A 移交后保存在 Handler 的 `req_q`，B 可以使用 Core 的 `s2_req_q`。V1 新增组号比较和控制逻辑，S2 仍然只有一个位置。若 B 也 Miss，就留在这里等 A。

## 2. 接口先看方向

Core 对 CPU、整行控制器的端口都不变。变化集中在 Core 与内部实例 `u_miss` 的连线。

| 信号 | 方向 | 问的是什么 |
|---|---|---|
| `miss_busy`、`miss_index` | Handler → Core | A 还占着 MSHR 吗？它保护哪个 Set？ |
| `s1_block`，新增 | Handler → Core | 本拍要禁止所有新的 S1 请求吗？ |
| `completion_grant_i`，新增 | Core → Handler | 本拍可以接受会结束 A 的整行响应吗？ |
| `miss_resp_valid` | Handler → Core | A 的 CPU 响应现在有效吗？ |

## 3. 按源码顺序读

### L1、L41 · 两根逻辑信号

[源码 L41–42](../../rtl/dcache_core.sv#L41-L42)

```systemverilog
logic s1_block, set_conflict;
logic miss_valid, miss_ready, miss_busy, miss_resp_valid;
```

L1 的注释概括了单 MSHR、按组阻塞的策略。L41 的 `s1_block` 由子模块输出驱动，`set_conflict` 由本模块比较地址产生。两者都没有跨拍保存状态。举例说，A 在等内存时，任何组都可以来尝试，此时前者为 0。若来的恰好是 Set 5，后者为 1。

<a id="response"></a>
### L66–72 · 哪一份数据可以送到 CPU

V0 L69–69

```systemverilog
assign resp_o = miss_busy ? miss_resp : hit_resp;
```

[源码 L66–72](../../rtl/dcache_core.sv#L66-L72)

```systemverilog
// A younger hit may return while the MSHR is busy. RESP excludes hits.
assign hit_resp = '{id: s2_req_q.id, rdata: s2_req_q.write ? '0 : words[hit_way],
                    error: 1'b0};
assign resp_valid_o = hit_valid || miss_resp_valid;
assign resp_o = miss_resp_valid ? miss_resp : hit_resp;
assign hit_fire = hit_valid && resp_ready_i;
assign store_fire = hit_fire && s2_req_q.write;
```

- L66–68 用 S2 的 ID 和命中 Word 构造 `hit_resp`。Store 返回 0。该路径沿用 V0。
- L69 的或门回答“有没有响应”。它没有选择载荷。
- **L70 改了 MUX 的选择信号。** A 等内存时 `miss_busy=1`，但 `miss_resp_valid=0`。B 命中使 L69 输出 1。若沿用 V0，CPU 会在有效响应中看到 A 的 ID 3，B 的 ID 7 就丢了。
- L71 的 `hit_fire` 直接用 CPU Ready。L72 再用写标志筛出 Store，控制 Data 写与 Dirty 更新。这里没有额外判断“Hit 被选中”，因为仲裁保证两个 Valid 互斥，L196 对此做检查。

| 当前拍 | miss_busy | hit_valid | miss_resp_valid | CPU 实际看到 |
|---|---:|---:|---:|---|
| A 等内存，B 命中 | 1 | 1 | 0 | B，ID 7 |
| A 成功安装，S2 空 | 1 | 0 | 0 | Valid 为 0，忽略载荷 |
| A 在 RESP | 1 | 0 | 1 | A，ID 3 |

<a id="admission"></a>
### L76–80 · 谁能在本拍进入 S1

V0 L76–76

```systemverilog
assign req_ready_o = rst_n_i && !miss_busy && (!s2_valid_q || hit_fire) && !bank_conflict;
```

[源码 L76–80](../../rtl/dcache_core.sv#L76-L80)

```systemverilog
assign bank_conflict = store_fire && req_valid_i && !req_i.write && s1_bank == s2_bank;
assign set_conflict = miss_busy && req_valid_i && s1_index == miss_index;
assign req_ready_o = rst_n_i && !s1_block && !set_conflict &&
                     (!s2_valid_q || hit_fire) && !bank_conflict;
assign s1_fire = req_valid_i && req_ready_o;
```

从最外层的 `&&` 开始看。所有限制都通过后，才轮到 CPU 和 Cache 握手。

| 行 | 电路及判断 |
|---|---|
| L76 | 保留原有 Bank 冲突逻辑。旧 Store 真正写入时，新 Load 需要同一列 Bank 的四个 SRAM，挡住新 Load |
| L77 | 比较两个 6 bit Index。`miss_busy` 排除已释放的旧地址，`req_valid_i` 排除无效输入。即使 Tag 不同，同组也要等 |
| L78 | 复位、Handler 暂停查询、同组冲突中的任何一项都能拉低 Ready。删去 V0 的全局 `!miss_busy` |
| L79 | 括号内两个条件满足一个即可，S2 为空或 Hit 本拍离开。括号外还要排除 Bank 冲突 |
| L80 | `s1_fire` 是真正接收事件，同时启动 SRAM 和上下文寄存器。不能拿它反过来计算 L77，否则 Ready 会依赖自己 |

**同组与同 Bank 是两种不同限制。** A 在 Set 5 等内存时，B 访问 Set 6，即使 Bank 号相同，也不会仅因此被 A 阻塞。若本拍还有一笔 S2 Store Hit 在写该 Bank，L76 仍会挡住 B。

### L82–92 · 为什么没有改 S2 寄存器

[源码 L82–92](../../rtl/dcache_core.sv#L82-L92)

```systemverilog
always_ff @(posedge clk_i) begin
    if (!rst_n_i) begin
        s2_valid_q <= 1'b0;
    end else if (s1_fire) begin
        s2_valid_q <= 1'b1;
        s2_req_q <= req_i;
        s2_way_valid_q <= valid_vec;
    end else if (hit_fire || (miss_valid && miss_ready)) begin
        s2_valid_q <= 1'b0;
    end
end
```

设 C 在 S2 判定 Miss，A 仍占着 MSHR。L79 使 `s1_fire=0`，C 无法 Hit，Handler 又令 `miss_ready=0`。装入和清空条件都不成立，C 保持。即使 A 本拍响应握手，旧状态仍为 RESP，C 要等到下一拍才能移交。

如果 A 安装时覆盖了 Tag 读输出，即使 `s2_req_q` 保持，C 也可能用错 Victim Tag。对应的硬件约定见 [SRAM 写周期检查](sram_1rw.md)。

<a id="metadata"></a>
### L128–134 · Metadata 必须跟着真正的查询者

V0 L129–129

```systemverilog
.query_index_i   (miss_busy ? miss_index : s1_index),
```

[源码 L128–134](../../rtl/dcache_core.sv#L128-L134)

```systemverilog
assign update_index = install ? miss_index : s2_index;
assign update_way = install ? victim_way : hit_way;
dcache_metadata u_metadata (
    .clk_i, .rst_n_i,
    .query_index_i   (s1_block ? miss_index : s1_index),
    .valid_o         (valid_vec),
    .dirty_o         (dirty_vec),
```

- L128–129 选择**更新**位置。安装写 A 的 Victim，其余有效更新来自 S2 Hit。安装与 Hit 互斥，所以一个更新端口足够。
- L130–132 选择**查询**位置。SELECT 时 `s1_block=1`，查 A 的组。B 能进入 S1 时 `s1_block=0`，查 B 的组。在其他阻塞周期，即使查询输出存在，也不会被 S1 锁存。
- L133–134 同时返回 Valid 和 Dirty。S1 只保存 Valid，SELECT 读取两者。

举个能看出错误的例子。A 在等 Set 5 的 Refill，Set 5 的 Valid 为 `0000`。B 要读 Set 6，实际有一路有效，Valid 为 `0001`，Way 0 的 Tag 匹配。如果 L132 仍由 `miss_busy` 选择，B 会得到 Set 6 的 Tag 和 Set 5 的 Valid。真 Hit 被误判为 Miss。

[PLRU 的查询](../../rtl/dcache_core.sv#L142-L149) 保留 `miss_index`。Hit 只更新访问路，选择 Victim 才读候选路。C 即使已经判 Miss，也会等到自己进入 SELECT 时才使用替换结果。

<a id="grant"></a>
### L151–161 · 两个方向的控制

[源码 L151–161](../../rtl/dcache_core.sv#L151-L161)

```systemverilog
dcache_miss_handler u_miss (
    .clk_i, .rst_n_i,
    .miss_valid_i    (miss_valid),
    .miss_ready_o    (miss_ready),
    .miss_req_i      (s2_req_q),
    .busy_o          (miss_busy),
    .s1_block_o      (s1_block),
    .completion_grant_i (!hit_valid),
    .resp_valid_o    (miss_resp_valid),
    .resp_ready_i    (resp_ready_i),
    .resp_o          (miss_resp),
```

L151–156 把 S2 请求交给 Handler。`miss_ready_o` 负责接收新 Miss，和完成旧 Miss 的授权各管一个方向。

L157 中，点号后是子模块输出，括号里的 `s1_block` 回到 L78、L132。L158 中，输入端口直接接组合表达式 `!hit_valid`。它控制 [Handler 的整行 Ready](dcache_miss_handler.md#ready)。L159–161 将最终的 Miss 响应送回 CPU 选择器。

| S2 情况 | `!hit_fire` | `!s2_valid_q` | 实际使用 `!hit_valid` |
|---|---:|---:|---:|
| 空闲 | 1 | 1 | 1 |
| Hit，CPU Ready | 0 | 0 | 0 |
| Hit，CPU 反压 | **1，过早** | 0 | 0 |
| 第二笔 Miss 等待 | 1 | **0，死锁** | 1 |

若用 `!hit_fire`，CPU 反压时 A 能进入 RESP。此时 S1 已被挡住，B 仍在 S2。危险在于 L70 会把输出从 B 换成 A，违反响应保持要求。随后 CPU 一次握手可能让 A、B 同时离开。

若用 `!s2_valid_q`，C 等 A 释放 MSHR，A 又等 C 清空 S2。两者都无法推进。

<a id="sva"></a>
### L180–196 · 用断言描述允许的并发

V0 这条断言必须删除，否则第一次正常的 Hit-under-Miss 就可能报错。

V0 L179–179

```systemverilog
assert property (miss_busy |-> !s2_valid_q && !req_ready_o);
```

[源码 L180–196](../../rtl/dcache_core.sv#L180-L196)

```systemverilog
`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (s2_valid_q |-> $onehot0(hit_vec));
    assert property (s1_block |-> !req_ready_o);
    assert property (s1_fire && miss_busy |-> s1_index != miss_index);
    assert property (s2_valid_q && miss_busy |-> s2_index != miss_index);
    assert property (install |-> !s1_fire && !hit_valid);
    assert property (miss_valid && !miss_ready |=>
                     miss_valid && $stable({s2_req_q, s2_way_valid_q}));
    assert property (miss_valid |-> !s1_fire);
    assert property (miss_valid && miss_ready |=> miss_busy && !s2_valid_q);
    assert property (bank_conflict |=> !s2_valid_q);
    assert property (hit_valid && !resp_ready_i |=>
                     s2_valid_q && $stable({s2_req_q, s2_way_valid_q}));
    assert property (resp_valid_o && !resp_ready_i |=> resp_valid_o && $stable(resp_o));
    assert property (!(hit_valid && miss_resp_valid));
```

L181 指定上升沿采样，L182 在复位期间禁用检查。`|->` 检查同一拍，`|=>` 检查下一拍。新增断言各自覆盖一个边界。

| 行 | 逐拍含义 |
|---|---|
| L184 | Handler 本拍禁止 S1，CPU 请求 Ready 必须为 0，即使 S2 为空 |
| L185 | 有 MSHR 时，每笔实际接收的请求必须属于其他 Set |
| L186 | 检查已经进入 S2 的请求与当前 MSHR 仍是不同组，覆盖冻结的每一拍 |
| L187 | 安装当拍不能接收新请求，S2 不能有 Hit。允许 S2 持有另一笔 Miss |
| L188–189 | Miss 未获接收时，下一拍仍须是 Miss，且请求和 Valid 快照与上一拍一致。连续等待时每拍都会重新触发 |

L190–196 沿用原检查。特别注意 L195 的对象是 CPU 实际看到的响应，L196 则防止两个源同时有效。L188 没有逐位检查所有 Tag，所以还要看 SRAM 的断言和冻结后写回旧地址的定向测试。

[下一篇 · Miss Handler](dcache_miss_handler.md) · [目录](README.md)
