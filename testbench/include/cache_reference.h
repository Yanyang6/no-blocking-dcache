#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

constexpr uint32_t BASE = 0xfffe0000u;
constexpr unsigned BYTES = 128 * 1024;

struct Request {
    uint32_t addr = 0, data = 0;
    unsigned mask = 0;
    bool store() const { return mask != 0; }
};

struct Expected {
    uint32_t word = 0, victim = 0;
    bool hit = false, writeback = false;
};

// Independent byte memory. Predict Tree-PLRU using last access timestamps
// instead of reproducing the RTL direction bits.
class Reference {
    struct Way {
        uint32_t line = 0;
        uint64_t last = 0;  // zero denotes invalid
        bool dirty = false;
    };
    std::array<std::array<Way, 4>, 64> sets{};
    uint64_t stamp = 0;
public:
    std::vector<uint8_t> bytes = std::vector<uint8_t>(BYTES);

    uint32_t word(uint32_t addr) const {
        uint32_t data = 0;
        for (unsigned i = 0; i < 4; ++i)
            data |= uint32_t(bytes.at(((addr - BASE) & ~3u) + i)) << (8 * i);
        return data;
    }

    Expected accept(Request r, bool error) {
        auto& set = sets[(r.addr >> 5) & 63];
        uint32_t line = r.addr & ~31u;
        unsigned w = 0;
        while (w < 4 && set[w].last && set[w].line != line) ++w;
        if (w == 4) {
            auto left = std::max(set[0].last, set[1].last);
            auto right = std::max(set[2].last, set[3].last);
            w = left < right ? 0 : 2;
            if (set[w + 1].last < set[w].last) ++w;
        }
        auto& way = set[w];
        bool hit = way.last && way.line == line;
        Expected e{r.store() || error ? 0 : word(r.addr), way.line, hit, !hit && way.dirty};
        if (error) return e;  // rejected writeback or failed refill preserves victim
        way = {line, ++stamp, r.store() || (hit && way.dirty)};
        for (unsigned i = 0; i < 4; ++i)
            if (r.mask & (1u << i))
                bytes.at(((r.addr - BASE) & ~3u) + i) = r.data >> (8 * i);
        return e;
    }
};
