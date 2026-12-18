#include "Vdcache_metadata.h"
#include "unit_sim.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>

enum class Op { Idle, LoadInstall, StoreInstall, StoreHit };

int main() {
    UnitSim<Vdcache_metadata> sim;
    auto& dut = sim.dut;
    std::array<unsigned, 64> valid{}, dirty{};
    unsigned cycle = 0;
    auto check = [&](unsigned set) {
        if (dut.valid_o != valid[set] || dut.dirty_o != dirty[set]) {
            std::fprintf(stderr, "cycle=%u set=%u expected V/D=%x/%x got=%x/%x\n",
                         cycle, set, valid[set], dirty[set], dut.valid_o, dut.dirty_o);
            std::exit(1);
        }
    };
    auto tick = [&](unsigned query, unsigned set, unsigned way, Op op, bool reset = false) {
        ++cycle;
        dut.rst_n_i = !reset;
        dut.query_index_i = query;
        dut.update_index_i = set;
        dut.update_way_i = way;
        dut.store_hit_i = op == Op::StoreHit;
        dut.install_i = op == Op::LoadInstall || op == Op::StoreInstall;
        dut.install_dirty_i = op == Op::StoreInstall;
        sim.step(false);
        if (cycle > 1) check(query);  // Synchronous reset and updates.
        sim.step(true);
        unsigned bit = 1u << way;
        if (reset) {
            valid.fill(0);
            dirty.fill(0);
        } else if (op != Op::Idle) {
            valid[set] |= bit;
            if (op == Op::LoadInstall) dirty[set] &= ~bit;
            else dirty[set] |= bit;
        }
        check(query);
    };
    auto scan = [&]() {
        for (unsigned s = 0; s < 64; ++s) tick(s, s, 0, Op::Idle);
    };

    tick(0, 0, 0, Op::StoreInstall, true);
    scan();
    for (unsigned s = 0; s < 64; ++s) {
        for (unsigned w = 0; w < 4; ++w) {
            tick(s, s, w, Op::LoadInstall);
            tick(s, s, w, Op::StoreHit);
            tick(s, s, w, Op::StoreHit);
            tick(s, s, w, Op::LoadInstall);  // A clean refill clears old dirty.
            tick(s, s, w, Op::StoreInstall);
        }
    }
    scan();
    tick(63, 63, 3, Op::StoreInstall, true);
    scan();

    std::mt19937 rng(20261219);
    for (int i = 0; i < 10000; ++i) {
        unsigned v = rng();
        unsigned set = v & 63, way = (v >> 6) & 3;
        auto op = static_cast<Op>((v >> 8) & 3);
        if (op == Op::StoreHit && !(valid[set] & (1u << way))) op = Op::StoreInstall;
        tick((v >> 10) & 63, set, way, op);
    }
    scan();
    std::puts("P4 Metadata: 64 sets x 4 ways + 10000 random cycles PASS");
}
