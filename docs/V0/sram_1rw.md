# P2 · 同步单端口 SRAM — `sram_1rw`

[目录](README.md) · [RTL](../../rtl/sram_1rw.sv) · [独立测试](../../testbench/tests/sram_1rw.cc) · `make test-sram`

每个实例只有一个地址端口，每拍最多执行一次读或写。Tag 用 `64 × 21`、1 位掩码，Data 用 `64 × 32`、4 位掩码。两个阵列共用这一份 RTL。

## 在波形里区分地址与读结果

| 上升沿采样的输入 | 该沿执行的操作 | 沿后的 `rdata_o` |
|---|---|---|
| `en_i=1, we_i=0` | 读 `mem[addr_i]` | 新读出的值 |
| `en_i=1, we_i=1` | 按掩码写入 | 当前实现保持旧值，调用方不依赖它 |
| `en_i=0` | 空闲 | 必须保持旧值 |

```systemverilog
rdata_o <= mem[addr_i];
```

这句在 `always_ff` 里。N 拍给出地址 A，N 拍末尾的上升沿执行读取，N+1 拍用到 A 的数据。即使 N+1 拍输入已经换到 B，A 的结果仍保留到下一次读更新。

**S2 反压时**，上层要同时冻结请求寄存器、输出选择信号和 SRAM 访问。`!en_i |=> $stable(rdata_o)` 检查的是停用这一拍后，读结果是否保持。以后换存储宏时要核对这个行为。

## 一个掩码位管多少数据？

`LANE_WIDTH = DATA_WIDTH / MASK_WIDTH`。Tag 的一段宽 21 bit，Data 的一段宽 8 bit。

```systemverilog
if (wmask_i[lane])
    mem[addr_i][lane*LANE_WIDTH +: LANE_WIDTH]
        <= wdata_i[lane*LANE_WIDTH +: LANE_WIDTH];
```

在 Data SRAM 中，固定循环展开后得到 4 组字节写使能。若原值为 `0x12345678`，写数据为 `0x00AB0000`，掩码为 `0100`，只有位 [23:16] 更新，读回 `0x12AB5678`。循环不额外消耗 4 拍。

存储内容和输出都没有复位初值。第一次有效读之前不要假定数据为零。测试先写满 64 个地址，Cache 则靠 [Valid](dcache_metadata.md) 屏蔽未安装的行。
