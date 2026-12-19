# V1 · dcache_miss_handler 如何让 S2 先完成

[RTL](../../rtl/dcache_miss_handler.sv) · [V0 的八状态 FSM](../V0/dcache_miss_handler.md) · [单测](../../testbench/tests/dcache_miss_handler.cc) · `make test-miss`

## 1. 要实现什么硬件

A 在等内存，晚到的 Store B 在 S2 命中。这时 A 的整行数据也到了。两笔都想写 Data、Metadata 和 PLRU。V1 让 B 先写，同时停止接收下一笔，让 A 得到明确的安装机会。

```text
Core.S1        ◄──── s1_block_o ───── Handler
Core.S2 Hit    ──── !hit_valid ─────► completion_grant_i
                                          │
                                          ▼
Controller 的 refill_q ─── 整行数据 ───► Handler ───► 阵列
                       ◄─ rd_resp_ready_o ─┘
```

L1 的注释从“独占阵列”改为“单个 MSHR”。V0 已经有请求寄存器、Victim 信息和八状态 FSM。V1 复用它们，只增加组合控制。`state_q != IDLE` 仍然表示这笔 Miss 尚未释放。

## 2. L7–15 · 两根新线和四类 Ready

[源码 L7–15](../../rtl/dcache_miss_handler.sv#L7-L15)

```systemverilog
input  logic      miss_valid_i,
output logic      miss_ready_o,
input  cpu_req_t  miss_req_i,
output logic      busy_o,
output logic      s1_block_o,
input  logic      completion_grant_i,
output logic      resp_valid_o,
input  logic      resp_ready_i,
output cpu_resp_t resp_o,
```

- L7–10 决定 S2 能否把一笔新 Miss 移交进来。
- **L11 输出**控制新请求能否进入 S1。它不会阻止已有的 S2 Hit 握手。
- **L12 输入**接 Core 的 `!hit_valid`，控制本模块能否接收将使它转入 RESP 的整行结果。名称中的 grant 表示许可。
- L13–15 送出 Miss 的 CPU 响应。`resp_ready_i` 接 CPU 的 Ready。

| 在哪里看 Ready | 谁产生 | Ready 为 1 时谁可以接收什么 |
|---|---|---|
| `miss_ready_o` | Handler | Handler 可以接收 S2 的新 Miss |
| `rd_resp_ready_o`、`wr_resp_ready_o` | Handler | Handler 可以接收 Controller 的整行响应 |
| `rready_o`、`bready_o` | Controller | Controller 可以接收 AXI 的 R beat 或 B 响应 |
| `resp_ready_i` | CPU | CPU 可以接收 Hit 或 Miss 响应 |

**“S2 Hit 拉低 Ready”指表中第二行的读 Ready，或出错时的写 Ready。** 到这一步 AXI 末拍数据可能早已被 Controller 接收。保持数据的是 [Controller 的 RD_RESP](../../rtl/axi4_line_controller.sv#L100-L126)，CPU 无需再等一次 AXI Burst。

<a id="pending"></a>
## 3. L57–69 · 哪一拍开始挡住新请求

[源码 L57–69](../../rtl/dcache_miss_handler.sv#L57-L69)

```systemverilog
// Stop new lookups as soon as a terminal response is offered. A hit
// already in S2 retires first, even if the CPU stalls for several cycles.
logic write_fault, completion_pending;
assign write_fault = state_q == WB_WAIT && wr_resp_valid_i && wr_resp_i.error;
assign completion_pending = write_fault || (state_q == REFILL_WAIT && rd_resp_valid_i);
assign s1_block_o = state_q == SELECT || state_q == VICTIM_READ ||
                    state_q == WB_REQ || state_q == RESP || completion_pending;

assign busy_o = state_q != IDLE;
assign miss_ready_o = rst_n_i && !busy_o;
assign resp_valid_o = rst_n_i && state_q == RESP;
assign resp_o = '{id: req_q.id, rdata: resp_data_q, error: error_q};
assign index_o = get_index(req_q.addr);
```

L57–59 说明仲裁顺序，并声明两个组合信号。L60–61 的判断可以从状态机的下一站推出来。

| 这拍收到的整行结果 | 握手后转到 | write_fault | completion_pending |
|---|---|---:|---:|
| WB_WAIT，写成功 | REFILL_REQ | 0 | 0 |
| WB_WAIT，写失败 | RESP | 1 | 1 |
| REFILL_WAIT，读成功 | RESP | 0 | 1 |
| REFILL_WAIT，读失败 | RESP | 0 | 1 |

L60 同时检查状态、Valid 和错误位。Valid 为 0 时载荷可能残留上一笔的错误值，不能据此封锁 S1。L61 不看读错误位，因为两种读结果都要返回 CPU。

L62–63 把以下五个原因接到或门上。只要一个成立，Core 的请求 Ready 就拉低。

| 条件 | 如果继续接受 S1 会怎样 |
|---|---|
| SELECT | Handler 在使用 Metadata 查询端口，S1 无法同时查询另一组的 Valid |
| VICTIM_READ | 旧行读要用一路的全部 Bank，新 Load 会与其中一个 Bank 冲突 |
| WB_REQ | 旧行仍靠 SRAM 读输出保持，新读可能破坏还未被接收的写回数据 |
| RESP | CPU 若反压，后来的请求下一拍可能与 Miss 同时要求返回 |
| completion_pending | 若不阻止新 Hit，连续请求可能让安装长期得不到许可，错误响应也可能与新 Hit 竞争 |

V1 在这些阶段统一挡住 Load 和 Store。WB_REQ 握手后 Controller 已经锁存旧行，进入 WB_WAIT 可以放行异组请求。REFILL_REQ 和尚无整行结果的 REFILL_WAIT 也允许查询。

L65–69 保持原语义。`busy_o=1` 与 `s1_block_o=0` 可以同时成立。`miss_ready_o` 仍为 0，允许查询的第二笔如果也 Miss，就留在 S2。

<a id="ready"></a>
## 4. L85–92 · 为什么读写 Ready 的条件不同

V0 L75–78

```systemverilog
assign wr_resp_ready_o = rst_n_i && state_q == WB_WAIT;
assign rd_req_valid_o = rst_n_i && state_q == REFILL_REQ;
assign rd_req_o = '{addr: get_line_addr(req_q.addr), id: '0};
assign rd_resp_ready_o = rst_n_i && state_q == REFILL_WAIT;
```

[源码 L85–92](../../rtl/dcache_miss_handler.sv#L85-L92)

```systemverilog
assign wr_resp_ready_o = rst_n_i && state_q == WB_WAIT &&
                         (!write_fault || completion_grant_i);
assign rd_req_valid_o = rst_n_i && state_q == REFILL_REQ;
assign rd_req_o = '{addr: get_line_addr(req_q.addr), id: '0};
assign rd_resp_ready_o = rst_n_i && state_q == REFILL_WAIT && completion_grant_i;

// Consume the controller's buffer directly on the successful refill edge.
assign install_o = rd_resp_ready_o && rd_resp_valid_i && !rd_resp_i.error;
```

L85–86 在 WB_WAIT 保留复位与状态判断，再加一组括号。代入具体数值最容易理解。

- 写成功，`write_fault=0`，括号内为 `1 || grant`，即使有 Hit 也能立刻开始准备读新行。
- 写失败，`write_fault=1`，括号内为 `0 || grant`。已有 Hit 没走，Controller 就在 WR_RESP 保持写错误。
- 写结果无效时 Ready 可以先为 1，双方仍要等 Valid 才算传输。

L87–88 的读请求仍使用保存的行首地址和 ID 0。L89 的整行读 Ready 对成功和失败统一要求授权。L92 只在**实际接收且无错误**的上升沿允许安装。

三个信号容易混淆。`completion_pending` 表示结果已到，`completion_grant_i` 表示 S2 允许处理，`install_o` 表示本拍确实写阵列。已有 Hit 时可能依次为 1、0、0，读出错且获许可时则为 1、1、0。

## 5. L125、L130 · FSM 和缓冲区必须同时前进

V0 L114–119

```systemverilog
WB_WAIT: if (wr_resp_valid_i) begin
    error_q <= wr_resp_i.error;
    state_q <= wr_resp_i.error ? RESP : REFILL_REQ;
end
REFILL_REQ: if (rd_req_ready_i) state_q <= REFILL_WAIT;
REFILL_WAIT: if (rd_resp_valid_i) begin
```

[源码 L123–136](../../rtl/dcache_miss_handler.sv#L123-L136)

```systemverilog
VICTIM_READ: state_q <= WB_REQ;
WB_REQ: if (wr_req_ready_i) state_q <= WB_WAIT;
WB_WAIT: if (wr_resp_valid_i && wr_resp_ready_o) begin
    error_q <= wr_resp_i.error;
    state_q <= wr_resp_i.error ? RESP : REFILL_REQ;
end
REFILL_REQ: if (rd_req_ready_i) state_q <= REFILL_WAIT;
REFILL_WAIT: if (rd_resp_valid_i && rd_resp_ready_o) begin
    error_q <= rd_resp_i.error;
    if (!req_q.write && !rd_resp_i.error)
        resp_data_q <= get_word(rd_resp_i.data, bank);
    state_q <= RESP;
end
RESP: if (resp_ready_i) state_q <= IDLE;
```

- L123–124 等旧行准备好，再等写请求握手。这里的 WB_REQ 状态本身保证写请求 Valid。
- **L125 新增 `&& wr_resp_ready_o`**。收到错误而尚未获准时，保持 WB_WAIT。L126–127 只在握手沿记录错误并选择下一状态。
- L129 在 REFILL_REQ 等待读请求被接收。它与 L130 的读**响应**使用两对不同的 Valid 和 Ready。
- **L130 新增 `&& rd_resp_ready_o`**。L131–134 只有握手后才记录结果、按需保存 Load Word 并进入 RESP。读成功的同一沿，L92 触发安装。
- L136 消费 CPU 响应才回 IDLE。安装完成后若 CPU 反压，状态停在 RESP，L89 的状态条件已经为假，绝不会重复安装。

假设只改 Ready 而沿用 V0 的 L119。Controller 提供数据，Handler 没授权，Ready 为 0。Handler 却只见 Valid 就跳到 RESP，阵列没有安装，Controller 还在等待接收。这就是同一次传输两端的状态机失去同步。

<a id="race"></a>
## 6. 一次 Store Hit 与 Refill 相遇的波形

A 读 Set 5 缺失。B 写 Set 6 命中。C 在入口等待。表中状态取该拍内的值，动作发生在拍末上升沿。读响应无错误。

| 拍 | A 状态 | B 的 Hit / CPU Ready | 整行 Valid / Ready | block | grant | 拍末动作 |
|---|---|---|---|---:|---:|---|
| N | REFILL_WAIT | 1 / 0 | 1 / 0 | 1 | 0 | 保持 B 和 A 的整行结果 |
| N+1 | REFILL_WAIT | 1 / 1 | 1 / 0 | 1 | 0 | B 写入并返回，C 仍被挡住 |
| N+2 | REFILL_WAIT | 0 / 1 | 1 / 1 | 1 | 1 | 安装 A，保存要返回的 Word |
| N+3 | RESP | 0 / 1 | 0 / 0 | 1 | 1 | A 返回，释放 MSHR |
| N+4 | IDLE | 0 / 1 | 0 / 0 | 0 | 1 | C 可进入 |

N+1 的 CPU Ready 已是 1，整行 Ready 仍是 0。B 要在这一沿用掉更新端口。若 B 换成第二笔 Miss，`hit_valid=0`，A 在 N 拍就能安装，B 等 A 释放后再移交。

## 7. L144–147 · 三条新增断言

[源码 L141–147](../../rtl/dcache_miss_handler.sv#L141-L147)

```systemverilog
`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (completion_pending && !completion_grant_i |=>
                     $stable(state_q) && !resp_valid_o);
    assert property (install_o |-> completion_grant_i && s1_block_o);
    assert property (resp_valid_o |-> s1_block_o && busy_o);
```

| 行 | 采样时刻与含义 |
|---|---|
| L144–145 | N 拍结果到了但没有许可。N+1 采样的 FSM 状态应与 N 相同，而且 Handler 尚未给出 CPU 响应。允许 N+1 拍重新获准并在拍末握手 |
| L146 | 安装当拍必须同时看到授权和 S1 阻塞。若 `s1_block_o` 只由 RESP 产生，这条检查会失败 |
| L147 | Miss 响应有效期间既要保护 MSHR，也要阻止新 S1 请求。CPU 反压多久就检查多久 |

L145 的 `resp_valid_o` 属于 Handler。此时 Core 的 CPU 响应仍然可能是 B。L158 只有版本注释变更，综合配置下处理未使用响应 ID 的逻辑保持原样。

[下一篇 · SRAM 读保持](sram_1rw.md) · [目录](README.md)
