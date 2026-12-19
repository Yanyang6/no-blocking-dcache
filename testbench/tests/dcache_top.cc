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
        d.rst_n_i = d.req_valid_i = d.resp_ready_i = 0;
        sim.step(false);
        sim.step(true);
        check(!d.req_ready_o && !d.resp_valid_o && !d.arvalid_o &&
              !d.awvalid_o && !d.wvalid_o, "reset");
        d.rst_n_i = 1;
    }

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

            if (d.resp_valid_o && hold) --hold;
            if (step(st, in, d.req_valid_i, d.req_ready_o, !next && fault, d.resp_valid_o,
                     d.resp_ready_i, d.resp_id_o, d.resp_rdata_o, d.resp_error_o, terminal)) {
                aw = ar = b = last = false;
                beats = 0;
            }
            if (d.req_valid_i && d.req_ready_o) ++next;
            sim.step(true);
            sample_perf(st);
        }
        finish_run(st, trace.size());
        return st;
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
