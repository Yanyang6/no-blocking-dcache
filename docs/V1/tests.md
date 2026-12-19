# V1 · 三个测试驱动怎样制造并发

[Handler](../../testbench/tests/dcache_miss_handler.cc) · [Core](../../testbench/tests/dcache_core.cc) · [Top](../../testbench/tests/dcache_top.cc) · [共享 Scoreboard](scoreboard.md)

先确定测试站在哪个接口。Handler 单测可以主动撤销授权。Core 单测只能改变整行内存和 CPU 的握手。Top 单测连整行通道都看不到，要从 AXI 握手推算整行响应到达的拍。

<a id="handler"></a>
## 1. P14 · 直接控制 completion_grant_i

`make test-miss`。L15、L145 将错误和通过日志的编号更新为 P14，原来的掩码、Bank、干净和脏替换、故障组合仍然执行。

[源码 L70–85](../../testbench/tests/dcache_miss_handler.cc#L70-L85)

```cpp
unsigned stalls = 0, denied = 0;
bool wrote = false, refilled = false, done = false;
for (int t = 0; t < 128 && !done; ++t) {
    ++cycle;
    d.miss_valid_i = t == 0;
    d.wr_req_ready_i = t >= 6 && (rng() & 1);
    d.rd_req_ready_i = t >= 5 && (rng() & 1);
    d.wr_resp_valid_i = write_at >= 0 && !wrote && t > write_at + int(write_delay);
    d.wr_resp_i = wb_error;
    d.rd_resp_valid_i = refill_at >= 0 && !refilled && t > refill_at + int(read_delay);
    put_read_response(d.rd_resp_i, d.rd_resp_valid_i ? line : Line{}, 0, rd_error);
    // Hold every terminal response for three clocks. A successful
    // write must still advance to refill without a completion grant.
    bool terminal = d.rd_resp_valid_i || (d.wr_resp_valid_i && wb_error);
    d.completion_grant_i = denied >= 3;
    d.resp_ready_i = stalls >= 3;
```

- L70 每笔事务分别清零 `stalls`、`denied`。前者计 CPU 响应受阻，后者计内部整行结果等待授权。
- L77–80 根据请求接收拍和模拟延迟决定整行 Valid。结果没有握手之前不能把对应的完成标志置位。
- L81–84 在读结果或写失败出现后，先让授权保持 0 三拍。写成功不属于 `terminal`，即使授权一直为 0，也必须能继续发 Refill。
- L85 单独让 CPU 响应停三拍。把这里和 L84 设成不同控制变量，就能分别验证 Controller 保持结果和 Handler 保持 CPU 响应。

[源码 L88–97](../../testbench/tests/dcache_miss_handler.cc#L88-L97)

```cpp
sim.step(false);
check(d.busy_o == (t != 0) && d.miss_ready_o == (t == 0), "busy");
bool block = t == 1 || (wb && t >= 2 && write_at < 0) ||
             terminal || refilled || (wrote && wb_error);
check(d.s1_block_o == block, "S1 block window");
if (d.wr_resp_valid_i)
    check(d.wr_resp_ready_o == (!wb_error || denied >= 3), "write grant");
if (d.rd_resp_valid_i)
    check(d.rd_resp_ready_o == (denied >= 3), "read grant");
if (terminal && !d.completion_grant_i) ++denied;
```

L88–89 时钟为低时求值。L90–92 从外部事务时间推断 `s1_block_o`。`t==1` 是 SELECT，脏替换从第 2 拍起一直保护旧行到写请求被接收。读结果或写错误等待期间及后续 RESP 也要阻塞。L93–96 核对写成功与其他三种结束路径的不同 Ready。L97 最后增加拒绝计数，所以第 4 个有效拍才授权。

[源码 L136–146](../../testbench/tests/dcache_miss_handler.cc#L136-L146)

```cpp
        if (d.wr_resp_valid_i && d.wr_resp_ready_o) wrote = true;
        if (accept) refilled = true;
        sim.step(true);
        for (int i = 0; i < 3; ++i) d.miss_req_i[i] = 0;
    }
    check(denied == 3 && done && !d.busy_o && wrote == wb && refilled == !wb_error, "completion");
    errors += error;
}
check(installs + errors == seq, "install count");
std::printf("P14 Miss: %u transactions, %u writebacks, %u installs, %u errors PASS\n",
            seq, writes, installs, errors);
```

L136–137 都等到真正握手才更新进度。L141 保证每笔确实经历三拍拒绝、返回且释放。L144 要求安装次数与错误数加起来等于总请求数。

<a id="core"></a>
## 2. P18 · 用整行内存测试 Core

`make test-core`。V0 的 `current` 和 `pending` 只能跟一笔。现在 CPU 进度由共享 Scoreboard 维护，整行总线仍然只处理一笔事务。

[源码 L1–26](../../testbench/tests/dcache_core.cc#L1-L26)

```cpp
#include "Vdcache_core.h"
#include "line_io.h"
#include "scoreboard.h"
#include "unit_sim.h"
#include <cstdlib>
#include <random>

constexpr unsigned STRIDE = 64 * 32;
enum class Fault { None, Writeback, Refill };

class CoreTest : public Scoreboard {
    UnitSim<Vdcache_core> sim;
    Vdcache_core& d = sim.dut;
    std::mt19937 rng;
    std::vector<Line> memory;

public:
    explicit CoreTest(unsigned seed) : rng(seed), memory(BYTES / 32) {
        for (auto& x : ref.bytes) x = rng();
        for (unsigned i = 0; i < BYTES; i += 4)
            memory[i / 32][i / 4 % 8] = ref.word(BASE + i);
        d.rst_n_i = 0;
        sim.step(false);
        sim.step(true);
        check(!d.resp_valid_o && !d.req_ready_o, "reset");
        d.rst_n_i = 1;
```

L3、L8–11 使用公共请求类型、容量和参考模型。`STRIDE=2048` 保持组号与行内偏移不变，只改变 Tag。L15–21 用初始随机字节生成另一个按行保存的下游内存。后续参考内存跟 CPU 请求更新，下游内存只在写回成功后更新。

[源码 L29–44](../../testbench/tests/dcache_core.cc#L29-L44)

```cpp
// Only the first request of a fault trace fails. Other requests are hits.
Stats run(const std::vector<Request>& requests, bool random = false,
          Fault fault = Fault::None, unsigned hold = 0, unsigned latency = 0) {
    Stats st;
    unsigned next = 0, delay = 0;
    enum class Bus { Idle, Read, Write };
    Bus bus = Bus::Idle;
    bool saw_write = false, saw_read = false, wb_done = false;
    uint32_t line_addr = 0;
    Line buffer{};
    while (st.completed < requests.size()) {
        Request in = next < requests.size() ? requests[next] : Request{};
        d.req_valid_i = next < requests.size();
        d.req_i[0] = (in.data << 4) | in.mask;
        d.req_i[1] = (in.addr << 5) | (unsigned(in.store()) << 4) | (in.data >> 28);
        d.req_i[2] = (id() << 5) | (in.addr >> 27);
```

L29–31 的 `hold` 控制 CPU 反压，`latency` 让定向测试能指定内存等待拍数。L32–39 用 `completed` 判断整轮完成，`next` 仅表示下一笔待发请求。L42–44 对应 packed 请求的低 32 位、中间 32 位和高位。ID 由 `id()` 选择，避免覆盖尚未返回的旧请求。

[源码 L45–63](../../testbench/tests/dcache_core.cc#L45-L63)

```cpp
d.resp_ready_i = !hold && (!random || rng() % 4 != 0);
d.rd_req_ready_i = bus == Bus::Idle && (!random || rng() % 3 != 0);
d.wr_req_ready_i = bus == Bus::Idle && (!random || rng() % 3 != 0);
d.rd_resp_valid_i = bus == Bus::Read && delay == 0;
d.wr_resp_valid_i = bus == Bus::Write && delay == 0;
put_read_response(d.rd_resp_i, buffer, 0, fault == Fault::Refill);
d.wr_resp_i = fault == Fault::Writeback;
sim.step(false);

bool terminal = d.rd_resp_valid_i || (d.wr_resp_valid_i && d.wr_resp_i);
bool waiting = d.wr_req_valid_o;
if (terminal) check((d.rd_resp_valid_i ? d.rd_resp_ready_o : d.wr_resp_ready_o)
                    == !hit(), "completion grant");
if (d.wr_resp_valid_i && !d.wr_resp_i) check(d.wr_resp_ready_o, "write success stalled");
if (d.resp_valid_o && hold) --hold;
if (delay) --delay;
if (d.wr_req_valid_o || d.rd_req_valid_o)
    check(bus == Bus::Idle && !(d.wr_req_valid_o && d.rd_req_valid_o),
          "overlapping line requests");
```

L45–52 只在总线空闲时接收新的读写请求。`d.wr_resp_i` 是打包信号，此处事务 ID 固定为 0，测试只写入最低位错误标志。L54 因此能用整个值判断写错误。L55 让共享模型知道写请求是否还停在 WB_REQ。L56–58 要求结束响应的 Ready 等于 `!hit()`，并单独验证写成功不受限制。L59–63 更新等待计数并排除重叠的整行请求。

[源码 L64–92](../../testbench/tests/dcache_core.cc#L64-L92)

```cpp
if (d.wr_req_valid_o) {
    const auto& e = owner().expected;
    check(!saw_read && !saw_write && e.writeback, "unexpected writeback");
    uint64_t header = (uint64_t(d.wr_req_o[9]) << 32) | d.wr_req_o[8];
    check(header == line_header(e.victim, 0), "write header");
    for (unsigned b = 0; b < 8; ++b)
        check(d.wr_req_o[b] == ref.word(e.victim + b * 4), "write data");
    if (d.wr_req_ready_i) {
        line_addr = st.last_write = e.victim;
        for (unsigned b = 0; b < 8; ++b) buffer[b] = d.wr_req_o[b];
        bus = Bus::Write;
        saw_write = true;
        ++st.writes;
        delay = random ? rng() % 8 : latency;
    }
}
if (d.rd_req_valid_o) {
    check(!saw_read && fault != Fault::Writeback &&
          wb_done == owner().expected.writeback, "invalid refill");
    line_addr = owner().req.addr & ~31u;
    check(d.rd_req_o == line_header(line_addr, 0), "refill header");
    if (d.rd_req_ready_i) {
        buffer = memory.at((line_addr - BASE) / 32);
        bus = Bus::Read;
        saw_read = true;
        ++st.reads;
        delay = random ? rng() % 8 : latency;
    }
}
```

- L65–70 用 `owner()` 找 A 的预期 Victim。先核对写回是否必要，再拼出跨两个 C++ 存储字的地址与 ID，最后检查全部 8 个 Word。不能拿后来进入 S2 的 C 当作总线请求来源。
- L71–77 写请求握手后才复制旧行并启动延迟，保留精确旧地址供定向检查。
- L80–84 要求写回是否已完成与参考模型的脏替换判断一致。写失败后禁止发读。`& ~31u` 清掉 5 位行内偏移。
- L85–90 在读请求握手时锁存整行结果。随机等待 0～7 拍，定向模式用传入的固定值。

[源码 L93–110](../../testbench/tests/dcache_core.cc#L93-L110)

```cpp
    if (d.wr_resp_valid_i && d.wr_resp_ready_o) {
        if (!d.wr_resp_i) memory.at((line_addr - BASE) / 32) = buffer;
        bus = Bus::Idle;
        wb_done = true;
    }
    if (d.rd_resp_valid_i && d.rd_resp_ready_o) bus = Bus::Idle;
    if (step(st, in, d.req_valid_i, d.req_ready_o, !next && fault != Fault::None,
             d.resp_valid_o, d.resp_ready_i, d.resp_o >> 33, uint32_t(d.resp_o >> 1),
             d.resp_o & 1, terminal, waiting)) {
        check(bus == Bus::Idle && (saw_read || (wb_done && d.wr_resp_i)), "early CPU response");
        saw_read = saw_write = wb_done = false;
    }
    if (d.req_valid_i && d.req_ready_o) ++next;
    sim.step(true);
}
finish_run(st, requests.size());
check(!d.resp_valid_o && bus == Bus::Idle && d.req_ready_o, "not drained");
return st;
```

L93–98 接收写响应时成功才修改内存，读响应也要等 Ready 才能释放总线。L99–101 从打包响应提取 ID、Word 和错误位，故障只施加给测试序列的首笔。L102–103 仅在一笔 Miss 的 CPU 响应完成后重置总线历史。L105–109 先记录握手再打上升沿，最后检查没有残余请求。

[末尾比较与原有用例 L113–155](../../testbench/tests/dcache_core.cc#L113-L155) 仍用 512 个新行强制替换，逐 Word 比较两份内存。L124 改用函数级 try，L133 用共享的 `bank` 计数。预热、所有权移交、失败后重试依次执行，后面的用例复用已装入的行。

### 为什么特意构造 dirty_c

[源码 L156–182](../../testbench/tests/dcache_core.cc#L156-L182)

```cpp
// A misses in an empty set, B hits in a set with a different Valid
// vector, and C misses while A is still pending. B must return first.
auto abc = tb.run({{BASE + 96}, {a}, {BASE + 128}, {a}}, false, Fault::None, 0, 4);
tb.check(abc.under && abc.queued && abc.full, "hit-under-miss / frozen second miss");
auto same = tb.run({{a + 5 * STRIDE}, {a}});
tb.check(same.same_set && !same.under, "same set escaped");
// A one-cycle line response collides with an independently stalled hit.
for (auto fault : {Fault::None, Fault::Refill}) {
    auto race = tb.run({{BASE + (fault == Fault::None ? 256u : 224u)},
                        {BASE + 64, 0x12345678, 15}}, false, fault, 5);
    tb.check(race.overlaps == 6 && race.under == 1, "refill vs held store hit");
}

constexpr uint32_t victim_set = BASE + 320;
for (unsigned i = 0; i < 4; ++i)
    tb.run({{victim_set + i * STRIDE, i + 1, 15}});
auto write_fault = tb.run({{victim_set + 4 * STRIDE}, {BASE + 64}},
                          false, Fault::Writeback, 5, 1);
tb.check(write_fault.overlaps == 6 && write_fault.under == 1 && !write_fault.reads,
         "failed writeback vs held hit");

// A installs in Way 0 of a different set while C is frozen in S2.
// C must still write back the original Way 0 tag and all eight words.
auto dirty_c = tb.run({{BASE + 352}, {BASE + 64}, {victim_set + 4 * STRIDE}},
                      false, Fault::None, 0, 4);
tb.check(dirty_c.queued == 1 && dirty_c.writes == 1 &&
         dirty_c.last_write == victim_set, "lost frozen victim tag");
```

| 源码 | 场景与检查 |
|---|---|
| L156–159 | A 缺失于空组，B 命中另一个组，C 是第二笔 Miss。加 4 拍延迟，让 C 有机会在 A 的结果到达前占住 S2。最后再送一笔，以观察入口确实被 C 阻塞 |
| L160–161 | 两地址只差整倍数 STRIDE，同组不同 Tag 也必须挡住 |
| L162–167 | 读成功和读失败分别撞上 Store Hit。5 拍反压加握手拍共 6 拍重叠，实际只返回一次 Hit |
| L169–175 | 写满同组四路，发第五个地址并注入写失败。给写结果增加一拍延迟让 Hit 进入，确认没有错误地发起 Refill |
| L177–182 | 前一例失败后旧脏行仍在。A 安装到另一组的 Way 0，冻结的 C 恢复后必须写回原地址 `victim_set`。若写周期破坏了保持的 Tag，这里会查出错地址 |

[L184–201](../../testbench/tests/dcache_core.cc#L184-L201) 混合阶段再检查同组阻塞、Hit-under-Miss、MSHR 满、结束响应与 Hit 竞争都真实出现过。异常返回非零，避免构建把失败当成功。

<a id="top"></a>
## 3. P19 · 从真实 AXI 通道推算内部时序

`make test-top ARGS="42 50000"`。顶层看不到 `rd_resp_valid_i`，所以 L49 是阅读这一段的关键。

[源码 L1–20](../../testbench/tests/dcache_top.cc#L1-L20)

```cpp
#include "Vdcache_top.h"
#include "axi_memory.h"
#include "unit_sim.h"
#include "scoreboard.h"
#include <cstdio>
#include <cstdlib>
#include <string>

class TopTest : public Scoreboard {
    UnitSim<Vdcache_top> sim;
    Vdcache_top& d = sim.dut;
    std::mt19937 cpu;

public:
    AxiMemory mem;
    explicit TopTest(unsigned seed) : cpu(seed + 1), mem(seed + 2) {
        std::mt19937 initial(123);
        for (auto& b : ref.bytes) b = initial();
        for (unsigned i = 0; i < BYTES; i += 4)
            mem.memory[BASE + (i & ~31u)][(i >> 2) & 7] = ref.word(BASE + i);
```

L4、L9 复用检查器，移除旧版单笔活动记录、独立的历史队列和延迟计数。L15–20 保留单笔 AXI Slave 和固定种子 123 的内存初值。

[源码 L29–49](../../testbench/tests/dcache_top.cc#L29-L49)

```cpp
Stats run(const std::vector<Request>& trace, bool random_cpu = false, unsigned hold = 0) {
    Stats st;
    unsigned next = 0, beats = 0;
    bool aw = false, ar = false, b = false, last = false;
    bool fault = mem.fail_write || mem.bad_beat >= 0;
    uint64_t progress = cycle;
    while (st.completed < trace.size()) {
        check(cycle - progress < 256, "no handshake progress");
        Request in = next < trace.size() ? trace[next] : Request{};
        d.req_valid_i = next < trace.size();
        d.req_id_i = id();
        d.req_addr_i = in.addr;
        d.req_write_i = in.store();
        d.req_wdata_i = in.data;
        d.req_wstrb_i = in.mask;
        d.resp_ready_i = !hold && (!random_cpu || cpu() % 4 != 0);
        mem.drive(d);
        sim.step(false);

        // The controller offers a line response one cycle after RLAST/B.
        bool terminal = last || (b && mem.fail_write);
```

L30–35 保存一笔 AXI 写的 AW、W 计数、B 和一笔读的 AR、RLAST。L36 超过进度窗口就报错。L39 使用可回绕的空闲 ID。L44–46 驱动后在上升沿前采样。**L49 先读旧的 last、b**，后面才更新本拍握手。若本拍收到 RLAST，P7 在拍末转到 RD_RESP，下一拍 Handler 才看到结果。写失败同理。

[源码 L50–83](../../testbench/tests/dcache_top.cc#L50-L83)

```cpp
if (d.awvalid_o || d.wvalid_o || d.bvalid_i)
    check(owner().expected.writeback && !b && !ar, "unexpected writeback");
if (d.awvalid_o) {
    check(!aw && d.awaddr_o == owner().expected.victim && !d.awid_o, "AW address/ID");
    if (d.awready_i) aw = true;
}
// W may precede AW. The reference knows the victim independently.
if (d.wvalid_o) {
    check(beats < 8 && d.wdata_o == ref.word(owner().expected.victim + beats * 4),
          "dirty writeback word");
    if (d.wready_i) ++beats;
}
if (d.bvalid_i && d.bready_o) {
    check(aw && beats == 8, "early B");
    b = true;
    ++st.writes;
}
if (d.arvalid_o) {
    check(!ar && !mem.fail_write && b == owner().expected.writeback,
          "unexpected or premature refill");
    check(!d.arid_o && d.araddr_o == (owner().req.addr & ~31u), "AR address/ID");
    if (d.arready_i) ar = true;
}
if (d.rvalid_i && d.rready_o && d.rlast_i) {
    check(ar && !last, "unexpected RLAST");
    last = true;
    ++st.reads;
}
if ((d.req_valid_i && d.req_ready_o) || (d.resp_valid_o && d.resp_ready_i) ||
    (d.awvalid_o && d.awready_i) || (d.wvalid_o && d.wready_i) ||
    (d.bvalid_i && d.bready_o) || (d.arvalid_o && d.arready_i) ||
    (d.rvalid_i && d.rready_o)) progress = cycle;
mem.sample(d);

```

- L50–55 检查本次写回属于 MSHR，地址匹配，AW 只接收一次。
- L56–61 即使 W 先于 AW 到达，也能按预测的旧行地址检查第 `beats` 个 Word。反压期间同一拍号重复核对。
- L62–66 只有 AW 和 8 个 W 都完成才能收 B。成功 B 不要求结束 Miss。
- L67–76 若需要写回，必须先收到成功 B 才能读。行首地址来自 MSHR，最后一个 R 握手才统计一次读。
- L78–82 任一 CPU 或 AXI 握手都算全局进展。单笔超时另外由 Scoreboard 检查，避免其他请求持续完成掩盖一笔丢失的请求。

[源码 L84–95](../../testbench/tests/dcache_top.cc#L84-L95)

```cpp
        if (d.resp_valid_o && hold) --hold;
        if (step(st, in, d.req_valid_i, d.req_ready_o, !next && fault, d.resp_valid_o,
                 d.resp_ready_i, d.resp_id_o, d.resp_rdata_o, d.resp_error_o, terminal)) {
            aw = ar = b = last = false;
            beats = 0;
        }
        if (d.req_valid_i && d.req_ready_o) ++next;
        sim.step(true);
    }
    finish_run(st, trace.size());
    return st;
}
```

L85–89 的 `step` 只有在 Miss 的 CPU 响应握手时返回 true。此时清除 AXI 历史。`last` 或失败的 `b` 在内部结果已消费、CPU 仍处于 RESP 时还可能保留，因此 Scoreboard 只在没有 CPU Valid 时设置下一拍的 `responding`。L90–94 按请求握手推进，所有响应完成后再核对计数。

### 定向用例与计数器

[源码 L114–153](../../testbench/tests/dcache_top.cc#L114-L153)

```cpp
static void directed(TopTest& tb) {
    constexpr uint32_t a = BASE + 0x8000, stride = 2048;
    tb.run({{a}, {a + 32}});
    std::vector<Request> masks;
    for (unsigned i = 1; i <= 15; ++i) {
        masks.push_back({a, 0xfedcba98u * i, i});
        masks.push_back({a + 32});  // same bank, different set
        masks.push_back({a + 4});
        masks.push_back({a});
    }
    auto s = tb.run(masks, false, 4);
    tb.check(s.bank == 15 && s.hits == 60 && s.holds == 4, "masks/bank/hold");
    // Four dirty ways in one set. A rejected write or failed refill must
    // preserve the old address, data and replacement state.
    for (unsigned i = 1; i < 4; ++i)
        tb.run({{a + i * stride, 0xabcdef00u + i, 15}});
    uint32_t target = a + 4 * stride;
    tb.mem.ready_percent = 100;  // Bound the delay in the two collision tests.
    tb.mem.order = AxiMemory::Order::DataFirst;
    tb.mem.fail_write = true;
    // Keep a younger hit under CPU backpressure across the failed B.
    auto bad_b = tb.run({{target, 99, 15}, {a + 32}}, false, 40);
    tb.check(bad_b.under && bad_b.overlaps && !bad_b.reads, "write fault arbitration");
    tb.mem.fail_write = false;
    for (int beat = 0; beat < 8; ++beat) {
        tb.mem.bad_beat = beat;
        tb.mem.order = beat % 2 ? AxiMemory::Order::Together : AxiMemory::Order::AddressFirst;
        auto bad_r = tb.run({{target, 123, 3}, {a + 32}}, false, 64);
        tb.check(bad_r.under && bad_r.overlaps && bad_r.reads == 1, "read fault arbitration");
    }
    tb.mem.bad_beat = -1;
    tb.mem.ready_percent = 65;
    tb.mem.order = AxiMemory::Order::Random;
    tb.check(tb.run({{a}, {a + stride}, {a + 2 * stride}, {a + 3 * stride}}).hits == 4,
             "old dirty lines lost");
    tb.run({{target}, {target + 28, 0x55000000, 8}, {target + 31}});
    tb.mem.bad_beat = 7;
    tb.run({{a + 64}});
    tb.mem.bad_beat = -1;
    tb.run({{a + 64}, {a + 68}});
```

L116 先单独预热两行，使 L125 能精确数出 15 次 Bank 冲突，避免预热 Miss 与同组阻塞混在一起。L131–136 让 8 个 W 都先于 AW，旧行写失败时插入异组 Hit 并暂停 CPU。L138–145 遍历全部错误 beat，交替覆盖 AW 先到和 AW 与最后一个 W 同到。随后恢复随机就绪率，检查原行和重试。

[源码 L154–167](../../testbench/tests/dcache_top.cc#L154-L167)

```cpp

auto abc = tb.run({{a + 96}, {a + 32}, {a + 128}, {a + 64}});
tb.check(abc.under && abc.queued && abc.full, "B before A, frozen C");
// The MSHR ID must not be reused when the other IDs wrap around.
std::vector<Request> burst{{a + 160}};
for (unsigned i = 0; i < 128; ++i) burst.push_back({a + 32, i, 15});
tb.mem.fixed_delay = true;
tb.mem.latency = 40;
auto stream = tb.run(burst);
tb.mem.fixed_delay = false;
tb.mem.latency = 4;
tb.check(stream.under > 16 && stream.overlaps == 1, "ID wrap / fill starvation");
auto same = tb.run({{a + 192}, {a + 192 + stride}});
tb.check(same.same_set && !same.under, "set protection");
```

L155–156 在 AXI 延迟下再次检查 B 先于 A、C 等待。L158–165 在长 Miss 后连续发送 128 个热行 Store，要求超过 16 个 Hit 在 A 之前完成，触发 4 bit ID 回绕。结束响应出现时只能与一个已在 S2 的 Hit 重叠一拍。L166–167 单独检查同一 Set 被保护。

[性能计数与对比脚本](benchmark.md) · [目录](README.md)
