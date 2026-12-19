# V1 · 一条 SRAM 断言为什么能影响写回地址

[RTL](../../rtl/sram_1rw.sv) · [V0 单端口 SRAM](../V0/sram_1rw.md) · `make test-sram` 与 `make test-core`

## 1. 存储体和读输出各自保存什么

每个 Tag SRAM 有 64 个存储位置和一个同步读输出。A 要安装到 Set 5 的 Way 0。C 是冻结在 S2 的第二笔 Miss，位于 Set 7。假设 C 最终也选中 Way 0，且该路为脏行。

```text
Way 0 的 Tag SRAM
                存储体                         读输出
Set 5    ──► [ A 的新 Tag ]       ┌─────► [ Set 7 原来的 Tag ]
Set 7        [ 旧行的 Tag ] ──────┘        C 在 S1 读出的结果
```

写入 Set 5 与保留上次读取的 Set 7 结果可以同时发生。接口没有增加读写端口。`en_i` 决定是否访问，`we_i` 决定是写还是读。

## 2. L19–31 · 哪个分支会改变 rdata_o

[源码 L19–31](../../rtl/sram_1rw.sv#L19-L31)

```systemverilog
always_ff @(posedge clk_i) begin
    if (en_i) begin
        if (we_i) begin
            for (int lane = 0; lane < MASK_WIDTH; lane++) begin
                if (wmask_i[lane])
                    mem[addr_i][lane*LANE_WIDTH +: LANE_WIDTH]
                        <= wdata_i[lane*LANE_WIDTH +: LANE_WIDTH];
            end
        end else begin
            rdata_o <= mem[addr_i];
        end
    end
end
```

- L20 的 `en_i=0` 跳过整个读写过程，存储体和读输出保持。
- L21–26 只给选中的存储字节赋值。即使写使能有效，`rdata_o` 仍保持上一次读取结果。
- L27–29 只有读操作才会在上升沿后更新 `rdata_o`。S2 冻结时，Core 用 `s1_fire=0` 防止其他 CPU 读取覆盖它。

## 3. L39–40 · 扩大断言覆盖范围

V0 L39–39

```systemverilog
assert property (@(posedge clk_i) !en_i |=> $stable(rdata_o));
```

[源码 L38–40](../../rtl/sram_1rw.sv#L38-L40)

```systemverilog
// A stalled cache pipeline relies on disabled banks holding their output.
// A frozen second miss relies on held tags through another set's fill.
assert property (@(posedge clk_i) (!en_i || we_i) |=> $stable(rdata_o));
```

L39 解释要保护的访问。L40 把前提从 `!en_i` 扩展成 `!en_i || we_i`。按德摩根律，它等价于 `!(en_i && !we_i)`，恰好排除了唯一允许读输出变化的操作。

| en_i | we_i | 拍末操作 | 下一次上升沿采样时要求 |
|---:|---:|---|---|
| 0 | 任意 | 不访问 | 输出稳定 |
| 1 | 1 | 写入 | 输出稳定，V1 新增检查 |
| 1 | 0 | 读取 | 允许输出变化 |

为什么用 `|=>`？N 拍上升沿的断言先采样，随后非阻塞赋值才更新输出。N+1 拍采样到的值能反映 N 拍执行的操作。`$stable(rdata_o)` 比较两次采样值。即使 N+1 是新读请求，这次读也要在 N+1 采样之后才会更新输出。

## 4. 如果写周期输出变了，具体在哪里出错

| 拍 | MSHR | S2 | Way 0 的 Tag 输出 |
|---|---|---|---|
| N | A 安装，写 Set 5 | C 等 A | 保持 Set 7 旧 Tag |
| N+1 | A 返回并释放 | C 继续等 | 同上 |
| N+2 | IDLE，拍末接收 C | C 移交，S1 仍被阻塞 | 同上 |
| N+3 | C 进入 SELECT | 空 | 用 Set 7 的旧 Tag 生成 Victim 信息 |

[Handler 的 SELECT](../../rtl/dcache_miss_handler.sv#L115-L121) 在 N+3 拍末保存旧 Tag，随后[拼接写回地址](../../rtl/dcache_miss_handler.sv#L81-L84)。如果 N 的写让输出变成 A 的新 Tag，C 可能把 Set 7 的脏数据写到另一条物理地址。即使 C 的 `miss_valid` 一直为 1，也检测不到这种错误。

[Core 的 dirty_c 用例](../../testbench/tests/dcache_core.cc#L176-L182) 特意让 A 安装到另一组，随后检查 C 的精确写回地址和数据。SRAM 断言检查局部行为，定向测试检查其系统后果。

**替换 SRAM Macro 时要核对写周期读输出保持。** 1RW 仅规定可用端口，实际 Macro 可能输出新值或未定义值。当前 RTL 用行为模型实现保持，V1 修改的是检查范围。

[下一篇 · Scoreboard](scoreboard.md) · [目录](README.md)
