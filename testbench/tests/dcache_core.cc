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
    }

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
            sample_perf(st);
        }
        finish_run(st, requests.size());
        check(!d.resp_valid_o && bus == Bus::Idle && d.req_ready_o, "not drained");
        return st;
    }

    void finish() {
        std::vector<Request> flush;
        for (unsigned i = 0; i < 8 * 64; ++i)
            flush.push_back({BASE + BYTES / 2 + i * 32});
        check(run(flush, true).reads == flush.size(), "unexpected hit in reserved range");
        for (unsigned i = 0; i < BYTES; i += 4)
            check(ref.word(BASE + i) == memory[i / 32][i / 4 % 8], "memory mismatch");
        std::printf("P18 Core: %llu cycles, final memory match PASS\n", (unsigned long long)cycle);
    }
};

int main(int argc, char** argv) try {
    unsigned seed = argc > 1 ? std::strtoul(argv[1], nullptr, 0) : 9;
    std::printf("P18 seed=%u\n", seed);
    CoreTest tb(seed);
    constexpr uint32_t a = BASE + 0xa0;
    auto cold = tb.run({{a}, {a + 4}, {a + 8}, {a + 12}, {a + 32}});
    tb.check(cold.reads == 2 && !cold.writes, "cold and consecutive load hits");
    auto hot = tb.run({{a, 0x12345678, 15}, {a + 2, 0x00ab0000, 4}, {a + 32},
                       {a}, {a, 0xabcd, 3}, {a + 4}, {a}}, false, Fault::None, 5);
    tb.check(!hot.reads && hot.bank == 1 && hot.holds == 5, "store stall/parallel banks");
    auto stalled = tb.run({{a}, {a + 12}}, false, Fault::None, 7);
    tb.check(!stalled.reads && stalled.holds == 7, "load hold");

    // Fill ways 1..3, touch way 0. PLRU now targets dirty way 2.
    constexpr uint32_t e = a + 4 * STRIDE;
    auto fill = tb.run({{a + STRIDE}, {a + 2 * STRIDE, 0x98765432, 5},
                        {a + 3 * STRIDE}, {a}});
    tb.check(fill.reads == 3 && !fill.writes, "invalid way preference");
    for (auto fault : {Fault::Writeback, Fault::Refill}) {
        auto err = tb.run({{e, 42, 15}}, false, fault, 3);
        tb.check(err.writes == 1 && err.last_write == a + 2 * STRIDE &&
                 err.reads == unsigned(fault == Fault::Refill), "failed dirty replacement");
    }
    tb.check(tb.run({{a + 2 * STRIDE}}).reads == 0, "old dirty line lost");
    auto retry = tb.run({{e}, {e}}, false, Fault::None, 4);
    tb.check(retry.reads == 1 && !retry.writes && retry.holds == 4, "clean eviction/retry");

    // A failed clean load must not install the response or cause a writeback.
    auto failed_load = tb.run({{BASE + 64}}, false, Fault::Refill, 2);
    tb.check(failed_load.reads == 1 && !failed_load.writes, "clean refill fault");
    tb.check(tb.run({{BASE + 64}, {BASE + 68}}).reads == 1, "failed load installed");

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

    std::mt19937 gen(seed + 1);
    std::vector<Request> random;
    for (int i = 0; i < 20000; ++i) {
        uint32_t v = gen();
        uint32_t addr = BASE + (v & ((v & (1u << 20)) ? 0xffff : 0x7ff));
        if (i && i % 7 == 0) addr = random.back().addr;
        unsigned mask = gen() % 2 ? 1 + gen() % 15 : 0;
        random.push_back({addr, uint32_t(gen()), mask});
    }
    auto stats = tb.run(random, true);
    std::printf("Random: reads=%u writes=%u bank stalls=%u response stalls=%u\n",
                stats.reads, stats.writes, stats.bank, stats.holds);
    tb.check(stats.under && stats.same_set && stats.full && stats.overlaps, "coverage");
    tb.finish();
} catch (const std::exception& e) {
    std::fprintf(stderr, "Core failure: %s\n", e.what());
    return 1;
}
