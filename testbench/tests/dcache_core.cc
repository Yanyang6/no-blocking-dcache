#include "Vdcache_core.h"
#include "line_io.h"
#include "unit_sim.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

constexpr uint32_t BASE = 0x80000000u;
constexpr unsigned BYTES = 128 * 1024;
constexpr unsigned STRIDE = 64 * 32;  // Same set, different tag.
enum class Fault { None, Writeback, Refill };

struct Request {
    uint32_t addr;
    uint32_t data = 0;
    unsigned mask = 0;  // The generator uses zero only for loads.
    bool store() const { return mask != 0; }
};

struct Stats {
    unsigned reads = 0, writes = 0, conflicts = 0, holds = 0, completed = 0;
    uint32_t last_write = 0;
};

class CoreTest {
    UnitSim<Vdcache_core> sim;
    Vdcache_core& d = sim.dut;
    std::mt19937 rng;
    std::vector<Line> golden, memory;
    unsigned cycle = 0, sequence = 0;
    Request current{};
    unsigned id = 0;

    void drive(const Request& req) {
        // Packed cpu_req_t, low bits first: mask, data, write, address, ID.
        d.req_i[0] = (req.data << 4) | req.mask;
        d.req_i[1] = (req.addr << 5) | (unsigned(req.store()) << 4) | (req.data >> 28);
        d.req_i[2] = ((sequence & 15) << 5) | (req.addr >> 27);
    }

    void check_response(bool error) {
        auto& word = golden[(current.addr - BASE) / 32][(current.addr >> 2) & 7];
        uint32_t expected = current.store() || error ? 0 : word;
        check((d.resp_o >> 33) == id, "response ID");
        check((d.resp_o & 1) == error, "error flag");
        check(uint32_t(d.resp_o >> 1) == expected, "response word");
        // At most one request is live. Commit before accepting a same-edge load.
        if (d.resp_ready_i && current.store() && !error) {
            for (unsigned i = 0; i < 4; ++i) {
                if (!(current.mask & (1u << i))) continue;
                uint32_t bits = 0xffu << (8 * i);
                word = (word & ~bits) | (current.data & bits);
            }
        }
    }

public:
    explicit CoreTest(unsigned seed) : rng(seed), golden(BYTES / 32) {
        for (auto& line : golden)
            for (auto& word : line) word = rng();
        memory = golden;
        d.rst_n_i = 0;
        sim.step(false);
        sim.step(true);
        check(!d.resp_valid_o && !d.req_ready_o, "reset");
        d.rst_n_i = 1;
    }

    void check(bool ok, const char* why) {
        if (!ok) {
            std::fprintf(stderr, "cycle=%u accepted=%u id=%u addr=%08x: %s\n",
                         cycle, sequence, id, current.addr, why);
            std::exit(1);
        }
    }

    // Stream requests without bubbles. Fault tests issue a single failing miss.
    Stats run(const std::vector<Request>& requests, bool random = false,
              Fault fault = Fault::None, unsigned hold = 0) {
        Stats stats;
        unsigned next = 0, issue = 0, delay = 0;
        bool pending = false, miss = false, saw_write = false, saw_read = false;
        enum class Bus { Idle, Read, Write };
        Bus bus = Bus::Idle;
        uint32_t line_addr = 0;
        Line buffer{};
        while (stats.completed < requests.size()) {
            ++cycle;
            check(!pending || cycle - issue < 256, "response timeout");
            Request in = next < requests.size() ? requests[next] : Request{};
            d.req_valid_i = next < requests.size();
            drive(in);
            d.resp_ready_i = !hold && (!random || rng() % 4 != 0);
            d.rd_req_ready_i = bus == Bus::Idle && (!random || rng() % 3 != 0);
            d.wr_req_ready_i = bus == Bus::Idle && (!random || rng() % 3 != 0);
            d.rd_resp_valid_i = bus == Bus::Read && delay == 0;
            d.wr_resp_valid_i = bus == Bus::Write && delay == 0;
            put_read_response(d.rd_resp_i, buffer, 0, fault == Fault::Refill);
            d.wr_resp_i = fault == Fault::Writeback;
            sim.step(false);

            if (pending && cycle == issue + 1) miss = !d.resp_valid_o;
            bool retire = d.resp_valid_o && d.resp_ready_i;
            bool conflict = pending && !miss && retire && current.store() &&
                            d.req_valid_i && !in.store() && ((current.addr ^ in.addr) & 28) == 0;
            check(bool(d.req_ready_o) == (!pending || (!miss && retire && !conflict)),
                  "S1 admission / S2 stall");
            if (conflict) ++stats.conflicts;
            if (d.resp_valid_o) {
                check(pending && bus == Bus::Idle, "unexpected response");
                check(!miss || saw_read || (saw_write && fault == Fault::Writeback),
                      "miss completed without memory response");
                check_response(fault != Fault::None);
                if (!d.resp_ready_i) {
                    ++stats.holds;
                    if (hold) --hold;
                }
            }

            // Check the whole outgoing line even in cycles with request backpressure.
            if (d.wr_req_valid_o || d.rd_req_valid_o) {
                check(pending && miss && bus == Bus::Idle && !d.resp_valid_o, "line ownership");
                check(!(d.wr_req_valid_o && d.rd_req_valid_o), "overlapping line requests");
            }
            if (d.wr_req_valid_o) {
                check(!saw_read && !saw_write, "duplicate or late writeback");
                uint64_t header = (uint64_t(d.wr_req_o[9]) << 32) | d.wr_req_o[8];
                uint32_t addr = header >> 3;
                check(!(header & 7) && addr - BASE < BYTES && !(addr & 31), "write header");
                check(((addr ^ current.addr) & 0x7e0) == 0 && addr != (current.addr & ~31u),
                      "wrong victim set or tag");
                for (unsigned b = 0; b < 8; ++b)
                    check(d.wr_req_o[b] == golden[(addr - BASE) / 32][b], "writeback data");
                if (d.wr_req_ready_i) {
                    line_addr = stats.last_write = addr;
                    for (unsigned b = 0; b < 8; ++b) buffer[b] = d.wr_req_o[b];
                    bus = Bus::Write;
                    saw_write = true;
                    ++stats.writes;
                }
            }
            if (d.rd_req_valid_o) {
                check(!saw_read && fault != Fault::Writeback, "invalid refill");
                line_addr = current.addr & ~31u;
                check(d.rd_req_o == line_header(line_addr, 0), "refill header");
                if (d.rd_req_ready_i) {
                    buffer = memory[(line_addr - BASE) / 32];
                    bus = Bus::Read;
                    saw_read = true;
                    ++stats.reads;
                }
            }
            if (delay) --delay;
            if ((d.wr_req_valid_o && d.wr_req_ready_i) || (d.rd_req_valid_o && d.rd_req_ready_i))
                delay = random ? rng() % 8 : 0;
            if (d.wr_resp_valid_i && d.wr_resp_ready_o) {
                if (fault != Fault::Writeback) memory[(line_addr - BASE) / 32] = buffer;
                bus = Bus::Idle;
            }
            if (d.rd_resp_valid_i && d.rd_resp_ready_o) bus = Bus::Idle;
            if (retire) {
                ++stats.completed;
                pending = false;
            }
            if (d.req_valid_i && d.req_ready_o) {
                check(!pending, "lost CPU request");
                current = in;
                id = sequence++ & 15;
                ++next;
                issue = cycle;
                pending = true;
                saw_read = saw_write = miss = false;
            }
            sim.step(true);
        }
        check(!d.resp_valid_o && bus == Bus::Idle && d.req_ready_o, "not drained");
        return stats;
    }

    void finish() {
        // Eight fresh tags per set push all old dirty lines to backing memory.
        std::vector<Request> flush;
        for (unsigned i = 0; i < 8 * 64; ++i)
            flush.push_back({BASE + BYTES / 2 + i * 32});
        auto stats = run(flush, true);
        check(stats.reads == flush.size(), "unexpected hit in reserved range");
        check(golden == memory, "memory mismatch after eviction");
        std::printf("P9 Core: %u requests, %u cycles, final memory match PASS\n", sequence, cycle);
    }
};

int main(int argc, char** argv) {
    unsigned seed = argc > 1 ? std::strtoul(argv[1], nullptr, 0) : 9;
    std::printf("P9 seed=%u\n", seed);
    CoreTest tb(seed);
    constexpr uint32_t a = BASE + 0xa0;
    auto cold = tb.run({{a}, {a + 4}, {a + 8}, {a + 12}, {a + 32}});
    tb.check(cold.reads == 2 && !cold.writes, "cold and consecutive load hits");
    auto hot = tb.run({{a, 0x12345678, 15}, {a + 2, 0x00ab0000, 4}, {a + 32},
                       {a}, {a, 0xabcd, 3}, {a + 4}, {a}}, false, Fault::None, 5);
    tb.check(!hot.reads && hot.conflicts == 1 && hot.holds == 5, "store stall/parallel banks");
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
                stats.reads, stats.writes, stats.conflicts, stats.holds);
    tb.finish();
}
