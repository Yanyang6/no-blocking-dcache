#pragma once
#include <cstdint>

struct PerfSample {
    bool hit, miss, busy, priority_wait, same_set, bank, stall, hold;
};

namespace dpi {
    extern PerfSample observed;
    extern unsigned sample_count;
}

struct Stats {
    uint64_t cycles = 0, latency = 0, tail = 0, wait_mshr = 0;
    unsigned hits = 0, reads = 0, writes = 0, completed = 0;
    unsigned bank = 0, same_set = 0, full = 0, response = 0, control = 0;
    unsigned under = 0, queued = 0, overlaps = 0, holds = 0;
    uint32_t last_write = 0;
    bool was_waiting = false;

    void count(const PerfSample& p) {
        hits += p.hit;
        under += p.hit && p.busy;
        holds += p.hold;
        overlaps += p.priority_wait;

        // A frozen second miss remains in S2 until the MSHR is released.
        // Count the request once, but include every waiting cycle, even in tail.
        bool waiting = p.miss && p.busy;
        queued += waiting && !was_waiting;
        was_waiting = waiting;
        wait_mshr += waiting;

        if (p.stall) {
            if (p.hold) ++response;
            else if (waiting) ++full;
            else if (p.same_set) ++same_set;
            else if (p.bank) ++bank;
            else ++control;
        }
    }
};
