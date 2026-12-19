#include "Vdcache_tag_array.h"
#include "unit_sim.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

enum class Op { Idle, Read, Write };

int main() {
    UnitSim<Vdcache_tag_array> sim;
    auto& dut = sim.dut;
    using Tags = std::array<uint32_t, 4>;
    std::array<Tags, 64> ref{};
    std::mt19937 rng(5);
    unsigned cycle = 0;
    int held = -1;
    auto check = [&]() {
        if (held < 0) return;
        for (unsigned w = 0; w < 4; ++w) {
            if (dut.read_tags_o[w] != ref[held][w]) {
                std::fprintf(stderr, "cycle=%u set=%d way=%u expected=%x got=%x\n",
                             cycle, held, w, ref[held][w], dut.read_tags_o[w]);
                std::exit(1);
            }
        }
    };
    auto tick = [&](Op op, unsigned set, unsigned way = 0) {
        ++cycle;
        dut.read_en_i = op == Op::Read;
        dut.write_en_i = op == Op::Write;
        dut.read_index_i = dut.read_en_i ? set : rng() % 64;
        dut.write_index_i = dut.write_en_i ? set : rng() % 64;
        dut.write_way_i = way;
        dut.write_tag_i = rng() & 0x1fffff;
        sim.step(false);
        check();  // A new address must not change the previous synchronous read.
        sim.step(true);
        if (op == Op::Read) held = set;
        if (op == Op::Write) {
            ref[set][way] = dut.write_tag_i;
            held = -1;  // Read data is unspecified on writes.
        }
        check();
    };

    for (unsigned s = 0; s < 64; ++s)
        for (unsigned w = 0; w < 4; ++w) tick(Op::Write, s, w);
    for (unsigned s = 0; s < 64; ++s) {
        tick(Op::Read, s);
        for (int stall = 0; stall < 4; ++stall) tick(Op::Idle, 0);
        for (unsigned w = 0; w < 4; ++w) {
            tick(Op::Write, s, w);
            tick(Op::Read, s);
        }
    }
    for (int i = 0; i < 10000; ++i) {
        unsigned v = rng();
        tick(static_cast<Op>(v % 3), (v >> 8) & 63, (v >> 16) & 3);
    }
    for (unsigned s = 0; s < 64; ++s) tick(Op::Read, s);
    std::puts("P5 Tag Array: 64 sets x 4 ways + 10000 random cycles PASS");
}
