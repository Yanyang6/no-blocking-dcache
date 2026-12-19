#include "Vdcache_top.h"
#include "axi_memory.h"
#include "unit_sim.h"
#include "cache_reference.h"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>

struct Stats {
    uint64_t cycles = 0, latency = 0;
    unsigned hits = 0, writes = 0, bank = 0, miss = 0, response = 0;
};

class TopTest {
    UnitSim<Vdcache_top> sim;
    Vdcache_top& d = sim.dut;
    Reference ref;
    std::mt19937 cpu;
    uint64_t cycle = 0;
    unsigned sequence = 0;
    struct Entry { uint64_t cycle; unsigned id; Request req; };
    std::deque<Entry> history;

public:
    AxiMemory mem;
    explicit TopTest(unsigned seed) : cpu(seed + 1), mem(seed + 2) {
        std::mt19937 initial(123);
        for (auto& b : ref.bytes) b = initial();
        for (unsigned i = 0; i < BYTES; i += 4)
            mem.memory[BASE + (i & ~31u)][(i >> 2) & 7] = ref.word(BASE + i);
        d.rst_n_i = d.req_valid_i = d.resp_ready_i = 0;
        sim.step(false);
        sim.step(true);
        check(!d.req_ready_o && !d.resp_valid_o && !d.arvalid_o &&
              !d.awvalid_o && !d.wvalid_o, "reset");
        d.rst_n_i = 1;
    }

    void check(bool ok, const char* reason) const {
        if (!ok) throw std::runtime_error(reason);
    }

    void report() const {
        std::fprintf(stderr, "cycle=%llu, recent accepted requests:\n", (unsigned long long)cycle);
        for (auto& x : history)
            std::fprintf(stderr, "%llu id=%u addr=%08x data=%08x mask=%x\n",
                (unsigned long long)x.cycle, x.id, x.req.addr, x.req.data, x.req.mask);
    }

    Stats run(const std::vector<Request>& trace, bool random_cpu = false, unsigned hold = 0) {
        Stats stats;
        unsigned next = 0, done = 0, beats = 0;
        bool pending = false, aw = false, ar = false, b = false, last = false;
        bool error = mem.fail_write || mem.bad_beat >= 0;
        uint64_t progress = cycle;
        Entry active{};
        Expected expected{};
        while (done < trace.size()) {
            ++cycle;
            ++stats.cycles;
            check(cycle - progress < 256, "no handshake progress");
            check(!pending || cycle - active.cycle < 512, "CPU timeout");
            Request in = next < trace.size() ? trace[next] : Request{};
            d.req_valid_i = next < trace.size();
            d.req_id_i = sequence & 15;
            d.req_addr_i = in.addr;
            d.req_write_i = in.store();
            d.req_wdata_i = in.data;
            d.req_wstrb_i = in.mask;
            d.resp_ready_i = !hold && (!random_cpu || cpu() % 4 != 0);
            mem.drive(d);
            sim.step(false);

            bool take = d.req_valid_i && d.req_ready_o;
            bool retire = d.resp_valid_o && d.resp_ready_i;
            bool conflict = pending && expected.hit && retire && active.req.store() &&
                            d.req_valid_i && !in.store() && !((active.req.addr ^ in.addr) & 28);
            check(bool(d.req_ready_o) == (!pending || (expected.hit && retire && !conflict)),
                  "incorrect CPU admission");
            if (d.req_valid_i && !d.req_ready_o) {
                if (conflict) ++stats.bank;
                else if (d.resp_valid_o && !d.resp_ready_i) ++stats.response;
                else ++stats.miss;
            }

            // Score AW and W separately, even if all eight data beats arrive first.
            if (d.awvalid_o || d.wvalid_o || d.bvalid_i)
                check(pending && expected.writeback && !b && !ar, "unexpected writeback");
            if (d.awvalid_o) {
                check(!aw && d.awaddr_o == expected.victim && !d.awid_o, "AW address/ID");
                if (d.awready_i) aw = true;
            }
            if (d.wvalid_o) {
                check(beats < 8 && d.wdata_o == ref.word(expected.victim + beats * 4),
                      "dirty writeback word");
                if (d.wready_i) ++beats;
            }
            if (d.bvalid_i && d.bready_o) {
                check(aw && beats == 8, "early B");
                b = true;
                ++stats.writes;
            }
            if (d.arvalid_o) {
                check(pending && !expected.hit && !ar && !mem.fail_write &&
                      b == expected.writeback, "unexpected or premature refill");
                check(!d.arid_o && d.araddr_o == (active.req.addr & ~31u), "AR address/ID");
                if (d.arready_i) ar = true;
            }
            if (d.rvalid_i && d.rready_o && d.rlast_i) last = true;
            if (take || retire || (d.awvalid_o && d.awready_i) || (d.wvalid_o && d.wready_i) ||
                (d.bvalid_i && d.bready_o) || (d.arvalid_o && d.arready_i) ||
                (d.rvalid_i && d.rready_o)) progress = cycle;
            mem.sample(d);

            if (pending && expected.hit) check(d.resp_valid_o, "missing S2 hit");
            if (d.resp_valid_o) {
                check(pending && d.resp_id_o == active.id, "CPU ID/order");
                check(b == expected.writeback && last == (!expected.hit && !mem.fail_write),
                      "response before AXI completion");
                check(d.resp_error_o == error && d.resp_rdata_o == expected.word, "CPU result");
                if (hold) --hold;
            }
            // Retire the old ID before accepting a new request at the same edge.
            if (retire) {
                ++done;
                stats.latency += cycle - active.cycle;
                pending = false;
            }
            if (take) {
                check(!pending, "multiple CPU requests in flight");
                active = {cycle, sequence++ & 15, in};
                history.push_back(active);
                if (history.size() > 16) history.pop_front();
                expected = ref.accept(in, error);
                check(!error || (!expected.hit && (!mem.fail_write || expected.writeback)),
                      "fault injection missed target");
                stats.hits += expected.hit;
                pending = true;
                ++next;
                aw = ar = b = last = false;
                beats = 0;
            }
            sim.step(true);
        }
        check(stats.cycles == trace.size() + stats.miss + stats.bank + stats.response +
              (cycle - active.cycle), "cycle accounting");
        return stats;
    }

    void finish() {
        std::vector<Request> drain;
        for (unsigned i = BYTES - 16384; i < BYTES; i += 32) drain.push_back({BASE + i});
        check(!run(drain).hits, "reserved range accessed");
        d.req_valid_i = 0;
        d.resp_ready_i = 1;
        mem.drive(d);
        sim.step(false);
        check(d.req_ready_o && !d.resp_valid_o && !d.awvalid_o && !d.wvalid_o &&
              !d.arvalid_o && !d.rvalid_i && !d.bvalid_i, "not idle");
        sim.step(true);
        for (unsigned i = 0; i < BYTES; i += 4)
            check(mem.memory.at(BASE + (i & ~31u))[(i >> 2) & 7] == ref.word(BASE + i),
                  "final memory mismatch");
    }
};

static void directed(TopTest& tb) {
    constexpr uint32_t a = BASE + 0x8000, stride = 2048;
    std::vector<Request> masks{{a}, {a + 32}};
    for (unsigned i = 1; i <= 15; ++i) {
        masks.push_back({a, 0xfedcba98u * i, i});
        masks.push_back({a + 32});  // same bank, different set
        masks.push_back({a + 4});
        masks.push_back({a});
    }
    auto s = tb.run(masks, false, 4);
    tb.check(s.bank == 15 && s.hits == 60 && s.response == 4, "masks/bank/hold");
    // Four dirty ways in one set. A rejected write or failed refill must
    // preserve the old address, data and replacement state.
    for (unsigned i = 1; i < 4; ++i)
        tb.run({{a + i * stride, 0xabcdef00u + i, 15}});
    uint32_t target = a + 4 * stride;
    tb.mem.order = AxiMemory::Order::DataFirst;
    tb.mem.fail_write = true;
    tb.run({{target, 99, 15}}, false, 3);
    tb.mem.fail_write = false;
    for (int beat = 0; beat < 8; ++beat) {
        tb.mem.bad_beat = beat;
        tb.mem.order = beat % 2 ? AxiMemory::Order::Together : AxiMemory::Order::AddressFirst;
        tb.run({{target, 123, 3}}, false, 2);
    }
    tb.mem.bad_beat = -1;
    tb.mem.order = AxiMemory::Order::Random;
    tb.check(tb.run({{a}, {a + stride}, {a + 2 * stride}, {a + 3 * stride}}).hits == 4,
             "old dirty lines lost");
    tb.run({{target}, {target + 28, 0x55000000, 8}, {target + 31}});
    tb.mem.bad_beat = 7;
    tb.run({{a + 64}});
    tb.mem.bad_beat = -1;
    tb.run({{a + 64}, {a + 68}});
}

static std::vector<Request> workload(unsigned seed, unsigned count, const std::string& name) {
    std::mt19937 gen(seed);
    std::vector<Request> trace;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t offset = gen() & 0xffff;
        switch (i / 128 % 5) {
            case 0: offset &= 2047; break;                         // hot set of lines
            case 1: offset = (gen() % 8) * 2048 + (offset & 31); break;
            case 2: offset = i * 4 & 0xffff; break;
            case 3: offset = i % 2 ? trace.back().addr - BASE : offset & 4095; break;
            default: break;
        }
        unsigned mask = gen() % 5 < 2 ? 1 + gen() % 15 : 0;
        if (i / 128 % 5 == 3) mask = i % 2 ? 0 : 15;
        if (name == "hot") {
            offset = (i * 4) & 2047;
            mask = 0;
        } else if (name == "stream") {
            offset = (i * 4) & 65535;
            mask = 0;
        } else if (name == "conflict") {
            offset = (i % 8) * 2048;
            mask = 15;
        } else if (name == "random") {
            offset = gen() & 65535;
            mask = 0;
        }
        trace.push_back({BASE + offset, uint32_t(gen()), mask});
    }
    return trace;
}

int main(int argc, char** argv) {
    unsigned seed = argc > 1 ? std::stoul(argv[1]) : 12;
    unsigned count = argc > 2 ? std::stoul(argv[2]) : 50000;
    bool bench = argc > 3;
    std::string name = bench ? argv[3] : "mixed";
    std::printf("V0 seed=%u count=%u workload=%s mode=%s\n", seed, count,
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
        tb.finish();  // Excluded from all reported metrics.
        std::printf("%s PASS %s cycles=%llu hits=%u (%.2f%%) latency=%.3f req/cycle=%.6f "
                    "writes=%u bank=%u miss=%u response=%u memory match\n",
                    bench ? "P12" : "P11", name.c_str(), (unsigned long long)s.cycles, s.hits,
                    100.0 * s.hits / count, double(s.latency) / count, double(count) / s.cycles,
                    s.writes, s.bank, s.miss, s.response);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL seed=%u count=%u: %s\n", seed, count, e.what());
        tb.report();
        return 1;
    }
}
