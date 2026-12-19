#pragma once

#include "line_io.h"
#include <random>
#include <unordered_map>

// V0 AXI slave for aligned, full-strobe cache lines. One outstanding burst.
// Call drive before eval, then sample once with settled pre-edge signals.
class AxiMemory {
public:
    enum class Order { Random, AddressFirst, DataFirst, Together };
    Order order = Order::Random;
    unsigned latency = 4, gap = 2, ready_percent = 65;
    bool fixed_delay = false;
    int bad_beat = -1;
    bool fail_write = false;
    unsigned reads = 0, writes = 0;
    std::unordered_map<uint32_t, Line> memory;

    explicit AxiMemory(unsigned seed) : rng(seed) {}

    template<class Dut>
    void drive(Dut& d) {
        bool random = order == Order::Random;
        d.arready_i = !reading && !aw && !wc && !responding && ready();
        d.awready_i = !reading && !aw && !responding &&
            (random ? ready() : order == Order::AddressFirst ||
             (order == Order::DataFirst ? wc == 8 : wc == 7));
        d.wready_i = !reading && !responding && wc < 8 &&
            (random ? ready() : order != Order::AddressFirst || aw);

        d.rvalid_i = reading && delay == 0;
        d.rid_i = id;
        d.rdata_i = reading ? memory.at(addr)[rc] : 0;
        d.rresp_i = int(rc) == bad_beat ? 2 : 0;
        d.rlast_i = rc == 7;
        d.bvalid_i = responding && delay == 0;
        d.bid_i = id;
        d.bresp_i = fail_write ? 3 : 0;
    }

    template<class Dut>
    void sample(const Dut& d) {
        if (delay) --delay;
        if (d.arvalid_o && d.arready_i) {
            check_address(d.araddr_o, d.arlen_o, d.arsize_o, d.arburst_o);
            addr = d.araddr_o;
            id = d.arid_o;
            memory.try_emplace(addr, Line{});
            reading = true;
            rc = 0;
            delay = wait(latency);
        }
        if (d.rvalid_i && d.rready_o) {
            if (++rc == 8) {
                reading = false;
                ++reads;
            } else delay = wait(gap);
        }
        if (d.awvalid_o && d.awready_i) {
            check_address(d.awaddr_o, d.awlen_o, d.awsize_o, d.awburst_o);
            addr = d.awaddr_o;
            id = d.awid_o;
            aw = true;
        }
        if (d.wvalid_o && d.wready_i) {
            if (d.wstrb_o != 15 || d.wlast_o != (wc == 7))
                throw std::runtime_error("bad WSTRB or WLAST");
            buffer[wc++] = d.wdata_o;
        }
        if (aw && wc == 8 && !responding) {
            // Fault injection models a rejected write with no memory update.
            if (!fail_write) memory[addr] = buffer;
            responding = true;
            delay = wait(latency);
        }
        if (d.bvalid_i && d.bready_o) {
            aw = responding = false;
            wc = 0;
            ++writes;
        }
    }

private:
    std::mt19937 rng;
    bool reading = false, aw = false, responding = false;
    unsigned rc = 0, wc = 0, id = 0, delay = 0;
    uint32_t addr = 0;
    Line buffer{};
    bool ready() { return rng() % 100 < ready_percent; }
    unsigned wait(unsigned max) { return fixed_delay ? max : rng() % (max + 1); }
    void check_address(uint32_t a, unsigned len, unsigned size, unsigned burst) {
        if ((a & 31) || len != 7 || size != 2 || burst != 1)
            throw std::runtime_error("invalid cache line burst");
    }
};
