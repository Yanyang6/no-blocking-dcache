# P8 · 一次 Miss 的完整生命周期 — `dcache_miss_handler`

[目录](README.md) · [RTL](../../rtl/dcache_miss_handler.sv) · [独立测试](../../testbench/tests/dcache_miss_handler.cc) · `make test-miss`

Miss Handler 在 S2 交出请求后接管一次缺失，直到 CPU 取走结果。读源码时先抓住三个时钟沿，**接收 Miss、成功安装、交付 CPU 响应**。写回或填充出错时，跳过安装，直接交付错误响应。

## 1. 一条贯穿全程的 Store Miss

假设 CPU 请求 ID=12，向 `0x8000_00AA` 写一个字节 `0xAB`。它落在 `0x8000_00A8` 这个 Word 的第 2 号字节。上游已将数据对齐，`wdata=0x00AB0000`、`wstrb=0100`。

| 信息 | 本例值 |
|---|---|
| 请求 Tag / Set / Bank | `0x100000` / 5 / 2 |
| 新行 Refill 地址 | `0x8000_00A0` |
| 当前组 | 4 路均有效，PLRU 候选为 Way 2 |
| Way 2 旧行 | Dirty=1，旧 Tag 为 `0x100001` |
| 旧行 Writeback 地址 | `0x8000_08A0` |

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

## 2. IDLE → SELECT，交接后还需要哪些数据？

IDLE 且复位已释放时，`miss_ready_o=1`。握手沿将整个 `cpu_req_t` 保存进 `req_q`，清除上次错误和响应数据。下一拍进入 SELECT，`busy_o=1`。CPU 后续即使改变请求地址也不会影响本笔处理。

| 信息 | 谁负责保持 | 使用到什么时候 |
|---|---|---|
| CPU ID、地址、读写类型、数据、掩码 | `req_q` | CPU 响应握手 |
| 4 路旧 Tag | [Tag SRAM 的读输出](dcache_tag_array.md) | SELECT 结束 |
| 旧 Way 和旧 Tag | `victim_way_q`、`victim_tag_q` | 选定后保持，供后续读行、写回和安装 |
| 256 bit 脏行 | [Data SRAM](dcache_data_array.md) → P7 的 `wr_q.data` | 从 WB_REQ 握手开始由 P7 接管 |
| 256 bit 新行 | P7 的 `refill_q` | 整行读响应握手 |
| 返回 Word 和错误 | `resp_data_q`、`error_q` | CPU 响应握手 |

这里有个集成时容易漏掉的周期。S2 发现 Miss **当拍**，状态仍是 IDLE，`busy_o` 尚未拉高。若 Core 只靠 Busy 禁止新请求，下一笔 S1 可能覆盖旧 Tag。V0 还需要用 S2 当拍的 Miss 结果阻塞 S1。

## 3. SELECT 如何选中最低编号的无效 Way？

```systemverilog
selected_way = candidate_way_i;
for (int w = NUM_WAYS-1; w >= 0; w--) begin
    if (!valid_i[w]) selected_way = way_t'(w);
end
```

先采用 [PLRU](dcache_plru.md) 候选。组合块中使用阻塞赋值，后满足的条件覆盖前面的结果。假设 `valid_i=4'b1010`，无效的是 Way 2 和 Way 0。循环先选 2，后选 0，最终得到 0。`w` 用有符号 int，减到 −1 才能退出。

本例全部有效，所以沿用 Way 2。SELECT 在同一个沿保存 `selected_way` 和 `tags_i[selected_way]`，并根据 `valid_i[selected_way] && dirty_i[selected_way]` 决定是否读取旧行。这里用组合结果 `selected_way`，若改用 `victim_way_q`，会读到上一次 Miss 留下的编号。

## 4. VICTIM_READ → WB_REQ → WB_WAIT

1. **VICTIM_READ** 拉高 `line_read_en_o` 一拍。Set 5、Way 2 的 8 个 Bank 在拍末同步读出整行。
2. **WB_REQ** 用 `victim_data_i` 直接驱动写请求。若 P7 没准备好，所有相关 Bank 必须停止访问，`victim_way_o` 也要保持。SVA 检查反压下整个 `wr_req_o` 稳定。
3. **WB_WAIT** 等待 P7 的内部写响应。只有写回成功才进入 REFILL_REQ，写回失败直接进入 RESP。

```systemverilog
assign wr_req_o = '{addr: {victim_tag_q, index_o, {OFFSET_WIDTH{1'b0}}},
                    id: '0, data: victim_data_i};
assign rd_req_o = '{addr: get_line_addr(req_q.addr), id: '0};
```

两条地址都有相同的 Set 5 和低 5 位零。旧 Tag 拼出来是 `0x8000_08A0`，新地址对齐后是 `0x8000_00A0`。若两者都用请求 Tag，写回就会把新行的主存内容覆盖掉，紧接着 Refill 还会读回错误的旧数据。

## 5. P7 和 P8 放在同一张时序表中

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

## 6. REFILL_WAIT，接收和安装用同一拍

```systemverilog
assign install_o = rd_resp_ready_o && rd_resp_valid_i && !rd_resp_i.error;
```

`install_o` 是交给 Core 的一次写入许可。Core 需要用同一个脉冲写 Data、Tag、Valid、Dirty，并更新 PLRU。P8 没有单独的安装 Ready，依赖 V0 全局阻塞保证这拍阵列可用。仅看见 `install_data_o` 有数据不能触发写入。

**Load Miss** 原样安装，Dirty=0。从返回行中直接提取目标 Word 存入 `resp_data_q`，不用再读一次 SRAM。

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

## 7. RESP 与失败路径

| 情况 | 是否继续读新行 | 是否发出安装脉冲 | CPU 响应 |
|---|---|---|---|
| 写回报错 | 否 | 否 | error=1 |
| 写回成功或无需写回，但读报错 | 已读完 | 否 | error=1 |
| 读成功 | 已读完 | 是，仅一次 | error=0 |

写回成功后也不提前清除原 Dirty。若读新行失败，原 Tag、Valid、Dirty 和数据仍在，代价是以后可能再写回一次。P8 的单测能检查错误路径没有 `install_o`，实际阵列是否保持还要由 Core 集成测试验证。

进入 RESP 后，P7 已可释放整行缓冲。P8 用 `req_q.id`、`resp_data_q` 和 `error_q` 保持 CPU 响应。即使 CPU 连续反压 3 拍，`install_o` 也不会重复出现，`busy_o` 直到响应握手后才撤销。

运行 `make wave TOP=dcache_miss_handler` 时，先找 `state_q` 和 `install_o`，再查 `victim_way_o`、两组整行请求和响应。这个单测由 C++ 模拟阵列与整行接口，AXI 五通道的波形请在 P7 单测中查看。
