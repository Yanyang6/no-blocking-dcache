#include "Vsram_1rw.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <random>
#if VM_TRACE
#include "verilated_fst_c.h"
#endif

#ifdef TAG_SRAM
constexpr unsigned width = 21, lanes = 1;
#else
constexpr unsigned width = 32, lanes = 4;
#endif
constexpr uint32_t data_mask = UINT32_MAX >> (32 - width);
constexpr unsigned all = (1u << lanes) - 1;

int main(int argc, char** argv) {
    VerilatedContext context;
    context.commandArgs(argc, argv);
    Vsram_1rw dut{&context};
#if VM_TRACE
    context.traceEverOn(true);
    VerilatedFstC trace;
    dut.trace(&trace, 1);
    trace.open("wave.fst");
#endif
    auto step = [&](bool clk) {
        dut.clk_i = clk;
        dut.eval();
#if VM_TRACE
        trace.dump(context.time());
#endif
        context.timeInc(1);
    };

    std::array<uint32_t, 64> ref{};
    std::mt19937 rng(20261219);
    auto cycle = [&](bool en, bool we, unsigned addr, uint32_t data, unsigned mask) {
        uint32_t before = dut.rdata_o;
        dut.en_i = en;
        dut.we_i = we;
        dut.addr_i = addr;
        dut.wdata_i = data & data_mask;
        dut.wmask_i = mask;
        step(false);
        if (dut.rdata_o != before) {
            std::fprintf(stderr, "Output changed before rising edge at t=%llu\n",
                         (unsigned long long)context.time());
            return false;
        }
        step(true);
        if (en && we) {
            uint32_t bits = 0;
            if (lanes == 1) {
                bits = mask ? data_mask : 0;
            } else {
                for (unsigned i = 0; i < 4; ++i)
                    if (mask & (1u << i)) bits |= 0xffu << (8 * i);
            }
            ref[addr] = (ref[addr] & ~bits) | (data & bits);
            return true;  // No read-data requirement on writes.
        }
        uint32_t expected = en ? ref[addr] : before;
        if (dut.rdata_o == expected) return true;
        std::fprintf(stderr, "t=%llu en=%d addr=%u expected=%08x got=%08x\n",
                     (unsigned long long)context.time(), en, addr, expected, dut.rdata_o);
        return false;
    };

    // Initialize all rows before checking any memory contents.
    for (unsigned a = 0; a < ref.size(); ++a)
        if (!cycle(true, true, a, rng(), all)) return 1;
    for (unsigned a = 0; a < ref.size(); ++a) {
        if (!cycle(true, false, a, 0, 0)) return 1;
        if (!cycle(false, true, a ^ 1, rng(), all)) return 1;
        for (unsigned mask = 0; mask <= all; ++mask) {
            if (!cycle(true, true, a, ~ref[a], mask)) return 1;
            if (!cycle(true, false, a, 0, 0)) return 1;
        }
    }
    for (unsigned i = 0; i < 10000; ++i) {
        const unsigned op = rng();
        const uint32_t data = rng();
        if (!cycle(op & 1, op & 2, (op >> 2) & 63, data, (op >> 8) & all)) return 1;
    }
    for (unsigned a = 0; a < ref.size(); ++a)
        if (!cycle(true, false, a, 0, 0)) return 1;
    dut.final();
#if VM_TRACE
    trace.close();
#endif
    std::printf("P2 SRAM 64x%u, %u mask bits PASS\n", width, lanes);
}
