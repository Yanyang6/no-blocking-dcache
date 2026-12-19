# V0 P10 · dcache_top

[RTL](../../rtl/dcache_top.sv) · [整机测试](../../testbench/tests/dcache_top.cc) · `make test-top`

## 1. 要实现什么硬件

顶层把 [Core](dcache_core.md) 和 [AXI4 Controller](axi4_line_controller.md) 接起来。它只增加连线，所有状态都在两个子模块内部。

```text
CPU 请求 → ┌─────────────┐  rd_req  →  ┌────────────────┐ → AR
           │ dcache_core │  rd_resp ←  │                │ ← R
           │             │             │ AXI Controller │ → AW、W
CPU 响应 ← │  含 P8      │  wr_req  →  │                │ ← B
           └─────────────┘  wr_resp ←  └────────────────┘
```

- 命中时只有 Core 工作。Store Hit 可以先向 CPU 返回成功，等脏行被替换时才发送 AXI 写事务。
- 干净 Miss 走一次整行读。脏行替换先走整行写，收到成功的 B 响应后再走整行读。
- 读失败时 P7 收完整个 Burst，P8 禁止安装。写失败时 P8 直接返回错误，保留旧行。

## 2. 对外接口

| [端口](../../rtl/dcache_top.sv#L5-L65) | 方向 | 用法 |
|---|---|---|
| clk、rst_n | 输入 | 上升沿，低有效同步复位 |
| req | CPU → Cache | 4 bit ID、32 bit 地址、读写位、32 bit 写数据、4 bit 写掩码 |
| resp | Cache → CPU | 原 ID、32 bit Word、错误位，Store 也要握手 |
| AR、R | 发地址，收数据 | 行首地址、3 bit 事务 ID，8 个 32 bit beat |
| AW、W、B | 发地址和数据，收结果 | AW 与 W 独立握手，整行写的每拍 WSTRB 均为 1111 |

每个通道都有独立的 Valid 和 Ready。信号方向从 Cache 看，例如 `arready_i` 由下游驱动，`rready_o` 由 Cache 驱动。

## 3. 按源码顺序读

### 3.1 打包请求，拆出响应

[源码 L66–72](../../rtl/dcache_top.sv#L66-L72)

```systemverilog
cpu_req_t req;
cpu_resp_t resp;
assign req = '{id: req_id_i, addr: req_addr_i, write: req_write_i,
               wdata: req_wdata_i, wstrb: req_wstrb_i};
assign resp_id_o = resp.id;
assign resp_rdata_o = resp.rdata;
assign resp_error_o = resp.error;
```

L68 的赋值模式按字段名接线，C++ 可以直接驱动 `req_addr_i` 等信号。Valid 和 Ready 单独连接。这里没有时钟过程，CPU 握手当拍就能启动 S1。

### 3.2 一组信号如何连接两个实例

[源码 L74–89](../../rtl/dcache_top.sv#L74-L89) · [源码 L91–105](../../rtl/dcache_top.sv#L91-L105)

以整行读请求为例，对照两个实例中的这一行。

```systemverilog
// u_core
.rd_req_valid_o(rd_req_valid), .rd_req_ready_i(rd_req_ready), .rd_req_o(rd_req),
// u_axi
.rd_req_valid_i(rd_req_valid), .rd_req_ready_o(rd_req_ready), .rd_req_i(rd_req),
```

点号后面是子模块的端口名，括号里是顶层声明的信号名。沿着 `rd_req_valid` 看，Core 驱动它，Controller 读取它。沿着 `rd_req_ready` 看，方向刚好相反。两者同时为 1 的上升沿，Controller 保存行首地址和事务 ID。下一拍才发 AR。

L98–104 直接透传 AXI 端口。`.arvalid_o` 等价于 `.arvalid_o(arvalid_o)`。CPU ID 留在 Core 里，V0 的 AXI ID 固定为 0。

例如 CPU 用 ID 9 读 `0x8000_00A8`，发生干净 Miss。ARADDR 是 `0x8000_00A0`，ARID 是 0。目标 Word 来自编号 2 的 beat。P7 等 8 拍全部收齐，P8 取出该 Word，再带着 ID 9 返回。

### 3.3 边界断言

[源码 L107–115](../../rtl/dcache_top.sv#L107-L115)

- L110 检查上游在请求受阻时保持 Valid 和请求内容。这条断言也能发现 C++ 驱动提前切换地址。
- L111–112 检查 CPU 响应受阻时 ID、数据、错误位一起保持。
- L113–114 检查 V0 整行读写请求互斥，AR 不与 AW 或 W 同时发出。完整事务的先后顺序由 P7、P8 和整机测试共同检查。

[继续阅读整机验证与性能基线](verification.md)
