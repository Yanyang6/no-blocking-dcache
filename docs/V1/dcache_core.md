# V1 · dcache_core

[源码](../../rtl/dcache_core.sv) · [目录](README.md)

V0 用 `miss_busy` 同时控制请求准入、Metadata 查询和响应选择。V1 允许 A 等待内存时 B 命中，这三处需要分别判断。

## 1. 新增信号与响应选择

[源码 L41](../../rtl/dcache_core.sv#L41)

```systemverilog
logic s1_block, set_conflict;
```

- `s1_block` 由 Miss Handler 产生，表示本拍暂停接收所有新请求。
- `set_conflict` 由 Core 产生，表示当前请求访问 MSHR 保护的组。

[源码 L70](../../rtl/dcache_core.sv#L70)

```systemverilog
// V0
assign resp_o = miss_busy ? miss_resp : hit_resp;
// V1
assign resp_o = miss_resp_valid ? miss_resp : hit_resp;
```

A 等内存时 `miss_busy=1`，但 `miss_resp_valid=0`。此时 B 命中，CPU 应收到 B 的 ID 和数据。沿用 V0 会错误选中 A。

## 2. S1 准入

[源码 L77–79](../../rtl/dcache_core.sv#L77-L79)

```systemverilog
assign set_conflict = miss_busy && req_valid_i && s1_index == miss_index;
assign req_ready_o = rst_n_i && !s1_block && !set_conflict &&
                     (!s2_valid_q || hit_fire) && !bank_conflict;
```

- L77 只在 MSHR 被占用且输入有效时比较组号。同组即阻塞，即使 Tag 不同。
- L78 将 V0 的 `!miss_busy` 拆成 `!s1_block && !set_conflict`。A 等待 Set 5 的 Refill 时，Set 6 的 B 可以进入。
- L79 保留 V0 的空间和 Bank 检查。若 B 也 Miss，S2 有效且 `hit_fire=0`，后续请求被挡住。MSHR 满时 B 无法移交，原寄存器自然保持。

## 3. Metadata 查询地址

[源码 L132](../../rtl/dcache_core.sv#L132)

```systemverilog
// V0
.query_index_i (miss_busy ? miss_index : s1_index),
// V1
.query_index_i (s1_block ? miss_index : s1_index),
```

SELECT 时查 A 的 Set 5。放行 B 时查 Set 6，否则 B 会拿 Set 5 的 Valid 判断 Set 6 的 Tag。PLRU 查询仍用 `miss_index`，因为 Hit 只更新 PLRU，选择 Victim 才需要查询。

## 4. 与 Miss Handler 的两根连线

[源码 L157–158](../../rtl/dcache_core.sv#L157-L158)

```systemverilog
.s1_block_o         (s1_block),
.completion_grant_i (!hit_valid),
```

L157 挡住新请求，L158 让已有 S2 Hit 优先完成。两个容易写错的条件如下。

| 授权条件 | 后果 |
|---|---|
| `!hit_fire` | CPU 反压时仍允许 A 进入 RESP，B 的响应会被覆盖 |
| `!s2_valid_q` | B 作为第二笔 Miss 等待时，A 也无法完成，形成死锁 |
| `!hit_valid` | Hit 期间等待，S2 为空或持有第二笔 Miss 时允许 A 完成 |

## 5. 替换 V0 的全局互斥断言

[源码 L184–189](../../rtl/dcache_core.sv#L184-L189)

```systemverilog
assert property (s1_block |-> !req_ready_o);
assert property (s1_fire && miss_busy |-> s1_index != miss_index);
assert property (s2_valid_q && miss_busy |-> s2_index != miss_index);
assert property (install |-> !s1_fire && !hit_valid);
assert property (miss_valid && !miss_ready |=>
                 miss_valid && $stable({s2_req_q, s2_way_valid_q}));
```

V0 要求 MSHR 忙时 S2 为空，这会误报合法的 Hit-under-Miss。V1 分开检查。

- L184 要求阻塞生效当拍就拉低请求 Ready。
- L185–186 分别检查新接收的请求和 S2 中的请求都与 MSHR 异组。
- L187 禁止安装和新查询或 S2 Hit 同拍发生，允许第二笔 Miss 等待。
- L188–189 若本拍 Miss 未能移交，下一拍仍须是 Miss，且请求和 Valid 快照保持。
