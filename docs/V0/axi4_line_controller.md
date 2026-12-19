# P7 · 整行事务与 AXI4 — `axi4_line_controller`

[目录](README.md) · [RTL](../../rtl/axi4_line_controller.sv) · [独立测试](../../testbench/tests/axi4_line_controller.cc) · `make test-axi`

P7 的上游交付一条 256 bit Cache Line，下游每次传 32 bit。调试时先区分三件事，**上游请求被接收、AXI 传输完成、上游取走结果**。这三件事发生在不同的时钟沿。

```text
P8 读请求 → rd_q → AR → R × 8 → refill_q → 整行读响应
P8 写请求 → wr_q ┬→ AW ──────┐
                 └→ W × 8 ───┴→ B → 写响应
```

## 1. 两个 FSM 如何限制为一笔在途？

```systemverilog
assign idle = rst_n_i && rd_state_q == RD_IDLE && wr_state_q == WR_IDLE;
assign wr_req_ready_o = idle;
assign rd_req_ready_o = idle && !wr_req_valid_i;
```

这里只有一个组合条件 `idle`。任一 FSM 离开空闲态，两个请求通道都不能接收新事务。读写同时有效时只接收写请求，读方继续保持请求。即便 AXI 已经完成，RD_RESP 或 WR_RESP 也会占用控制器。响应握手的下一拍才重新开放请求。

读握手将行首地址和 ID 存入 `rd_q`。写握手将地址、ID 和完整数据存入 `wr_q`。这个寄存器中的 `data` 字段就是 Write Data Buffer，因而 P8 在握手后可以释放旧行读输出。

| 地址通道字段 | V0 值 | 含义 |
|---|---|---|
| ADDR | 低 5 位为 0 | 上游交付对齐地址，断言检查 |
| LEN | 7 | 编码为拍数减一 |
| SIZE | 2 | 每拍 2² = 4 B |
| BURST | 01 | INCR，地址依次增加 4 B |
| ID | 请求中的 3 bit ID | P8 固定发 0，控制器单测也用其他 ID |

例如读取 `0x8000_00A0`，只提交一次 AR。第 0、2、7 拍分别对应 `0x8000_00A0`、`0x8000_00A8`、`0x8000_00BC`。

## 2. 读通道怎样拼出完整一行？

```text
RD_IDLE ──读请求握手──→ SEND_AR ──AR 握手──→ RECEIVE_R
   ↑                                            │
   └──────整行响应握手──── RD_RESP ←──最后一拍 R 握手──┘
```

- **SEND_AR** 持续拉高 `arvalid_o`。地址和 ID 来自 `rd_q`，即使上游已换请求，AR 反压期间它们也不会变。
- **RECEIVE_R** 始终拉高 `rready_o`，因为已经为整行预留空间。该状态下代码只判断 `rvalid_i` 就够了。若以后增加接收反压，计数和写缓冲条件也要改为完整握手。
- **RD_RESP** 持续输出 `refill_q`、保存的 ID 和累计错误，直到 `rd_resp_ready_i` 为 1。

```systemverilog
refill_q[rd_beat_q*AXI_DATA_WIDTH +: AXI_DATA_WIDTH] <= rdata_i;
rd_error_q <= rd_error_q || rresp_i != 2'b00;
```

计数器表示**下一笔有效 R 数据应该放到的位置**。第 2 拍对应 [95:64]。如果这一拍等了三个周期，计数器也停在 2，后续数据不会错位。读错误通过或运算一直保留，没有因后来收到 OKAY 而清零。

| 当前状态 | R 输入 | 该拍末尾的动作 |
|---|---|---|
| RECEIVE_R，计数 6 | RVALID=0 | 保持 |
| RECEIVE_R，计数 6 | 有效，OKAY | 写 [223:192]，计数变成 7 |
| RECEIVE_R，计数 7 | 有效，RLAST=1，SLVERR | 写 [255:224]，置错误，转 RD_RESP |
| RD_RESP | 上游尚未就绪 | 保持整行及错误，不接收下一笔请求 |

最后一拍与错误位在同一沿更新。到 RD_RESP 时新值均已可见，所以最后一拍出错也不会漏报。任何一拍出错都要收完 Burst，由 [P8](dcache_miss_handler.md) 禁止安装。

## 3. 写通道为何只用一个 SEND 状态？

AW 和 W 各自握手。假设下游要先看到 WVALID 才拉高 AWREADY，如果上游等 AW 握手后才发 W，双方都会等下去。这里在进入 SEND 前就已锁存完整行，因此可以同时提出两种请求。

```text
WR_IDLE → SEND ──── AW 和最后一个 W 都已握手 ───→ WAIT_B
   ↑                                                 │
   └────────── 上游写响应握手 ── WR_RESP ←── B 握手 ────┘
```

| 信号 | 它回答的问题 |
|---|---|
| `aw_done_q` | 之前是否已经送出地址？ |
| `w_done_q` | 之前是否已经送完 8 拍？ |
| `aw_fire` | 地址这拍是否被接收？ |
| `last_fire` | 最后一拍数据这拍是否被接收？ |

```systemverilog
if ((aw_done_q || aw_fire) && (w_done_q || last_fire))
    wr_state_q <= WAIT_B;
```

只看两个 done 会多等一拍，因为非阻塞赋值更新的新值在下一拍才可见。只看两个 fire 又要求两路恰好同时完成。把各自的历史和当前握手取或，三种完成顺序都能处理。

### 先送完数据，再送地址

假设 WREADY 一直为 1，AWREADY 直到第 9 拍才拉高。表中编号从进入 SEND 开始。

| 拍 | AWVALID / AWREADY | WVALID / WLAST | 动作 |
|---|---|---|---|
| 0～6 | 1 / 0 | 1 / 0 | 送出 D0～D6，地址保持 |
| 7 | 1 / 0 | 1 / 1 | D7 被接收，置 `w_done_q` |
| 8 | 1 / 0 | 0 / 忽略 | 不重复发送 D7 |
| 9 | 1 / 1 | 0 / 忽略 | `aw_fire` 和 `w_done_q` 同时成立 |
| 10 | 0 / 忽略 | 0 / 忽略 | WAIT_B 拉高 BREADY |

若 D7 遭遇反压，计数停在 7，WDATA、WSTRB 和 WLAST 必须保持。反过来，看到 WLAST 为 1 不能单独判断完成，因为发送完后计数器仍可能为 7。应看 `wvalid_o && wready_i && wlast_o`。

## 4. B 握手之后谁还在等？

WAIT_B 收到 B 后记录 `bresp_i != 0`，转入 WR_RESP。此时才向上游交付本笔写回的结果。P8 只有收到成功的内部写响应才会发起读请求。

注意波形里的两个不同 Ready，`bready_o` 表示 P7 愿意接收 AXI 写响应，`wr_resp_ready_i` 表示 P8 愿意接收整行写结果。

## 5. 错误应该在哪一层查？

- **访问错误**。非 OKAY 响应通过 Error 位上报。读侧累积 8 拍，写侧只看一次 B。
- **协议违规**。RID、BID 错误或 RLAST 位置不对会触发 SVA。读状态机用 RLAST 结束接收，断言用计数器交叉检查。当前实现依赖下游遵守协议，未实现错误 RLAST 的硬件恢复。
- **没有进展**。运行 `make wave TOP=axi4_line_controller`。先看 `rd_state_q`、`wr_state_q`。卡在 SEND 就看两个 done，卡在 RESP 就看对应的内部 Ready。

[C++ AXI 从机](../../testbench/include/axi_memory.h) 将 AW 和 W 分开接收，能强制先收地址、先收完数据或同拍完成。独立测试故意让整行响应等待 3 拍，检查缓冲区在这段时间是否仍归旧事务所有。
