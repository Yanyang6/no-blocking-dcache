# V1 代码改动逐行讲解

对照 V0 `b839349` 和 V1 `03eeba0`。每篇从实际要解决的问题出发，再看接口、信号和具体行号。源码链接指向 V1，标有 V0 的短代码块摘自旧提交。拍 N 的握手在该拍末尾的上升沿发生，更新后的寄存器值在 N+1 拍使用。

## 先看哪一篇

| 顺序 | 阅读入口 | 重点 |
|---|---|---|
| 1 | [dcache_core](dcache_core.md) | 新请求何时能进？为什么 B 的 ID 可以先返回？ |
| 2 | [dcache_miss_handler](dcache_miss_handler.md) | 为什么 S2 Hit 会让整行 Ready 拉低？ |
| 3 | [sram_1rw](sram_1rw.md) | 第二笔 Miss 在 S2 等待时，谁保存它的 Tag？ |
| 4 | [scoreboard.h](scoreboard.md) | 如何预测响应次序，统计等待周期？ |
| 5 | [Handler、Core、Top 三个测试驱动](tests.md) | 如何让 Hit 和错误响应恰好撞在同一拍？ |
| 6 | [Makefile、Top 计数和 compare.py](benchmark.md) | 如何复测两个版本、解释延迟和吞吐率？ |

在终端中按章节翻看，`空格` 下翻、`b` 上翻、`/关键词` 搜索、`q` 退出。

```sh
less docs/V1/dcache_core.md
less docs/V1/dcache_miss_handler.md
git diff b839349 03eeba0 -- rtl/
```

## 一条波形串起三个模块

A 为 Set 5 的干净 Load Miss，B 为 Set 6 的 Load Hit，C 为 Set 7 的 Miss。CPU 一直 Ready，内存足够慢。下面只跟踪这三笔，省略等待空拍。

| 拍 | MSHR 在做什么 | S2 在做什么 | 本拍末尾的结果 |
|---|---|---|---|
| 0 | IDLE | 空 | S1 接收 A，启动同步读 |
| 1 | IDLE | A 判 Miss | A 移交，S1 不接收 B |
| 2 | SELECT | 空 | 选干净 Victim，保存旧 Tag 和路号 |
| 3 | REFILL_REQ | 空 | Controller 接收整行读，S1 同拍接收 B |
| 4 | REFILL_WAIT | B Hit | CPU 收到 B，S1 同拍接收 C |
| 5 | REFILL_WAIT | C Miss | MSHR 满，C 留在 S2 |
| K | REFILL_WAIT，整行结果就绪 | C Miss | C 没有 Hit，允许 A 安装 |
| K+1 | RESP | C Miss | CPU 收到 A，释放条目 |
| K+2 | IDLE | C Miss | C 移交给空闲 MSHR |
| K+3 | SELECT | 空 | 读取 C 的替换信息，后续按同一流程完成 C |

第 4 拍看 [响应选择](dcache_core.md#response) 和 [Metadata 地址](dcache_core.md#metadata)。第 K 拍看 [为何要用 !hit_valid](dcache_core.md#grant) 和 [SRAM 输出保持](sram_1rw.md)。若把第 K 拍的 C 换成受反压的 Store Hit，参见 [逐拍仲裁](dcache_miss_handler.md#race)。

## 哪些文件真的改了硬件

- Core 和 Miss Handler 增加组合控制，Handler 仍用原来的八状态 FSM。端口协议见[接口变更清单](../v1-interfaces.md)。
- SRAM 只增强仿真断言。[Data Array L73](../../rtl/dcache_data_array.sv#L73)、[Metadata L10](../../rtl/dcache_metadata.sv#L10)、[Package L2](../../rtl/dcache_pkg.sv#L2)、[Top L1](../../rtl/dcache_top.sv#L1) 只更新版本注释。Tag Array、PLRU 和 AXI Controller 无代码差异。
- 验证部分新增共享 Scoreboard 和比较脚本，参考模型头文件只改名。实测结果见 [P14～P20 报告](../v1-results.md)。

[设计决策](../v1-dcache.md) · [V0 阅读指南](../V0/README.md)
