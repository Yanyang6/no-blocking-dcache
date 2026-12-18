#include "Vdcache_plru.h"
#include "unit_sim.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>

// Use access timestamps instead of reproducing the RTL's three direction bits.
struct History {
    std::array<unsigned, 4> last{};
    unsigned candidate() const {
        unsigned base = std::max(last[0], last[1]) <= std::max(last[2], last[3]) ? 0 : 2;
        return base + (last[base] > last[base + 1]);
    }
};

int main() {
    UnitSim<Vdcache_plru> sim;
    auto& dut = sim.dut;
    std::array<History, 64> ref{};
    unsigned cycle = 0;
    auto check = [&](unsigned set) {
        auto expected = ref[set].candidate();
        if (dut.candidate_way_o != expected) {
            std::fprintf(stderr, "cycle=%u set=%u expected=%u got=%u\n",
                         cycle, set, expected, dut.candidate_way_o);
            std::exit(1);
        }
    };
    auto tick = [&](unsigned query, unsigned set, unsigned way, bool update, bool reset = false) {
        ++cycle;
        dut.rst_n_i = !reset;
        dut.query_index_i = query;
        dut.update_index_i = set;
        dut.update_way_i = way;
        dut.update_en_i = update;
        sim.step(false);
        if (!reset) check(query);
        sim.step(true);
        if (reset) ref = {};
        else if (update) ref[set].last[way] = cycle;
        check(query);
    };

    tick(0, 0, 0, true, true);
    for (unsigned set = 0; set < 64; ++set) {
        tick(set, set, 0, false);
        for (unsigned state = 0; state < 8; ++state) {
            // Touch both subtrees, visiting the more recent subtree last.
            unsigned left = (state & 2) ? 0 : 1;
            unsigned right = (state & 1) ? 2 : 3;
            for (unsigned way = 0; way < 4; ++way) {
                tick(set, set, (state & 4) ? right : left, true);
                tick(set, set, (state & 4) ? left : right, true);
                tick(set, set, way, true);
                // Access the other half to expose the updated child bit.
                tick(set, set, way ^ 2, true);
            }
        }
    }

    std::mt19937 rng(20261219);
    for (int i = 0; i < 10000; ++i) {
        unsigned v = rng();
        tick(v & 63, (v >> 6) & 63, (v >> 12) & 3, v & (1u << 14));
    }
    for (unsigned s = 0; s < 64; ++s) tick(s, 0, 0, false);
    tick(0, 0, 0, true, true);
    for (unsigned s = 0; s < 64; ++s) tick(s, 0, 0, false);
    std::puts("P3 PLRU: 64 sets x 8 states x 4 ways + 10000 random cycles PASS");
}
