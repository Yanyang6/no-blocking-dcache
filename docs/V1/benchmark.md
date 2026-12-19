# V1 · 从一拍握手到性能对比表

[顶层驱动](../../testbench/tests/dcache_top.cc) · [Makefile](../../Makefile) · [比较脚本](../../testbench/compare.py) · [完整实测](../v1-results.md)

## 1. Top 驱动怎样解释一次运行

[源码 L202–225](../../testbench/tests/dcache_top.cc#L202-L225)

```cpp
int main(int argc, char** argv) {
    unsigned seed = argc > 1 ? std::stoul(argv[1]) : 12;
    unsigned count = argc > 2 ? std::stoul(argv[2]) : 50000;
    bool bench = argc > 3;
    std::string name = bench ? argv[3] : "mixed";
    std::printf("V1 seed=%u count=%u workload=%s mode=%s\n", seed, count,
                name.c_str(), bench ? "bench" : "test");
    TopTest tb(seed);
    try {
        tb.check(count > 0, "empty workload");
        tb.check(name == "hot" || name == "stream" || name == "conflict" ||
                 name == "random" || name == "mixed", "unknown benchmark");
        if (bench) {
            tb.mem.fixed_delay = true;
            tb.mem.latency = 12;
            tb.mem.gap = 0;
            tb.mem.ready_percent = 100;
        } else {
            directed(tb);
        }
        unsigned reads = tb.mem.reads, writes = tb.mem.writes;
        auto s = tb.run(workload(seed, count, name), !bench);
        tb.check(tb.mem.reads - reads == count - s.hits && tb.mem.writes - writes == s.writes,
                 "AXI transaction totals");
```

L203–208 解析种子、请求数和可选的负载名。V1 的标识会被脚本识别。L211–213 拒绝空请求或未知名称。L214–221 有负载名就独立冷启动，AXI 延迟固定 12 拍，beat 间无气泡。没有负载名则先跑定向测试，再做随机差分。

L222 记下前面定向测试的 AXI 计数。L223 用与 V0 相同的 [workload](../../testbench/tests/dcache_top.cc#L170-L200) 生成请求。L224–225 核对混合阶段的增量，每个成功 Miss 恰好读一行，完成写回应与 Slave 的 B 计数相符。

[源码 L226–245](../../testbench/tests/dcache_top.cc#L226-L245)

```cpp
        // Fixed-latency model: hit=1, clean miss=26, dirty victim costs
        // another 24. Only waiting for the MSHR and hit priority add delay.
        if (bench) {
            uint64_t service = s.hits + 26ull * s.reads + 24ull * s.writes;
            tb.check(s.latency == service + s.wait_mshr + s.overlaps,
                     "unexplained benchmark latency");
        }
        tb.finish();  // Excluded from all reported metrics.
        std::printf("%s PASS %s cycles=%llu hits=%u (%.2f%%) latency=%.3f req/cycle=%.6f "
                    "writes=%u under=%u queued=%u bank=%u set=%u full=%u control=%u "
                    "response=%u tail=%llu wait_mshr=%llu hit_priority=%u memory match\n",
                    bench ? "P20" : "P19", name.c_str(), (unsigned long long)s.cycles, s.hits,
                    100.0 * s.hits / count, double(s.latency) / count, double(count) / s.cycles,
                    s.writes, s.under, s.queued, s.bank, s.same_set, s.full, s.control,
                    s.response, (unsigned long long)s.tail, (unsigned long long)s.wait_mshr, s.overlaps);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL seed=%u count=%u: %s\n", seed, count, e.what());
        return 1;
    }
}
```

- L226–229 基准模式下，Hit 花 1 拍，干净 Miss 花 26 拍，脏行额外花 24 拍。`ull` 让乘法用无符号 long long 类型计算。时序推导见 [V0 基线](../V0/verification.md#baseline)。
- L230–232 加入第二笔 Miss 在 S2 等待的拍数，以及为已有 Hit 延后处理整行结果的拍数。随机模式还会受反压和可变 AXI 等待影响，所以只在固定延迟下验证此式。
- L233 最后强制替换旧行，结果不加入保存好的 `s`。L234–240 输出 P19 或 P20 标记以及 [Scoreboard 计数](scoreboard.md)。L241–244 保留种子和请求数，历史由公共检查器打印。

### 为什么延迟总和能超过总周期

两笔在途时，一个物理时钟周期可以同时计入两笔延迟。L238 的 `double(s.latency) / count` 计算每笔请求从接收至返回的平均时间，`double(count) / s.cycles` 衡量整体吞吐率。

例如 mixed 的 V1 日志中，50000 笔共用 719577 个周期，但逐笔延迟相加为 `32800 + 26 × 17200 + 24 × 9851 + 333709 + 36 = 1050169`。其中 333709 是第二笔 Miss 先进入 S2 后等待条目的时间。两版何时接收请求不同，比较时应同时看吞吐率和延迟。

## 2. Makefile 如何同时运行两个版本

[源码 L10–10](../../Makefile#L10-L10)

```makefile
OUT       := build/v1/$(TOP)/trace-$(TRACE)
```

[源码 L32–34](../../Makefile#L32-L34)

```makefile
wave:
	$(MAKE) run TRACE=1
	$(VIEWER) build/v1/$(TOP)/trace-1/wave.fst
```

[源码 L51–52](../../Makefile#L51-L52)

```makefile
	$(MAKE) run TOP=sram_1rw OUT=build/v1/sram_1rw/tag-$(TRACE) \
		EXTRA_FLAGS="-GDATA_WIDTH=21 -GMASK_WIDTH=1 -CFLAGS -DTAG_SRAM"
```

L10 隔离 V1 的仿真构建目录，L34 波形查看器也要指向新位置。L51–52 单独指定 Tag SRAM 参数化测试的输出目录。这样可避免复用 V0 编译时生成的旧依赖路径。

[源码 L80–94](../../Makefile#L80-L94)

```makefile
.PHONY: test-top test-v1
test-top:
	$(MAKE) run TOP=dcache_top

test-v1: test-pkg test-sram test-plru test-metadata test-tag test-data test-axi test-miss test-core test-top

# Each workload starts with a fresh DUT, AXI memory and reference model.
SEED ?= 12
COUNT ?= 50000
.PHONY: bench-v1
bench-v1:
	$(MAKE) build TOP=dcache_top TRACE=0
	@set -e; for workload in hot stream conflict random mixed; do \
		build/v1/dcache_top/trace-0/Vdcache_top $(SEED) $(COUNT) $$workload; \
	done
```

- L80–84 把当前版本各层测试归入 `test-v1`，基础 smoke 可一起用 `make run test-v1` 执行。
- L87–91 指定默认种子和每组样本数，基准模式关闭波形。
- L92–94 五次单独启动可执行文件，分别冷启动。Shell 中的 `set -e` 在某个负载失败时停止。Make 将 `$$workload` 传给 Shell 作为变量引用。

[源码 L96–111](../../Makefile#L96-L111)

```makefile
# Use the unmodified P12 driver and RTL in an isolated build tree.
V0_REV := b839349c6f5b813827820c99ac4a809613855953
V0_DIR := build/baseline-$(V0_REV)
.PHONY: test-v0 bench-v0 compare-v1
$(V0_DIR)/Makefile:
	@mkdir -p $(V0_DIR)
	git archive $(V0_REV) Makefile rtl testbench | tar -x -C $(V0_DIR)

test-v0 bench-v0: $(V0_DIR)/Makefile
	$(MAKE) -C $(V0_DIR) $@

compare-v1:
	@mkdir -p build/v1
	$(MAKE) bench-v0 > build/v1/baseline.log
	$(MAKE) bench-v1 > build/v1/bench.log
	python3 testbench/compare.py build/v1/baseline.log build/v1/bench.log
```

L97–98 指定固定的 V0 提交与目录。L100–102 首次运行时导出该提交的 Makefile、RTL 和测试文件。L104–105 在导出目录里调用原版本同名目标，`$@` 是当前目标名。L107–111 分别保存两份日志，最后交给 Python。需要本地 Git 对象库含有该提交。

## 3. compare.py 如何避免比较错数据

[源码 L1–18](../../testbench/compare.py#L1-L18)

```python
"""Compare the P12 and P20 Verilator logs without rounding the cycle ratio."""
from pathlib import Path
import sys


def read_log(filename, phase):
    results = {}
    config = {}
    for line in Path(filename).read_text().splitlines():
        if line.startswith(("V0 seed=", "V1 seed=")):
            config = dict(item.split("=") for item in line.split()[1:])
        if not line.startswith(phase + " PASS "):
            continue
        name = line.split()[2]
        if name in results or config.get("workload") != name or config.get("mode") != "bench":
            raise ValueError(f"Unexpected workload in {filename}: {line}")
        results[name] = config | dict(item.split("=") for item in line.split() if "=" in item)
    return results
```

- L6–11 扫描日志，遇到 V0 或 V1 的配置行就提取键值。编译日志会被跳过。
- L12–16 只处理相应阶段的 PASS 行。检查负载名、是否为 bench 模式以及是否有重复行。
- L17–18 用字典合并运算符合并配置与结果，需要 Python 3.9 或更高版本。只解析带等号的字段。

[源码 L21–36](../../testbench/compare.py#L21-L36)

```python
def compare(before, after):
    if before.keys() != after.keys() or len(before) != 5:
        raise ValueError("Expected all five workloads in both logs")
    print("workload    V0 cycles   V1 cycles    req/cycle V0 -> V1     throughput     hits under miss")
    for name, old in before.items():
        new = after[name]
        for key in ("seed", "count", "hits", "writes"):
            if old[key] != new[key]:
                raise ValueError(f"{name} differs in {key}")
        gain = int(old["cycles"]) / int(new["cycles"]) - 1
        print(f"{name:10} {old['cycles']:>10}  {new['cycles']:>10}    "
              f"{old['req/cycle']} -> {new['req/cycle']}    {gain:>+9.2%}     {new['under']:>10}")


if __name__ == "__main__":
    compare(read_log(sys.argv[1], "P12"), read_log(sys.argv[2], "P20"))
```

L22–23 要求两组名称相同且共五个。L25–29 逐个核对种子、请求数、命中数和写回数。它不逐条比较地址序列，请求生成器仍需保持一致。L30–32 在请求数相同的前提下用总周期算吞吐率增幅，避免用日志中已取整的吞吐率做除法。L35–36 指定旧日志读取 P12，新日志读取 P20。

用 mixed 举例，`737765 / 719577 - 1 ≈ 2.53%`。`under=8487` 统计的是较早 Miss 尚未返回时完成了多少 Hit，不能把它乘以单次 Miss 延迟当成节省的周期。

[回到目录](README.md)
