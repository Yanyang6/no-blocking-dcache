# V0 RTL 阅读指南

每篇先画硬件、列操作，再分组讲端口，最后按 RTL 顺序拆解代码。点代码块上方的行号可回到原文件。每篇开头都能直接跳到源码、独立测试和对应的 Make 目标。命令在仓库根目录执行。

| 阶段 | 讲解 | 适合查什么 |
|---|---|---|
| P1 | [dcache_pkg](dcache_pkg.md) | 地址怎么拆？为什么 CPU ID 和 AXI ID 位宽不同？ |
| P2 | [sram_1rw](sram_1rw.md) | 读数据哪一拍有效？停顿时谁保持数据？ |
| P3 | [dcache_plru](dcache_plru.md) | 怎样从 3 个方向位选出 1 个 Way？ |
| P4 | [dcache_metadata](dcache_metadata.md) | 为什么 S1 可以锁存 Valid，Dirty 却留到 SELECT 再读？ |
| P5 | [dcache_tag_array](dcache_tag_array.md) | 4 路并行读、单路写和数组端口怎么连？ |
| P6 | [dcache_data_array](dcache_data_array.md) | Set 和 Bank 怎么找？为什么读口有两个 Bank 号？ |
| P7 | [axi4_line_controller](axi4_line_controller.md) | AW 和 W 谁先发？第 8 拍之后为何还不能释放缓冲？ |
| P8 | [dcache_miss_handler](dcache_miss_handler.md) | 写回旧行、安装新行和 CPU 响应分别在哪一拍？ |
| P9 | [dcache_core](dcache_core.md) | S2 如何保持响应？什么时候可以同时接收下一笔请求？ |
| P10 | [dcache_top](dcache_top.md) | CPU 端口如何打包？整行请求如何连接 AXI？ |
| P11 | [整机差分验证](verification.md) | 如何核对替换、写回和最终内存？ |
| P12 | [性能基线](verification.md#baseline) | 哪些周期算阻塞？如何复现实验？ |

## 看波形时直接跳转

- [连续 Load 读错 Bank](dcache_data_array.md#bank) · [同 Bank 冲突](dcache_data_array.md#conflict)
- [R 通道有空拍](axi4_line_controller.md#read) · [AW 和 W 完成时间不同](axi4_line_controller.md#write)
- [Store 合并错字节](dcache_miss_handler.md#store) · [从 S2 移交到 CPU 响应的逐拍时序](dcache_miss_handler.md#timing)
- [S2 响应反压](dcache_core.md#hold) · [Store 和 Load 争用 Bank](dcache_core.md#conflict) · [Miss 移交](dcache_core.md#miss)

## 跟一次请求读源码

取地址 `0x8000_00A8`，它在 Set 5、Bank 2。以下是 V0 设计中的连接关系，P9 已实现 S1/S2 和 Miss 控制，P10 在顶层连接 Core 和 P7。

```text
                   S1 发起 Load
                         │
            ┌────────────┼────────────┐
         P5 Tag       P4 Valid     P6 Data
            └────────────┼────────────┘
                    S2 比较 4 路
                     /         \
                 命中           缺失
                选 Word      P8 Miss Handler ← P3 替换候选
                                  │ 整行请求与响应
                             P7 AXI4 Controller
                                  │ 8 × 32 bit
                                下游内存
```

- **追命中数据**，按 P1 → P2 → P5 → P6 阅读，再用 P4 的 Valid 过滤 Tag 比较结果。
- **追脏行替换**，从 P8 的 SELECT 开始，依次看 P3、P4、P6，最后看 P7 的五个 AXI 通道。
- **定位反压**，先找谁持有尚未消费的数据。S2 依赖 SRAM 输出与请求上下文，整行响应由 P7 保持，Miss 的 CPU 响应由 P8 保持。

文中“拍 N”指两次上升沿之间的周期。握手在该拍末尾的上升沿发生，非阻塞赋值更新后的状态记在 N+1 拍。波形中先看 Valid 和 Ready，再看有效载荷。

[整体设计笔记](../v0-dcache.md) · [SV 语法速查](../sv-notes.md) · [编译顺序](../../rtl/files.f)
