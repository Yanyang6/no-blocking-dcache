# P8 · 一次 Miss 的完整生命周期 — `dcache_miss_handler`

[目录](README.md) · [RTL](../../rtl/dcache_miss_handler.sv) · [独立测试](../../testbench/tests/dcache_miss_handler.cc) · `make test-miss`

[接口](#ports) · [选 Victim](#victim) · [安装](#install) · [状态机](#fsm) · [Store 算例](#store) · [逐拍追踪](#timing)

## 1. 一次 Miss 需要哪些硬件？

S2 判断出 Miss 后，要把请求交给一块能独立工作很多拍的硬件。它要记住请求内容，找出旧行，决定是否写回，取回新行，最后给 CPU 一次响应。

```text
                     S2 Miss
                        ↓
             req_q 保存原始 CPU 请求
                        │
          ┌─────────────┴─────────────┐
          ↓                           ↓
   组号、Tag、Bank             写数据和字节掩码
          ↓                           │
   Victim 选择 → 旧行读出 → P7 写回    │
          │                           ↓
          └→ P7 读新行 ──→ 256 bit 字节合并 → 阵列安装
                    └────→ 选择 32 bit Word → CPU 响应
```

8 状态 FSM 决定上面哪条路径本拍有效。P8 只保存请求、替换信息和响应。整行旧数据来自 P6 的同步读输出，新数据来自 P7 的 Refill Buffer。

| 请求与旧行 | 写回 | 读新行后做什么 | 成功响应 |
|---|---|---|---|
| Load，旧行无效或干净 | 跳过 | 原样安装，Dirty=0 | 目标 Word |
| Load，旧行有效且脏 | 先写回 | 原样安装，Dirty=0 | 目标 Word |
| Store，旧行无效或干净 | 跳过 | 合并字节再安装，Dirty=1 | 数据为 0 |
| Store，旧行有效且脏 | 先写回 | 合并字节再安装，Dirty=1 | 数据为 0 |

<a id="ports"></a>

## 2. 四组接口怎样连接？

### 2.1 流水线与 CPU 响应

[源码 L5–13](../../rtl/dcache_miss_handler.sv#L5-L13)

```systemverilog
input  logic      clk_i,
input  logic      rst_n_i,
input  logic      miss_valid_i,
output logic      miss_ready_o,
input  cpu_req_t  miss_req_i,
output logic      busy_o,
output logic      resp_valid_o,
input  logic      resp_ready_i,
output cpu_resp_t resp_o,
```

`miss_valid_i && miss_ready_o` 表示 P8 接管了这笔请求，S2 可以释放上下文。`resp_valid_o && resp_ready_i` 表示 CPU 最终取走结果。两个事件之间 `busy_o` 持续有效。V0 由 Core 根据它停止接收新 CPU 请求。

### 2.2 选旧行与读旧数据

[源码 L16–23](../../rtl/dcache_miss_handler.sv#L16-L23)

```systemverilog
output index_t index_o,
input  tag_t   tags_i [0:NUM_WAYS-1],
input  logic [NUM_WAYS-1:0] valid_i,
input  logic [NUM_WAYS-1:0] dirty_i,
input  way_t   candidate_way_i,
output way_t   victim_way_o,
output logic   line_read_en_o,
input  line_t  victim_data_i,
```

- `index_o` 是 6 bit Set 编号，送给 Metadata、PLRU 和 Data Array。
- `tags_i` 是 4 个 21 bit 旧 Tag，来自 S2 留下的同步读结果。`valid_i`、`dirty_i` 和 `candidate_way_i` 来自当前组的组合查询。
- `victim_way_o` 是已锁存的 2 bit 目标 Way。`line_read_en_o` 只拉高一拍，下一拍从 `victim_data_i` 取回 256 bit 旧行。

### 2.3 安装新行

[源码 L26–29](../../rtl/dcache_miss_handler.sv#L26-L29)

```systemverilog
output logic   install_o,
output tag_t   install_tag_o,
output line_t  install_data_o,
output logic   install_dirty_o,
```

`install_o` 是所有阵列共同的写入许可。`index_o` 和 `victim_way_o` 决定位置，另外三个输出给出新 Tag、整行数据和 Dirty。Valid 由 [Metadata](dcache_metadata.md) 在安装时置 1，PLRU 记录这次访问。

### 2.4 与 AXI4 Controller 交互

[源码 L31–42](../../rtl/dcache_miss_handler.sv#L31-L42)

```systemverilog
output logic          rd_req_valid_o,
input  logic          rd_req_ready_i,
output line_rd_req_t  rd_req_o,
input  logic          rd_resp_valid_i,
output logic          rd_resp_ready_o,
input  line_rd_resp_t rd_resp_i,
output logic          wr_req_valid_o,
input  logic          wr_req_ready_i,
output line_wr_req_t  wr_req_o,
input  logic          wr_resp_valid_i,
output logic          wr_resp_ready_o,
input  line_wr_resp_t wr_resp_i
```

这里有四个独立握手，即读请求、读响应、写请求、写响应。P8 发请求、收响应，方向正好与 [P7](axi4_line_controller.md) 相反。`wr_req_ready_i` 只说明写数据能被接管，`wr_resp_valid_i` 才表示下游写结果可取。P8 不需要看 WLAST 或计算 Beat 编号。

## 3. 哪些信号需要跨周期保存？

[源码 L44–53](../../rtl/dcache_miss_handler.sv#L44-L53)

```systemverilog
typedef enum logic [2:0] {
    IDLE, SELECT, VICTIM_READ, WB_REQ, WB_WAIT, REFILL_REQ, REFILL_WAIT, RESP
} state_t;
state_t state_q;
cpu_req_t req_q;
way_t selected_way, victim_way_q;
tag_t victim_tag_q;
word_t resp_data_q;
logic error_q;
bank_t bank;
```

`state_t` 用 3 bit 编码 8 个状态。注意 `selected_way` 是本拍选择逻辑的结果，`victim_way_q` 才是能跨拍保存的寄存器。`bank` 是从已保存的地址中拆出来的组合信号。

| 信息 | 谁负责保持 | 使用到什么时候 |
|---|---|---|
| CPU ID、地址、读写类型、数据、掩码 | `req_q` | CPU 响应握手 |
| 4 路旧 Tag | [Tag SRAM 的读输出](dcache_tag_array.md) | SELECT 结束 |
| 旧 Way 和旧 Tag | `victim_way_q`、`victim_tag_q` | 选定后保持，供后续读行、写回和安装 |
| 256 bit 脏行 | [Data SRAM](dcache_data_array.md) → P7 的 `wr_q.data` | 从 WB_REQ 握手开始由 P7 接管 |
| 256 bit 新行 | P7 的 `refill_q` | 整行读响应握手 |
| 返回 Word 和错误 | `resp_data_q`、`error_q` | CPU 响应握手 |

### 请求接收和响应有效信号

[源码 L55–60](../../rtl/dcache_miss_handler.sv#L55-L60)

```systemverilog
assign busy_o = state_q != IDLE;
assign miss_ready_o = rst_n_i && !busy_o;
assign resp_valid_o = rst_n_i && state_q == RESP;
assign resp_o = '{id: req_q.id, rdata: resp_data_q, error: error_q};
assign index_o = get_index(req_q.addr);
assign bank = get_bank(req_q.addr);
```

只有 IDLE 能接收请求，只有 RESP 对外给出有效结果。`req_q.id` 一直保留，所以 CPU ID 不需要从 AXI ID 恢复。`index_o` 和 `bank` 都来自同一份地址快照。

这里有个集成时容易漏掉的周期。S2 发现 Miss **当拍**，状态仍是 IDLE，`busy_o` 尚未拉高。若 Core 只靠 Busy 禁止新请求，下一笔 S1 可能覆盖旧 Tag。V0 还需要用 S2 当拍的 Miss 结果阻塞 S1。

<a id="victim"></a>

## 4. 怎样找到最终 Victim？

[源码 L63–68](../../rtl/dcache_miss_handler.sv#L63-L68)

```systemverilog
always_comb begin
    selected_way = candidate_way_i;
    for (int w = NUM_WAYS-1; w >= 0; w--) begin
        if (!valid_i[w]) selected_way = way_t'(w);
    end
end
```

先采用 [PLRU](dcache_plru.md) 候选。组合块中使用阻塞赋值，后满足的条件覆盖前面的结果。假设 `valid_i=4'b1010`，无效的是 Way 2 和 Way 0。循环先选 2，后选 0，最终得到 0。`w` 用有符号 int，减到 −1 才能退出。

比如候选 Way 是 3，但 Way 0 无效。这时 `selected_way=0`，无需理会 Way 3 是否为脏行。只有最终选中位置的 Valid 和 Dirty 能决定要不要写回。

## 5. 从状态译码出写回和填充请求

[源码 L70–78](../../rtl/dcache_miss_handler.sv#L70-L78)

```systemverilog
assign victim_way_o = victim_way_q;
assign line_read_en_o = rst_n_i && state_q == VICTIM_READ;
assign wr_req_valid_o = rst_n_i && state_q == WB_REQ;
assign wr_req_o = '{addr: {victim_tag_q, index_o, {OFFSET_WIDTH{1'b0}}},
                    id: '0, data: victim_data_i};
assign wr_resp_ready_o = rst_n_i && state_q == WB_WAIT;
assign rd_req_valid_o = rst_n_i && state_q == REFILL_REQ;
assign rd_req_o = '{addr: get_line_addr(req_q.addr), id: '0};
assign rd_resp_ready_o = rst_n_i && state_q == REFILL_WAIT;
```

- `VICTIM_READ` 只读一次 Data Array，随后 `WB_REQ` 持续提供写请求。`WB_WAIT` 单独接收写结果。
- 写回地址从高到低拼接 **旧 Tag、当前 Set、5 个零**。最内层的 `{OFFSET_WIDTH{1'b0}}` 是重复拼接。`data` 直接取 Data SRAM 输出。
- `REFILL_REQ` 用原请求地址清除低 5 位得到**新行地址**。两类请求的整行 ID 都固定为 0。
- `REFILL_WAIT` 中 Ready 始终有效。原因是 V0 已经独占阵列，收到完整数据就能在拍末安装。

<a id="install"></a>

## 6. 一条新行怎样同时服务 Load 和 Store？

[源码 L81–90](../../rtl/dcache_miss_handler.sv#L81-L90)

```systemverilog
assign install_o = rd_resp_ready_o && rd_resp_valid_i && !rd_resp_i.error;
assign install_tag_o = get_tag(req_q.addr);
assign install_dirty_o = req_q.write;
always_comb begin
    install_data_o = rd_resp_i.data;
    for (int lane = 0; lane < WORD_BYTES; lane++) begin
        if (req_q.write && req_q.wstrb[lane])
            install_data_o[bank*CPU_DATA_WIDTH + lane*8 +: 8] = req_q.wdata[lane*8 +: 8];
    end
end
```

`install_o` 是交给 Core 的一次写入许可。Core 需要用同一个脉冲写 Data、Tag、Valid、Dirty，并更新 PLRU。P8 没有单独的安装 Ready，依赖 V0 全局阻塞保证这拍阵列可用。仅看见 `install_data_o` 有数据不能触发写入。

`install_tag_o` 取请求 Tag，`install_dirty_o` 直接使用请求的 write 位。组合块第一句让整行默认等于下游数据。之后每个被选中的字节覆盖默认值，因此其余字节都有明确来源。

```text
bank × 32     找到目标 Word 在行内的起点
lane × 8      找到目标字节在 Word 内的起点
+: 8          从两者之和开始，只替换 8 bit
```

这里 `lane` 是可展开的循环变量，`bank` 由本次请求决定。与 [P6 固定 Bank 的整行拆分](dcache_data_array.md) 相比，P8 需要根据运行时 Bank 号选择修改位置。

<a id="fsm"></a>

## 7. 对着时序块走完 8 个状态

```text
IDLE → SELECT ──── 无效或干净 ──────────────────┐
           │                                     ↓
           └→ VICTIM_READ → WB_REQ → WB_WAIT → REFILL_REQ
                                         │       ↓
                                      写错误  REFILL_WAIT
                                         │       │
                                         └→ RESP ←┘
                                              │ CPU 握手
                                              ↓
                                             IDLE
```

### 7.1 IDLE 与 SELECT

[源码 L92–111](../../rtl/dcache_miss_handler.sv#L92-L111)

```systemverilog
always_ff @(posedge clk_i) begin
    if (!rst_n_i) begin
        state_q <= IDLE;
        error_q <= 1'b0;
    end else begin
        unique case (state_q)
            IDLE: if (miss_valid_i) begin
                req_q <= miss_req_i;
                error_q <= 1'b0;
                resp_data_q <= '0;
                state_q <= SELECT;
            end
            SELECT: begin
                victim_way_q <= selected_way;
                victim_tag_q <= tags_i[selected_way];
                if (valid_i[selected_way] && dirty_i[selected_way])
                    state_q <= VICTIM_READ;
                else
                    state_q <= REFILL_REQ;
            end
```

IDLE 且复位已释放时，`miss_ready_o=1`。握手沿将整个 `cpu_req_t` 保存进 `req_q`，清除上次错误和响应数据。下一拍进入 SELECT，`busy_o=1`。CPU 后续即使改变请求地址也不会影响本笔处理。

SELECT 沿上同时更新 `victim_way_q` 与 `victim_tag_q`，并决定下一状态。这里读取的是 `tags_i[selected_way]`。如果写成 `tags_i[victim_way_q]`，非阻塞赋值尚未生效，可能取到上一次 Miss 的 Way。

### 7.2 VICTIM_READ、WB_REQ 与 WB_WAIT

[源码 L112–117](../../rtl/dcache_miss_handler.sv#L112-L117)

```systemverilog
VICTIM_READ: state_q <= WB_REQ;
WB_REQ: if (wr_req_ready_i) state_q <= WB_WAIT;
WB_WAIT: if (wr_resp_valid_i) begin
    error_q <= wr_resp_i.error;
    state_q <= wr_resp_i.error ? RESP : REFILL_REQ;
end
```

1. **VICTIM_READ** 拉高 `line_read_en_o` 一拍。Set 5、Way 2 的 8 个 Bank 在拍末同步读出整行。
2. **WB_REQ** 用 `victim_data_i` 直接驱动写请求。若 P7 没准备好，所有相关 Bank 必须停止访问，`victim_way_o` 也要保持。SVA 检查反压下整个 `wr_req_o` 稳定。
3. **WB_WAIT** 等待 P7 的内部写响应。只有写回成功才进入 REFILL_REQ，写回失败直接进入 RESP。

注意第一行没有 Ready 条件。P6 的同步读延迟固定为一拍，P8 可以直接进入 WB_REQ。后两步面对的是可反压的整行接口，必须等握手。

### 7.3 REFILL_REQ、REFILL_WAIT 与 RESP

[源码 L118–125](../../rtl/dcache_miss_handler.sv#L118-L125)

```systemverilog
REFILL_REQ: if (rd_req_ready_i) state_q <= REFILL_WAIT;
REFILL_WAIT: if (rd_resp_valid_i) begin
    error_q <= rd_resp_i.error;
    if (!req_q.write && !rd_resp_i.error)
        resp_data_q <= get_word(rd_resp_i.data, bank);
    state_q <= RESP;
end
RESP: if (resp_ready_i) state_q <= IDLE;
```

- 读请求握手后才进入等待状态。收到整行的时钟沿同时更新 `error_q` 和状态。是否写阵列由前面的 `install_o` 独立决定。
- Load 成功时才从新行取目标 Word。Store 和失败请求都沿用 IDLE 里清零的 `resp_data_q`。
- RESP 里只等 CPU Ready。若 CPU 持续反压，寄存器会保持原值，安装不会重复。

## 8. 断言如何对应 FSM？

[源码 L133–141](../../rtl/dcache_miss_handler.sv#L133-L141)

```systemverilog
assert property (state_q == SELECT && valid_i[selected_way] && dirty_i[selected_way]
                 |=> line_read_en_o);
assert property (wr_req_valid_o && !wr_req_ready_i |=> wr_req_valid_o && $stable(wr_req_o));
assert property (rd_req_valid_o && !rd_req_ready_i |=> rd_req_valid_o && $stable(rd_req_o));
assert property (wr_resp_ready_o && wr_resp_valid_i |-> wr_resp_i.id == '0);
assert property (rd_resp_ready_o && rd_resp_valid_i |-> rd_resp_i.id == '0);
assert property (wr_resp_ready_o && wr_resp_valid_i && wr_resp_i.error |=> resp_valid_o && resp_o.error);
assert property (install_o |=> resp_valid_o && !resp_o.error && !install_o);
assert property (resp_valid_o && !resp_ready_i |=> resp_valid_o && $stable(resp_o));
```

前两行检查选中有效脏行后是否进入读旧行阶段。接下来两条检查请求停顿时是否保持。中间两条确认整行响应 ID 为 0。最后三条依次检查写回失败要报错、成功安装后下一拍给出无错误响应并撤销安装、CPU 反压下结果要稳定。

<a id="store"></a>

## 9. 跟一笔 Store Miss 核对地址和数据

假设 CPU 请求 ID=12，向 `0x8000_00AA` 写一个字节 `0xAB`。它落在 `0x8000_00A8` 这个 Word 的第 2 号字节。上游已将数据对齐，`wdata=0x00AB0000`、`wstrb=0100`。

| 信息 | 本例值 |
|---|---|
| 请求 Tag / Set / Bank | `0x100000` / 5 / 2 |
| 新行 Refill 地址 | `0x8000_00A0` |
| 当前组 | 4 路均有效，PLRU 候选为 Way 2 |
| Way 2 旧行 | Dirty=1，旧 Tag 为 `0x100001` |
| 旧行 Writeback 地址 | `0x8000_08A0` |

两条地址都有相同的 Set 5 和低 5 位零。旧 Tag 拼出来是 `0x8000_08A0`，新地址对齐后是 `0x8000_00A0`。若两者都用请求 Tag，写回就会把新行的主存内容覆盖掉，紧接着 Refill 还会读回错误的旧数据。

**Store Miss** 先用整行数据给 `install_data_o` 赋默认值，再用字节掩码逐段覆盖。本例的 Bank 2、lane 2 定位到整行中的第 10 号字节。

```text
Bank 2 在整行的位置     [95:64]
目标字节起点           2 × 32 + 2 × 8 = 80
目标切片               install_data_o[87:80] ← req_q.wdata[23:16]

原 Word                12 34 56 78
掩码                    0  1  0  0
安装后的 Word           12 AB 56 78
```

其余 31 个字节来自 Refill。`install_dirty_o=1`，CPU 返回数据保持零。这里没有再次按 `addr[1:0]` 移动数据，因为上游已准备好掩码和字节位置。

<a id="timing"></a>

## 10. 把 P7 和 P8 放在同一张时序表中

下面按两模块直连、所有握手都在最早一拍发生推导。N 为 S2 移交 Miss 的周期。实际 AXI 延迟、反压和读数据空拍会把后面的事件顺延。

| 拍 | P8 状态 | [P7](axi4_line_controller.md) 状态 | 该拍末尾发生什么 |
|---|---|---|---|
| N | IDLE | 空闲 | 接收 CPU 请求上下文 |
| N+1 | SELECT | 空闲 | 选中有效脏行，保存旧 Tag 和 Way |
| N+2 | VICTIM_READ | 空闲 | 同步读出 8 个 Word |
| N+3 | WB_REQ | WR_IDLE | P7 锁存写回地址和 256 bit 数据 |
| N+4～11 | WB_WAIT | SEND | 首拍 AW 与 W0 同时握手，随后传至 W7 |
| N+12 | WB_WAIT | WAIT_B | P7 收到 B |
| N+13 | WB_WAIT | WR_RESP | P8 收到写回成功响应 |
| N+14 | REFILL_REQ | RD_IDLE | P7 锁存新行地址 |
| N+15 | REFILL_WAIT | SEND_AR | 发出 AR |
| N+16～23 | REFILL_WAIT | RECEIVE_R | 依次收 8 拍，最后一拍 RLAST |
| N+24 | REFILL_WAIT | RD_RESP | 整行握手，若成功则安装一次 |
| N+25 | RESP | 空闲 | CPU 接收 ID 12 的响应，P8 随后回到 IDLE |

**波形上看起来多出来的两拍**，分别是 B 握手后的 WR_RESP 和 RLAST 握手后的 RD_RESP。P8 只看整行接口，所以 AXI 最后一拍完成时它还没有拿到内部响应。

## 11. 失败和反压时什么必须保持？

| 情况 | 是否继续读新行 | 是否发出安装脉冲 | CPU 响应 |
|---|---|---|---|
| 写回报错 | 否 | 否 | error=1 |
| 写回成功或无需写回，但读报错 | 已读完 | 否 | error=1 |
| 读成功 | 已读完 | 是，仅一次 | error=0 |

写回成功后也不提前清除原 Dirty。若读新行失败，原 Tag、Valid、Dirty 和数据仍在，代价是以后可能再写回一次。P8 的单测能检查错误路径没有 `install_o`，实际阵列是否保持还要由 Core 集成测试验证。

进入 RESP 后，P7 已可释放整行缓冲。P8 用 `req_q.id`、`resp_data_q` 和 `error_q` 保持 CPU 响应。即使 CPU 连续反压 3 拍，`install_o` 也不会重复出现，`busy_o` 直到响应握手后才撤销。

运行 `make wave TOP=dcache_miss_handler` 时，先找 `state_q` 和 `install_o`，再查 `victim_way_o`、两组整行请求和响应。这个单测由 C++ 模拟阵列与整行接口，AXI 五通道的波形请在 P7 单测中查看。
