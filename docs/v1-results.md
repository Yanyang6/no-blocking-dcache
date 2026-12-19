# V1 验证与性能对比

[微架构](v1-dcache.md) · [接口和控制逻辑](v1-interfaces.md) · [V0 基线](V0/verification.md#baseline)

## 复现

在 V1 分支的仓库根目录运行。Verilator 5.034，启用 SVA，仿真不接 CPU。

```sh
make lint TOP=dcache_top
make lint TOP=dcache_top EXTRA_FLAGS=-DSYNTHESIS
make run test-v1
make test-top ARGS="42 50000"
make test-top TRACE=1 ARGS="42 1000"
make compare-v1 SEED=12 COUNT=50000
```

- `make test-miss`、`make test-core`、`make test-top` 分别验证 Handler、Core 和整机。顶层两个参数为种子和混合请求数。波形位于 `build/v1/dcache_top/trace-1/wave.fst`。
- `make bench-v1` 可独立运行。比较命令需要 Python 3.9+、Git 历史中的 V0 提交 `b839349` 和 tar。它将该版本原始代码导出到 build 下的独立目录，依次运行两版测试，不切换工作分支。详细输出为 `build/v1/baseline.log` 和 `build/v1/bench.log`。
- [比较脚本](../testbench/compare.py) 对每个负载核对种子、请求数、命中数和写回次数。两版采用相同的请求生成函数与 AXI 模型。吞吐率变化由未取整的总周期比计算。

## P14～P19 验证结果

| 层级 | 实测 | 关键检查 |
|---|---|---|
| [单 MSHR](../testbench/tests/dcache_miss_handler.cc) | 4096 笔，2560 次安装，1536 次错误 | 每笔结束响应先撤销 3 拍授权，检查写成功不受阻，读成功、读失败和写失败均等待授权 |
| [Core](../testbench/tests/dcache_core.cc) | 5 个种子，各 20000 笔随机请求 | 直接模拟整行通道，检查第二笔 Miss 等待时旧行 Tag 保持、精确的写回地址、响应与安装仲裁 |
| [整机](../testbench/tests/dcache_top.cc) | 8 个种子，各 50000 笔混合请求 | 检查 CPU 响应 ID 和数据、AW/W 顺序、逐字写回、R 各拍错误、B 错误、超时及最终内存一致性 |

Core 种子为 9、1、42、1234、20261219。整机种子为 12、1、42、1234、20261219、0、2026、65535。定向测试和末尾强制替换另计。普通 lint、定义 SYNTHESIS 的 lint、基础模块回归和 FST 模式均通过。这里没有进行实际逻辑综合或静态时序分析。

### 乱序响应怎样核对

[Scoreboard](../testbench/include/scoreboard.h) 保留 16 个 ID 槽，分别跟踪 S2 与 MSHR 当前占有的 ID。请求握手才推进 ID，轮转时跳过尚未释放的 ID。按[独立参考模型](../testbench/include/cache_reference.h)预测 Hit、替换地址和数据，按外部整行或 AXI 握手预测响应时机。模型假设 V1 同组串行，因此可以在请求被接受时更新参考状态。注入失败的请求不修改参考内存。

例如 A 缺失、B 命中、C 缺失。B 必须早于 A 返回，C 在 S2 等待，A 的 CPU 响应握手后 C 才能移交。检查器同时核对请求准入和返回次序。长延迟定向测试让 128 笔同一热行的 Store 跟随一笔异组 Miss，触发 ID 回绕和 Refill 与 Hit 竞争，保证安装有机会完成。

### DPI-C 性能采样

Core 和 Top 仿真通过 [bind 监视器](../testbench/monitors/dcache_perf.sv) 在每个非复位上升沿采样一次。[DPI-C 回调](../testbench/monitors/dcache_perf.cc) 保存该拍信号，Scoreboard 在 `sim.step(true)` 返回后检查采样次数，并逐项对照独立预测。[Stats](../testbench/include/dcache_perf.h) 使用实测值计数。当前每个仿真进程运行一个 Core。

- `hits` 统计 `hit_fire`，同时满足 `miss_busy` 时计入 `under`。反压期间不会重复计算命中。
- `miss_valid && miss_busy` 连续成立的第一拍计一次 `queued`，每拍都计入 `wait_mshr`。
- `hit_priority` 统计 `completion_pending && hit_valid` 持续的拍数，包括 Hit 被 CPU 反压的周期。
- 请求延迟、AXI 读写事务数仍按接口握手统计。五组基准的所有输出指标均与改造前的 V1 提交 `1e70507` 一致。

## P20 实测

每组从空 Cache 启动，50000 笔，种子 12。128 KiB 内存初值种子 123。CPU 连续提交，始终接收响应。AXI 地址和写数据无随机反压，读首拍与 B 响应各等待 12 个空拍，8 个 R 连续传输。两版排除复位、定向预热和末尾强制替换。

| 负载 | 命中率 | V0 周期 | V1 周期 | V0 → V1 请求/拍 | 吞吐变化 | 在 Miss 期间返回的 Hit |
|---|---:|---:|---:|---|---:|---:|
| hot，2 KiB 循环读 | 99.87% | 51665 | 51665 | 0.967773 → 0.967773 | 0% | 0 |
| stream，64 KiB 顺序读 | 87.50% | 212501 | 212501 | 0.235293 → 0.235293 | 0% | 0 |
| conflict，同组 8 行循环写 | 0% | 2549904 | 2549904 | 0.019609 → 0.019609 | 0% | 0 |
| random，64 KiB 随机读 | 12.54% | 1187032 | 1137946 | 0.042122 → 0.043939 | +4.31% | 6142 |
| mixed，混合读写 | 65.60% | 737765 | 719577 | 0.067772 → 0.069485 | +2.53% | 8487 |

hot 和 stream 逐字访问。行首 Miss 后，下一笔仍在同一行，受同组限制挡在入口。conflict 全部访问同一组。三者都没有机会越过 Miss。random 和 mixed 既能让异组 Hit 提前返回，也能让第二笔 Miss 提前查完 Tag，但仍只有一笔内存事务在途。

### 为什么吞吐率提高，平均延迟却变长

延迟从 CPU 请求握手算到响应握手。V0 把第二笔 Miss 挡在入口，尚未开始计时。V1 允许它提前进入 S2，等待上一笔释放 MSHR 的周期也就计入了这笔请求的延迟。

| 负载 | V0 → V1 平均延迟（拍） | 第二笔 Miss 入 S2 次数 | 等待 MSHR 总拍数 | 完成时让给 Hit 的拍数 |
|---|---|---:|---:|---:|
| hot | 1.032 → 1.032 | 0 | 0 | 0 |
| stream | 4.125 → 4.125 | 0 | 0 | 0 |
| conflict | 49.998 → 49.998 | 0 | 0 | 0 |
| random | 22.866 → 42.500 | 42944 | 981698 | 0 |
| mixed | 14.328 → 21.003 | 9466 | 333709 | 36 |

固定延迟测试逐次检查以下等式。每个 Hit 为 1 拍，普通 Miss 为 26 拍，脏行写回额外 24 拍。

```text
全部请求的延迟之和 = Hit 数 + 26 × Refill 数 + 24 × 写回数
                   + wait_mshr + hit_priority

mixed = 32800 + 26 × 17200 + 24 × 9851 + 333709 + 36
      = 1050169 拍，平均 21.00338 拍
```

多笔请求的延迟可以重叠。上面的 1050169 拍是逐笔求和，实际从首笔请求到最后响应只经过 719577 拍。

### 入口阻塞如何归类

只对 Valid 为 1 且 Ready 为 0 的入口周期计数。若多个条件同时成立，按下表从左到右只计一次。control 包含首次 Miss 移交、SELECT、阵列占用和结束响应等其余控制等待。tail 是最后一笔请求被接收后到最终响应的周期。

| 负载 | CPU 反压 | 第二笔 Miss 卡在 S2 | 同组 | Bank | control | tail |
|---|---:|---:|---:|---:|---:|---:|
| hot | 0 | 0 | 1600 | 0 | 64 | 1 |
| stream | 0 | 0 | 156250 | 0 | 6250 | 1 |
| conflict | 0 | 0 | 2449855 | 0 | 49999 | 50 |
| random | 0 | 981675 | 19443 | 0 | 86779 | 49 |
| mixed | 0 | 333709 | 293414 | 4134 | 38309 | 11 |

每行加上 50000 拍请求握手即为总周期。random 的最后一笔在 S2 等待了 23 拍，此时没有下一笔请求排队，因此这些拍计入 wait_mshr 和 tail，不计入入口阻塞。
