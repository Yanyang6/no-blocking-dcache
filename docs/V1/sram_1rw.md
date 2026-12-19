# V1 · sram_1rw

[源码 L38–40](../../rtl/sram_1rw.sv#L38-L40) · [目录](README.md)

SRAM 的读写电路没有变化，只扩大了读输出保持断言的检查范围。

```systemverilog
// V0
assert property (@(posedge clk_i) !en_i |=> $stable(rdata_o));
// V1
assert property (@(posedge clk_i) (!en_i || we_i) |=> $stable(rdata_o));
```

- `!en_i` 检查未访问时读输出保持。
- 新增的 `|| we_i` 把写周期也纳入检查。写入修改存储体，上次读出的值仍要保留。
- `|=>` 在下一次上升沿检查本次操作的结果。

为什么 V1 需要这一条？假设 A 安装到 Set 5 的 Way 0，第二笔 Miss C 冻结在 S2，Tag SRAM 输出保存着 Set 7 的四个 Tag。

A 改写 Way 0 的 Tag SRAM 时，C 还需要它之前读出的 Set 7 旧 Tag。若写周期改变读输出，C 恢复后可能在 SELECT 锁存错误的 Victim Tag，最终写回到错误地址。

更换 SRAM Macro 时要确认写周期能保持读输出。仅凭 1RW 端口类型无法保证这一行为。
