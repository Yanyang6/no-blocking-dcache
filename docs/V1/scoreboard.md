# V1 · 为什么会先收到 ID 7，再收到 ID 3

[scoreboard.h](../../testbench/include/scoreboard.h) · [cache_reference.h](../../testbench/include/cache_reference.h) · `make test-core`、`make test-top`

## 1. 要验证什么

A 用 ID 3 发生 Miss，B 用 ID 7 命中。按接收次序出队的检查器会把 B 与 A 比较。V1 用 ID 找期望值，再单独检查本拍**应该是谁**返回。这样既能接受合法乱序，也能发现 DUT 把 A 错当成 B 返回。

```text
CPU 接收请求 ──► Reference.accept ──► slots[id] 保存期望值
                                         ▲
预期 S2、MSHR 各持有一个 ID ───────────────┤
CPU 响应 ──► 检查 ID ──► 查该槽位 ──► 核对数据、错误和时序
```

这里的 `s2` 和 `mshr` 是 C++ 根据握手推算出来的 ID。验证代码没有读 DUT 的内部寄存器。原 `v0_reference.h` 仅重命名为 `cache_reference.h`，字节内存和用时间戳预测 Tree-PLRU 的算法没变。

## 2. L1–53 · 计数、槽位和调试信息

[源码 L1–14](../../testbench/include/scoreboard.h#L1-L14)

```cpp
#pragma once

#include "cache_reference.h"
#include <cstdio>
#include <deque>
#include <stdexcept>

struct Stats {
    uint64_t cycles = 0, latency = 0, tail = 0, wait_mshr = 0;
    unsigned hits = 0, reads = 0, writes = 0, completed = 0;
    unsigned bank = 0, same_set = 0, full = 0, response = 0, control = 0;
    unsigned under = 0, queued = 0, overlaps = 0, holds = 0;
    uint32_t last_write = 0;
};
```

L1–6 导入参考模型及日志、异常所需组件。L9 用 64 bit 累计总周期、逐请求延迟之和、排空尾部周期和等待 MSHR 的周期。L10 记录请求与整行事务，L11 是互斥的入口阻塞计数，L12 是可重叠的观测量，L13 保存最后一次写回地址供 Core 定向测试核对。

[源码 L18–42](../../testbench/include/scoreboard.h#L18-L42)

```cpp
class Scoreboard {
    struct Entry {
        uint64_t issued;
        unsigned id;
        Request req;
        Expected expected;
        bool error;
    };
    std::array<Entry, 16> slots{};
    std::deque<Entry> history;
    int s2 = -1, mshr = -1;
    unsigned next_id = 0;
    uint64_t allocated = 0;
    bool responding = false;

public:
    Reference ref;
    uint64_t cycle = 0;
    unsigned id() const { return next_id; }
    bool hit() const { return s2 >= 0 && slots[s2].expected.hit; }
    bool empty() const { return s2 < 0 && mshr < 0; }
    const Entry& owner() const {
        check(mshr >= 0, "bus transaction without MSHR");
        return slots[mshr];
    }
```

- L19–25 保存接收拍、ID、原请求、预测结果和预期错误。`issued` 让两个不同时间进入的请求能各算各的延迟。
- L26–29 按 4 bit ID 分配 16 个槽。`-1` 表示位置空闲，槽中旧数据只有在 ID 被占用时才有意义。`history` 只为错误报告保留。
- L30–31 记录分配拍和预期的 RESP 状态。它们用于预测允许 S1 的时间。
- L34–38 暴露参考内存、周期、待发 ID、S2 命中和排空判断。`&&` 短路，S2 为空就不会访问 `slots[-1]`。
- L39–42 的 `owner()` 总是找 MSHR。即使 S2 后来进入 C，总线上的脏行仍属于 A。

[L43–53](../../testbench/include/scoreboard.h#L43-L53) 在检查失败时打印周期、两个位置上的 ID 和最近 16 条请求，再抛出异常。复现时使用同一种子和请求数。

## 3. L55–80 · step 每拍检查哪些输入

[源码 L55–64](../../testbench/include/scoreboard.h#L55-L64)

```cpp
// terminal: line response available, including a failed writeback.
// wb_waiting: external line adapter has not yet accepted the victim.
// At the AXI boundary the idle controller always takes WB_REQ immediately.
bool step(Stats& st, Request in, bool valid, bool ready, bool fault,
          bool resp_valid, bool resp_ready, unsigned resp_id, uint32_t data,
          bool error, bool terminal, bool wb_waiting = false) {
    ++cycle;
    ++st.cycles;
    for (int i : {s2, mshr})
        if (i >= 0) check(cycle - slots[i].issued < 512, "CPU request timeout");
```

L58–60 的第一组参数是待发 CPU 请求、握手信号及定向错误注入标记，第二组是 CPU 响应，最后两个参数由整行或 AXI 测试驱动给出。`terminal` 表示读结果或失败写结果已经到达。`wb_waiting` 让 Core 单测能模拟写请求端口迟迟不接收。L61–64 同时维护全局周期和本轮周期，任何一笔活跃请求等待达到 512 拍都报错。

[源码 L66–80](../../testbench/include/scoreboard.h#L66-L80)

```cpp
bool busy = mshr >= 0;
bool s2_hit = hit();
bool new_miss = s2 >= 0 && !s2_hit;
bool retiring = resp_valid && resp_ready;
bool conflict = valid && s2_hit && retiring && slots[s2].req.store() &&
                !in.store() && !((in.addr ^ slots[s2].req.addr) & 28);
bool same = valid && busy && !((in.addr ^ owner().req.addr) & 0x7e0);
// SELECT occupies one cycle. A dirty eviction adds VICTIM_READ and WB_REQ.
bool setup = busy && (cycle - allocated <= (owner().expected.writeback ? 3 : 1)
                      || wb_waiting);
bool blocked = setup || terminal || responding;
bool allow = !blocked && !same && !conflict && (s2 < 0 || (s2_hit && retiring));
check(ready == allow, "CPU admission");
check(!(responding && s2_hit) && resp_valid == (s2_hit || responding),
      "response timing");
```

| 行 | 逐拍推导 |
|---|---|
| L66–69 | 先保存上升沿前 MSHR 是否被占用、S2 是否命中、是否有待移交的 Miss、CPU 是否取走响应。`new_miss` 在 C 冻结期间每拍都可能为真 |
| L70–71 | 只有旧 Store Hit 真正完成、下一笔是 Load 才检查 Bank。28 即 `0x1c`，异或后掩出地址 [4:2]，全零说明相同 |
| L72 | `0x7e0` 掩出 [10:5]，判断是否访问受保护的同一组 |
| L73–75 | 分配后，干净替换占 SELECT 一拍，脏替换还要 VICTIM_READ 和 WB_REQ 两拍。整行请求再遇反压就用 `wb_waiting` 延长 |
| L76–78 | 合并准备阶段、结束响应、RESP、同组、Bank 和 S2 空间约束。逐拍核对 Ready，能发现多停一拍的性能错误 |
| L79–80 | 保护两路响应互斥，同时检查 Valid 是否按时出现。只查最终数据会漏掉这个时序问题 |

该模型依赖 V1 的固定阶段安排。以后若调整 SELECT 或 WB_REQ 拍数，L74 的预期也需要随协议更新。

## 4. L81–94 · 三个容易混淆的计数

[源码 L81–94](../../testbench/include/scoreboard.h#L81-L94)

```cpp
if (terminal) {
    check(busy, "orphan completion");
    if (s2_hit) ++st.overlaps;
}
// Count every cycle a second miss cannot transfer, including the
// last request's wait when the CPU no longer offers another request.
if (new_miss && busy) ++st.wait_mshr;
if (valid && !ready) {
    if (resp_valid && !resp_ready) ++st.response;
    else if (new_miss && busy) ++st.full;
    else if (same) ++st.same_set;
    else if (conflict) ++st.bank;
    else ++st.control;
}
```

- L81–84 检查整行结果有对应的 MSHR。`overlaps` 按拍计，若一个 Hit 连续受阻 5 拍，第 6 拍握手，这一组竞争可计 6 拍。
- L87 的 `wait_mshr` 跟踪 C 在 S2 等待 A 的时间。即使 CPU 后面没有请求 D，也累加。
- L88–94 只有 CPU 提供了 D 而 Ready 为 0，才给入口阻塞分类。按反压、MSHR 满、同组、Bank、其他控制的顺序只记一次。故 `full` 可能小于 `wait_mshr`。

## 5. L95–118 · 先处理旧响应，再处理所有权移交

[源码 L95–118](../../testbench/include/scoreboard.h#L95-L118)

```cpp
if (resp_valid) {
    check(int(resp_id) == (s2_hit ? s2 : mshr), "wrong CPU ID");
    auto& x = slots[resp_id];
    check(data == x.expected.word && error == x.error, "CPU data/error");
    if (!resp_ready) ++st.holds;
    else {
        ++st.completed;
        st.latency += cycle - x.issued;
        if (s2_hit) {
            if (busy) ++st.under;
            s2 = -1;
        } else {
            mshr = -1;
            responding = false;
        }
    }
}
if (terminal && !resp_valid) responding = true;
// A retiring miss cannot accept the next miss on the same edge.
if (new_miss && !busy) {
    mshr = s2;
    s2 = -1;
    allocated = cycle;
}
```

- L95–98 每个 Valid 拍都核对预期 ID、数据和错误，即使 CPU 反压也要保证内容正确。L96 在 L97 查表之前排除错误 ID。
- L99–102 反压时只累计保持周期。握手才完成一笔，延迟取当前拍减该 ID 的接收拍。
- L103–105 若完成的是 Hit，只释放 S2。此时 MSHR 仍忙，就累计一次 `under`。这就是混合测试中 8487 次 Hit-under-Miss 的来源。
- L106–109 若完成的是 Miss，只释放 MSHR 和响应状态。不能把 S2 里等待的 C 一起删掉。
- L112 有结束结果且当前没有 CPU 响应，下一拍应进入 RESP。有 Hit 时它先走，已处在 RESP 时也不会因总线历史标记仍为真而重复进入。
- L113–118 使用 L66 保存的**旧 busy**。A 响应握手的上升沿，C 仍看见 Handler 在 RESP。即使 L107 刚把 C++ 变量改成了 -1，这一沿也不能接收 C。

## 6. L119–142 · 最后接收新请求

[源码 L119–142](../../testbench/include/scoreboard.h#L119-L142)

```cpp
        if (valid && ready) {
            check(s2 < 0 && int(next_id) != mshr, "ID reused while live");
            // Same-set accesses serialize, so updating the reference at
            // acceptance is equivalent to committing independently per set.
            auto expected = ref.accept(in, fault);
            check(!fault || !expected.hit, "fault must target a miss");
            s2 = next_id;
            slots[s2] = {cycle, next_id, in, expected, fault};
            history.push_back(slots[s2]);
            if (history.size() > 16) history.pop_front();
            do { next_id = (next_id + 1) % 16; } while (int(next_id) == mshr);
            st.hits += expected.hit;
            if (busy && !expected.hit) ++st.queued;
        }
        if (!valid) ++st.tail;
        return retiring && !s2_hit;
    }

    void finish_run(const Stats& st, size_t count) const {
        check(empty() && !responding && st.completed == count, "not drained");
        check(st.cycles == count + st.control + st.full + st.same_set +
              st.bank + st.response + st.tail, "cycle accounting");
    }
};
```

- L119–120 只在输入握手时分配。先完成旧 Hit，再把它腾出的位置交给同拍新请求。
- L121–124 参考模型按接收次序更新。V1 保证同组串行，能超越 A 的请求不会触碰 A 所在组的状态。定向故障只对首笔 Miss 注入，失败不提交写入。
- L125–128 保存期望和历史。L129 ID 从 15 回到 0 时跳过仍占用 MSHR 的 ID。若请求受阻，不执行这段代码，待发 ID 就不会变化。
- L130–131 分别计命中请求数和提前进入 S2 的第二笔 Miss 数。`queued` 按请求计，`wait_mshr` 按拍计。
- L133 在现有连续供给的驱动中，无 Valid 的拍只有最后的排空阶段。若将来加入请求气泡，就要把源端空闲和尾部拆开。
- L134 返回“旧 Miss 已完成”，调用方据此清除这笔整行事务的记录。普通 Hit 完成不能清掉尚在途的 AXI 状态。
- L137–141 检查所有请求都已返回。总拍数应等于接收请求的拍数、互斥阻塞拍数与尾部拍数之和。

[下一篇 · 三个测试驱动](tests.md) · [目录](README.md)
