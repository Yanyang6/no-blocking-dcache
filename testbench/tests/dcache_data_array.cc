#include "Vdcache_data_array.h"
#include "unit_sim.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

enum class Op { Idle, Load, Store, Both, Victim, Refill };

int main() {
    UnitSim<Vdcache_data_array> sim;
    auto& dut = sim.dut;
    using Line = std::array<uint32_t, 8>;
    std::array<std::array<Line, 4>, 64> ref{};
    std::mt19937 rng(6);
    unsigned cycle = 0;
    int word_set = -1, line_set = -1;
    unsigned s2_bank = 0, victim = 0;

    auto compare = [&](unsigned s, unsigned w, unsigned b, uint32_t got) {
        if (got != ref[s][w][b]) {
            std::fprintf(stderr, "cycle=%u set=%u way=%u bank=%u expected=%08x got=%08x\n",
                         cycle, s, w, b, ref[s][w][b], got);
            std::exit(1);
        }
    };
    auto check = [&]() {
        if (word_set >= 0)
            for (unsigned w = 0; w < 4; ++w)
                compare(word_set, w, s2_bank, dut.read_words_o[w]);
        if (line_set >= 0)
            for (unsigned b = 0; b < 8; ++b)
                compare(line_set, victim, b, dut.read_line_o[b]);
    };

    // For Both, set/bank select the store and load_set/load_bank select the load.
    auto tick = [&](Op op, unsigned set, unsigned way = 0, unsigned bank = 0,
                    unsigned mask = 15, unsigned load_set = 0, unsigned load_bank = 0) {
        ++cycle;
        dut.word_read_en_i = op == Op::Load || op == Op::Both;
        dut.word_write_en_i = op == Op::Store || op == Op::Both;
        dut.line_read_en_i = op == Op::Victim;
        dut.line_write_en_i = op == Op::Refill;
        dut.word_read_index_i = op == Op::Both ? load_set : set;
        dut.word_read_bank_i = op == Op::Both ? load_bank : bank;
        dut.word_write_index_i = set;
        dut.word_write_way_i = way;
        dut.word_write_bank_i = bank;
        dut.word_write_mask_i = mask;
        dut.word_write_data_i = ~ref[set][way][bank];
        dut.line_read_index_i = set;
        dut.line_write_index_i = set;
        if (op == Op::Refill || op == Op::Victim) {
            victim = way;
            line_set = -1;  // Starting a different miss may change the output mux.
        }
        dut.victim_way_i = victim;
        for (unsigned b = 0; b < 8; ++b) dut.line_write_data_i[b] = rng();
        sim.step(false);
        check();  // Previous S2 result while S1 drives a new set/bank.

        if (op != Op::Idle) word_set = line_set = -1;
        if (dut.word_read_en_i) {
            word_set = dut.word_read_index_i;
            s2_bank = dut.word_read_bank_i;
        }
        if (dut.line_read_en_i) line_set = set;
        // Drive the S2 mux selector for the rising-edge evaluation and FST dump.
        dut.s2_bank_i = s2_bank;
        sim.step(true);
        if (dut.line_write_en_i)
            for (unsigned b = 0; b < 8; ++b) ref[set][way][b] = dut.line_write_data_i[b];
        if (dut.word_write_en_i) {
            // The test always drives the complement, so only enabled bytes flip.
            for (unsigned byte = 0; byte < 4; ++byte)
                if (mask & (1u << byte)) ref[set][way][bank] ^= 0xffu << (8 * byte);
        }
        check();
    };

    for (unsigned s = 0; s < 64; ++s)
        for (unsigned w = 0; w < 4; ++w) tick(Op::Refill, s, w);
    for (unsigned s = 0; s < 64; ++s)
        for (unsigned b = 0; b < 8; ++b) tick(Op::Load, s, 0, b);
    for (unsigned b = 0; b < 8; ++b) tick(Op::Idle, 63 - b, 0, b);

    for (unsigned w = 0; w < 4; ++w) {
        for (unsigned b = 0; b < 8; ++b) {
            for (unsigned mask = 0; mask < 16; ++mask) {
                tick(Op::Store, 5, w, b, mask);
                tick(Op::Victim, 5, w);
            }
            for (unsigned r = 0; r < 8; ++r) {
                if (r == b) continue;
                tick(Op::Both, 10, w, b, 15, 10, r);
                tick(Op::Load, 10, 0, b);
                tick(Op::Both, 10, w, b, 15, 57, r);
                tick(Op::Load, 10, 0, b);
            }
        }
    }
    tick(Op::Victim, 10, 3);
    for (unsigned b = 0; b < 8; ++b) tick(Op::Idle, b, 0, b);
    for (int i = 0; i < 10000; ++i) {
        unsigned v = rng();
        unsigned b = v & 7, r = (b + 1 + rng() % 7) % 8;
        tick(static_cast<Op>(rng() % 6), (v >> 3) & 63, (v >> 9) & 3, b,
             (v >> 11) & 15, (v >> 15) & 63, r);
    }
    for (unsigned s = 0; s < 64; ++s)
        for (unsigned w = 0; w < 4; ++w) tick(Op::Victim, s, w);
    std::puts("P6 Data Array: all masks, distinct bank pairs + 10000 random cycles PASS");
}
