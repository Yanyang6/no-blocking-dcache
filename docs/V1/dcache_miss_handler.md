# V1 · dcache_miss_handler

[源码](../../rtl/dcache_miss_handler.sv) · [目录](README.md)

保留 V0 的八状态 FSM 和请求寄存器。新增逻辑解决两个问题，何时可以放行 S1，何时可以接收会让 Miss 进入 RESP 的整行结果。

## 1. 新增端口

[源码 L11–12](../../rtl/dcache_miss_handler.sv#L11-L12)

```systemverilog
output logic      s1_block_o,
input  logic      completion_grant_i,
```

L11 通知 Core 暂停 S1。L12 接 Core 的 `!hit_valid`，S2 有 Hit 时先让它完成。

## 2. 何时阻塞 S1

[源码 L59–63](../../rtl/dcache_miss_handler.sv#L59-L63)

```systemverilog
logic write_fault, completion_pending;
assign write_fault = state_q == WB_WAIT && wr_resp_valid_i && wr_resp_i.error;
assign completion_pending = write_fault || (state_q == REFILL_WAIT && rd_resp_valid_i);
assign s1_block_o = state_q == SELECT || state_q == VICTIM_READ ||
                    state_q == WB_REQ || state_q == RESP || completion_pending;
```

- L59–60 只有在等待写回且写响应有效时，才检查错误位。
- L61 写失败、读成功、读失败都会进入 RESP。结果一到就挡住新请求，避免连续 Hit 让 Refill 一直等不到授权。写成功还要继续 Refill，因此不阻塞。
- L62–63 另外四个状态直接阻塞。SELECT 使用 Metadata 查询口，VICTIM_READ 读取旧行，WB_REQ 保护尚未被 Controller 接收的旧行数据，RESP 独占 CPU 响应口。

## 3. 整行响应 Ready

[源码 L85–89](../../rtl/dcache_miss_handler.sv#L85-L89)

```systemverilog
assign wr_resp_ready_o = rst_n_i && state_q == WB_WAIT &&
                         (!write_fault || completion_grant_i);
assign rd_resp_ready_o = rst_n_i && state_q == REFILL_WAIT && completion_grant_i;
```

V0 在对应等待状态直接拉高 Ready。V1 对即将结束的 Miss 增加授权检查。

- L85–86 写成功可直接接收，写失败要等授权。
- L89 读响应无论成功或失败都要等授权。被拉低的是 Handler 给 Controller 的整行 Ready。Controller 保持 Refill Buffer，CPU 仍可接收 S2 Hit。

以 A 的 Refill 和 B 的 Store Hit 同拍相遇为例，假设 CPU 始终 Ready。

| 拍 | s1_block | grant | 整行 Valid / Ready | 拍末动作 |
|---|---:|---:|---|---|
| N | 1 | 0 | 1 / 0 | B 写入并返回，挡住新请求 |
| N+1 | 1 | 1 | 1 / 1 | A 安装并进入 RESP |
| N+2 | 1 | 1 | 0 / 0 | CPU 接收 A，释放 MSHR |

## 4. FSM 必须等到握手

[源码 L125–130](../../rtl/dcache_miss_handler.sv#L125-L130)

```systemverilog
WB_WAIT: if (wr_resp_valid_i && wr_resp_ready_o) begin
    error_q <= wr_resp_i.error;
    state_q <= wr_resp_i.error ? RESP : REFILL_REQ;
end
REFILL_REQ: if (rd_req_ready_i) state_q <= REFILL_WAIT;
REFILL_WAIT: if (rd_resp_valid_i && rd_resp_ready_o) begin
```

L125、L130 分别补上写、读 Ready。若仍然只看 Valid，上表 N 拍 Handler 就会跳到 RESP，但安装没有发生，Controller 也还在等握手。L129 是读请求通道，REFILL_REQ 状态本身保证请求 Valid，因此保留原写法。

## 5. 新增断言

[源码 L144–147](../../rtl/dcache_miss_handler.sv#L144-L147)

```systemverilog
assert property (completion_pending && !completion_grant_i |=>
                 $stable(state_q) && !resp_valid_o);
assert property (install_o |-> completion_grant_i && s1_block_o);
assert property (resp_valid_o |-> s1_block_o && busy_o);
```

- L144–145 未获授权时，下一拍 FSM 状态保持，Handler 不能提前给出 Miss 响应。
- L146 安装当拍必须已获授权且挡住 S1。
- L147 返回 Miss 响应期间仍然占用 MSHR 并阻塞 S1。
