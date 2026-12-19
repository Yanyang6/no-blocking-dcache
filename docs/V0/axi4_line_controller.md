# P7 · 整行事务与 AXI4 — `axi4_line_controller`

[目录](README.md) · [RTL](../../rtl/axi4_line_controller.sv) · [独立测试](../../testbench/tests/axi4_line_controller.cc) · `make test-axi`

[接口](#ports) · [读 FSM](#read) · [写 FSM](#write) · [B 响应](#response) · [断言](#sva)

## 1. 这个模块实现什么硬件？

一条 Cache Line 有 256 bit，AXI 数据通道每次传 32 bit。读方向需要把 8 拍数据放进一条行，写方向需要把一条行依次送出 8 拍。

```text
                       P8 Miss Handler
                   读请求 ↓ ↑ 读响应       写请求 ↓ ↑ 写响应
             ┌─────────────────────────────────────────┐
             │             全局请求准入                 │
             │                                         │
             │   读 FSM + 3 bit 计数器   写 FSM + 3 bit 计数器
             │   rd_q   地址和 ID       wr_q   地址、ID、整行
             │   refill_q  256 bit      aw_done_q / w_done_q
             │   rd_error_q             wr_error_q      │
             └─────┬────────↑───────────┬─────┬────↑───┘
                   AR       R           AW    W    B
                   ↓        │            ↓    ↓    │
                             AXI Slave
```

| 支持的操作 | 起点 | 完成条件 |
|---|---|---|
| 读整行 | 接收地址和 ID | 8 拍数据拼好，上游取走整行响应 |
| 写整行 | 接收地址、ID 和全部数据 | 地址和数据都送完，收到 B，上游取走写响应 |

两个 FSM 可以各自描述读写时序。V0 用一个全局条件限制最多一笔事务在途。**内部请求握手、AXI 传输完成、上游取走结果是三个不同的时钟沿。**

<a id="ports"></a>

## 2. 先分清接口的两侧

### 2.1 面向 P8 的整行接口

[源码 L8–19](../../rtl/axi4_line_controller.sv#L8-L19)

```systemverilog
input  logic          rd_req_valid_i,
output logic          rd_req_ready_o,
input  line_rd_req_t  rd_req_i,
output logic          rd_resp_valid_o,
input  logic          rd_resp_ready_i,
output line_rd_resp_t rd_resp_o,
input  logic          wr_req_valid_i,
output logic          wr_req_ready_o,
input  line_wr_req_t  wr_req_i,
output logic          wr_resp_valid_o,
input  logic          wr_resp_ready_i,
output line_wr_resp_t wr_resp_o,
```

站在控制器这一侧，`_i` 是输入，`_o` 是输出。每三根信号组成一个通道。请求的 Valid 由 P8 提供，响应的 Valid 由 P7 提供。一次传输发生在对应 Valid 和 Ready 同时为 1 的上升沿。

| 通道 | 方向 | [Payload 字段](dcache_pkg.md) | 反压时谁保持 |
|---|---|---|---|
| `rd_req` | P8 → P7 | addr、id | P8 |
| `rd_resp` | P7 → P8 | data、id、error | P7 的读缓冲 |
| `wr_req` | P8 → P7 | addr、id、data | P8 配合 Data SRAM |
| `wr_resp` | P7 → P8 | id、error | P7 的写响应寄存器 |

### 2.2 面向下游的五个 AXI 通道

[源码 L21–63](../../rtl/axi4_line_controller.sv#L21-L63) 中有两组方向相反的握手。读下表时注意 Ready 始终由接收方驱动。

| 通道 | P7 输出 | P7 输入 | 一条行的成功握手次数 |
|---|---|---|---:|
| AR | `arvalid_o`、`araddr_o`、`arid_o` 和属性 | `arready_i` | 1 |
| R | `rready_o` | `rvalid_i`、`rdata_i`、`rid_i`、`rresp_i`、`rlast_i` | 8 |
| AW | `awvalid_o`、`awaddr_o`、`awid_o` 和属性 | `awready_i` | 1 |
| W | `wvalid_o`、`wdata_o`、`wstrb_o`、`wlast_o` | `wready_i` | 8 |
| B | `bready_o` | `bvalid_i`、`bid_i`、`bresp_i` | 1 |

`clk_i` 的上升沿更新状态。`rst_n_i` 低时两个 FSM 同步回到空闲，组合输出也用它屏蔽握手。以下逐段看控制器如何把四个整行通道翻译成五个 AXI 通道。

## 3. 两个 FSM 如何限制为一笔在途？

[源码 L65–74](../../rtl/axi4_line_controller.sv#L65-L74)

```systemverilog
typedef enum logic [1:0] {RD_IDLE, SEND_AR, RECEIVE_R, RD_RESP} read_state_t;
typedef enum logic [1:0] {WR_IDLE, SEND, WAIT_B, WR_RESP} write_state_t;
read_state_t rd_state_q;
write_state_t wr_state_q;

localparam beat_t LAST_BEAT = beat_t'(AXI_BEATS - 1);
logic idle;
assign idle = rst_n_i && rd_state_q == RD_IDLE && wr_state_q == WR_IDLE;
assign wr_req_ready_o = idle;
assign rd_req_ready_o = idle && !wr_req_valid_i;
```

两种枚举各有四个状态，各用 2 bit。`LAST_BEAT` 是从 0 开始的末拍编号，即 7。

这里只有一个组合条件 `idle`。任一 FSM 离开空闲态，两个请求通道都不能接收新事务。读写同时有效时只接收写请求，读方继续保持请求。即便 AXI 已经完成，RD_RESP 或 WR_RESP 也会占用控制器。响应握手的下一拍才重新开放请求。

读握手将行首地址和 ID 存入 `rd_q`。写握手将地址、ID 和完整数据存入 `wr_q`。这个寄存器中的 `data` 字段就是 Write Data Buffer，因而 P8 在握手后可以释放旧行读输出。

### 为什么每行 8 拍，LEN 却是 7？

[源码 L77–84](../../rtl/axi4_line_controller.sv#L77-L84)

```systemverilog
assign arlen_o    = 8'(AXI_BEATS - 1);
assign arsize_o   = 3'($clog2(AXI_STRB_WIDTH));
assign arburst_o  = 2'b01;
assign arlock_o   = 1'b0;
assign arcache_o  = 4'b0010;
assign arprot_o   = '0;
assign arqos_o    = '0;
assign arregion_o = '0;
```

| 地址通道字段 | V0 值 | 含义 |
|---|---|---|
| ADDR | 低 5 位为 0 | 上游交付对齐地址，断言检查 |
| LEN | 7 | 编码为拍数减一 |
| SIZE | 2 | 每拍 2² = 4 B |
| BURST | 01 | INCR，地址依次增加 4 B |
| ID | 请求中的 3 bit ID | P8 固定发 0，控制器单测也用其他 ID |

例如读取 `0x8000_00A0`，只提交一次 AR。第 0、2、7 拍分别对应 `0x8000_00A0`、`0x8000_00A8`、`0x8000_00BC`。

`8'(...)` 和 `3'(...)` 分别限定输出位宽。LOCK 为 0，CACHE 取 `0010`，PROT、QOS、REGION 固定为 0。[L85–92](../../rtl/axi4_line_controller.sv#L85-L92) 直接复用这些常量驱动 AW 属性。AR 和 AW 各自有地址寄存器与独立握手。

<a id="read"></a>

## 4. 读通道，先接线再看寄存器更新

```text
RD_IDLE ──读请求握手──→ SEND_AR ──AR 握手──→ RECEIVE_R
   ↑                                            │
   └──────整行响应握手──── RD_RESP ←──最后一拍 R 握手──┘
```

### 4.1 四份状态各保存什么？

[源码 L95–104](../../rtl/axi4_line_controller.sv#L95-L104)

```systemverilog
line_rd_req_t rd_q;
line_t refill_q;
beat_t rd_beat_q;
logic rd_error_q;
assign arvalid_o = rst_n_i && rd_state_q == SEND_AR;
assign araddr_o = rd_q.addr;
assign arid_o = rd_q.id;
assign rready_o = rst_n_i && rd_state_q == RECEIVE_R;
assign rd_resp_valid_o = rst_n_i && rd_state_q == RD_RESP;
assign rd_resp_o = '{data: refill_q, id: rd_q.id, error: rd_error_q};
```

- `rd_q` 是地址和 ID 的快照，直接驱动 ARADDR 和 ARID。
- `refill_q` 是 256 bit 行缓冲，`rd_beat_q` 指向下一次要写的 32 bit 位置。
- `rd_error_q` 记住本次 Burst 是否已有错误。最后一行用字段名组装响应，没有额外复制一份行数据。
- 三个带 `rst_n_i` 的条件分别让 SEND_AR、RECEIVE_R 和 RD_RESP 驱动各自的握手信号。

### 4.2 接收请求和发送地址

[源码 L106–119](../../rtl/axi4_line_controller.sv#L106-L119)

```systemverilog
always_ff @(posedge clk_i) begin
    if (!rst_n_i) begin
        rd_state_q <= RD_IDLE;
        rd_beat_q <= '0;
        rd_error_q <= 1'b0;
    end else begin
        unique case (rd_state_q)
            RD_IDLE: if (rd_req_valid_i && rd_req_ready_o) begin
                rd_q <= rd_req_i;
                rd_beat_q <= '0;
                rd_error_q <= 1'b0;
                rd_state_q <= SEND_AR;
            end
            SEND_AR: if (arready_i) rd_state_q <= RECEIVE_R;
```

复位清控制状态即可。新事务开始时把 `rd_req_i` 整体锁存，并再次清空计数和错误。这里不必清空 256 bit 数据，完整的读事务会逐段覆盖它。

SEND_AR 只检查 `arready_i`，因为处于该状态且复位已释放时，`arvalid_o` 一定为 1。下游没准备好时，状态和 `rd_q` 都保持，地址不会跟着上游的新请求改变。

### 4.3 一拍 R 数据落到哪一段？

[源码 L120–126](../../rtl/axi4_line_controller.sv#L120-L126)

```systemverilog
RECEIVE_R: if (rvalid_i) begin
    refill_q[rd_beat_q*AXI_DATA_WIDTH +: AXI_DATA_WIDTH] <= rdata_i;
    rd_error_q <= rd_error_q || rresp_i != 2'b00;
    if (rlast_i) rd_state_q <= RD_RESP;
    else rd_beat_q <= rd_beat_q + 1'b1;
end
RD_RESP: if (rd_resp_ready_i) rd_state_q <= RD_IDLE;
```

在 RECEIVE_R 内，`rready_o` 一直为 1，所以 `if (rvalid_i)` 等价于检查握手。若以后要主动暂停接收，这个条件也必须跟着修改。

计数器表示**下一笔有效 R 数据应该放到的位置**。第 2 拍对应 [95:64]。如果这一拍等了三个周期，计数器也停在 2，后续数据不会错位。读错误通过或运算一直保留，没有因后来收到 OKAY 而清零。

| 当前状态 | R 输入 | 该拍末尾的动作 |
|---|---|---|
| RECEIVE_R，计数 6 | RVALID=0 | 保持 |
| RECEIVE_R，计数 6 | 有效，OKAY | 写 [223:192]，计数变成 7 |
| RECEIVE_R，计数 7 | 有效，RLAST=1，SLVERR | 写 [255:224]，置错误，转 RD_RESP |
| RD_RESP | 上游尚未就绪 | 保持整行及错误，不接收下一笔请求 |

最后一拍与错误位在同一沿更新。到 RD_RESP 时新值均已可见，所以最后一拍出错也不会漏报。任何一拍出错都要收完 Burst，由 [P8](dcache_miss_handler.md) 禁止安装。

RD_RESP 只等待内部 Ready。上游尚未取走这一行时，P7 不会覆盖它，即使 AXI 侧已经空闲。

<a id="write"></a>

## 5. 写通道，为什么 AW 和 W 能共用一个 SEND？

AW 和 W 各自握手。假设下游要先看到 WVALID 才拉高 AWREADY，如果上游等 AW 握手后才发 W，双方都会等下去。这里在进入 SEND 前就已锁存完整行，因此可以同时提出两种请求。

```text
WR_IDLE → SEND ──── AW 和最后一个 W 都已握手 ───→ WAIT_B
   ↑                                                 │
   └────────── 上游写响应握手 ── WR_RESP ←── B 握手 ────┘
```

### 5.1 地址和数据分别如何保持？

[源码 L132–145](../../rtl/axi4_line_controller.sv#L132-L145)

```systemverilog
line_wr_req_t wr_q;
beat_t wr_beat_q;
logic aw_done_q, w_done_q, wr_error_q;
logic aw_fire, w_fire, last_fire;
assign awvalid_o = rst_n_i && wr_state_q == SEND && !aw_done_q;
assign awaddr_o = wr_q.addr;
assign awid_o = wr_q.id;
assign wvalid_o = rst_n_i && wr_state_q == SEND && !w_done_q;
assign wdata_o = wr_q.data[wr_beat_q*AXI_DATA_WIDTH +: AXI_DATA_WIDTH];
assign wstrb_o = '1;
assign wlast_o = wr_beat_q == LAST_BEAT;
assign bready_o = rst_n_i && wr_state_q == WAIT_B;
assign wr_resp_valid_o = rst_n_i && wr_state_q == WR_RESP;
assign wr_resp_o = '{id: wr_q.id, error: wr_error_q};
```

- `wr_q` 连地址、ID 和数据一起锁存，整个 SEND 期间不变。地址发完后 `aw_done_q=1`，只撤销 AWVALID。
- WDATA 用 `wr_beat_q` 从 8 个 Word 中选 1 个。WSTRB 全 1，因为写回的是完整的旧行。CPU Store 的部分字节掩码已在 Cache 内处理。
- `wlast_o` 只比较编号，达到 7 就为 1。它没有与 WVALID 相与，所以波形中不能单独把它当作“已传完”。
- BREADY 只在 WAIT_B 有效。WR_RESP 则把原写 ID 和保存的错误位送回 P8。

### 5.2 区分当前动作与过去的完成记录

[源码 L146–148](../../rtl/axi4_line_controller.sv#L146-L148)

```systemverilog
assign aw_fire = awvalid_o && awready_i;
assign w_fire = wvalid_o && wready_i;
assign last_fire = w_fire && wlast_o;
```

| 信号 | 它回答的问题 |
|---|---|
| `aw_done_q` | 之前是否已经送出地址？ |
| `w_done_q` | 之前是否已经送完 8 拍？ |
| `aw_fire` | 地址这拍是否被接收？ |
| `last_fire` | 最后一拍数据这拍是否被接收？ |

### 5.3 从空闲到 SEND

[源码 L159–166](../../rtl/axi4_line_controller.sv#L159-L166)

```systemverilog
WR_IDLE: if (wr_req_valid_i && wr_req_ready_o) begin
    wr_q <= wr_req_i;
    wr_beat_q <= '0;
    aw_done_q <= 1'b0;
    w_done_q <= 1'b0;
    wr_error_q <= 1'b0;
    wr_state_q <= SEND;
end
```

复位时控制位清零。上次事务可能已经把两个 done 都置 1，因此每笔新写请求都要重新清零。拍末锁存完整行后，下一拍两路 Valid 可以同时拉高。

### 5.4 怎样在最后一次握手时立即进入 WAIT_B？

[源码 L167–179](../../rtl/axi4_line_controller.sv#L167-L179)

```systemverilog
SEND: begin
    if (aw_fire) aw_done_q <= 1'b1;
    if (last_fire) w_done_q <= 1'b1;
    else if (w_fire) wr_beat_q <= wr_beat_q + 1'b1;
    // Include handshakes at this edge, not just registered flags.
    if ((aw_done_q || aw_fire) && (w_done_q || last_fire))
        wr_state_q <= WAIT_B;
end
WAIT_B: if (bvalid_i) begin
    wr_error_q <= bresp_i != 2'b00;
    wr_state_q <= WR_RESP;
end
WR_RESP: if (wr_resp_ready_i) wr_state_q <= WR_IDLE;
```

`aw_fire` 只置地址完成位。`last_fire` 置数据完成位，普通的 `w_fire` 则推进计数器。WREADY 为 0 时这两个数据事件都不会发生，WDATA 和 WLAST 因此保持。

只看两个 done 会多等一拍，因为非阻塞赋值更新的新值在下一拍才可见。只看两个 fire 又要求两路恰好同时完成。把各自的历史和当前握手取或，三种完成顺序都能处理。

### 5.5 先送完数据，再送地址

假设 WREADY 一直为 1，AWREADY 直到第 9 拍才拉高。表中编号从进入 SEND 开始。

| 拍 | AWVALID / AWREADY | WVALID / WLAST | 动作 |
|---|---|---|---|
| 0～6 | 1 / 0 | 1 / 0 | 送出 D0～D6，地址保持 |
| 7 | 1 / 0 | 1 / 1 | D7 被接收，置 `w_done_q` |
| 8 | 1 / 0 | 0 / 忽略 | 不重复发送 D7 |
| 9 | 1 / 1 | 0 / 忽略 | `aw_fire` 和 `w_done_q` 同时成立 |
| 10 | 0 / 忽略 | 0 / 忽略 | WAIT_B 拉高 BREADY |

若 D7 遭遇反压，计数停在 7，WDATA、WSTRB 和 WLAST 必须保持。反过来，看到 WLAST 为 1 不能单独判断完成，因为发送完后计数器仍可能为 7。应看 `wvalid_o && wready_i && wlast_o`。

<a id="response"></a>

## 6. B 握手之后谁还在等？

WAIT_B 收到 B 后记录 `bresp_i != 0`，转入 WR_RESP。此时才向上游交付本笔写回的结果。P8 只有收到成功的内部写响应才会发起读请求。

注意波形里的两个不同 Ready，`bready_o` 表示 P7 愿意接收 AXI 写响应，`wr_resp_ready_i` 表示 P8 愿意接收整行写结果。

<a id="sva"></a>

## 7. 按断言定位故障

[源码 L184–197](../../rtl/axi4_line_controller.sv#L184-L197) 先统一指定上升沿采样和低有效复位禁用条件，后面各条断言直接写检查内容。

| 检查对象 | 断言如何读 |
|---|---|
| 两个状态机 | 至少一方处于 IDLE。允许两方都空闲 |
| 地址 | AR 或 AW 有效时已经按行对齐，即使 Ready 为 0 也必须正确 |
| 反压 | AR、AW、W 及内部响应若等待接收，下一拍必须继续有效，相关载荷不变 |
| 返回通道 | R 握手时校验 ID、RLAST 位置。B 握手时校验 ID 和两路完成标志 |

- **访问错误**。非 OKAY 响应通过 Error 位上报。读侧累积 8 拍，写侧只看一次 B。
- **协议违规**。RID、BID 错误或 RLAST 位置不对会触发 SVA。读状态机用 RLAST 结束接收，断言用计数器交叉检查。当前实现依赖下游遵守协议，未实现错误 RLAST 的硬件恢复。
- **没有进展**。运行 `make wave TOP=axi4_line_controller`。先看 `rd_state_q`、`wr_state_q`。卡在 SEND 就看两个 done，卡在 RESP 就看对应的内部 Ready。

[C++ AXI 从机](../../testbench/include/axi_memory.h) 将 AW 和 W 分开接收，能强制先收地址、先收完数据或同拍完成。独立测试故意让整行响应等待 3 拍，检查缓冲区在这段时间是否仍归旧事务所有。
