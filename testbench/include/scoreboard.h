#pragma once

#include "cache_reference.h"
#include <cstdio>
#include <deque>
#include <stdexcept>

struct Stats {
    uint64_t cycles = 0, latency = 0, tail = 0, wait_mshr = 0;
    unsigned hits = 0, reads = 0, writes = 0, completed = 0;
    unsigned bank = 0, same_set = 0, full = 0, response = 0, control = 0;
    unsigned under = 0, queued = 0, overlaps = 0, holds = 0;
    uint32_t last_write = 0;
};

// Predict response order from original request addresses, the reference
// cache and externally observed memory handshakes. No DUT internals needed.
class Scoreboard {
    struct Entry {
        uint64_t issued;
        unsigned id;
        Request req;
        Expected expected;
        bool error;
    };
    std::array<Entry, 16> slots{};
    std::deque<Entry> history;
    int s2 = -1, mshr = -1;
    unsigned next_id = 0;
    uint64_t allocated = 0;
    bool responding = false;

public:
    Reference ref;
    uint64_t cycle = 0;
    unsigned id() const { return next_id; }
    bool hit() const { return s2 >= 0 && slots[s2].expected.hit; }
    bool empty() const { return s2 < 0 && mshr < 0; }
    const Entry& owner() const {
        check(mshr >= 0, "bus transaction without MSHR");
        return slots[mshr];
    }
    void check(bool ok, const char* why) const {
        if (!ok) {
            std::fprintf(stderr, "cycle=%llu S2=%d MSHR=%d: %s\n",
                         (unsigned long long)cycle, s2, mshr, why);
            for (auto& x : history)
                std::fprintf(stderr, "%llu id=%u addr=%08x data=%08x mask=%x %s\n",
                    (unsigned long long)x.issued, x.id, x.req.addr, x.req.data,
                    x.req.mask, x.expected.hit ? "hit" : "miss");
            throw std::runtime_error(why);
        }
    }

    // terminal: line response available, including a failed writeback.
    // wb_waiting: external line adapter has not yet accepted the victim.
    // At the AXI boundary the idle controller always takes WB_REQ immediately.
    bool step(Stats& st, Request in, bool valid, bool ready, bool fault,
              bool resp_valid, bool resp_ready, unsigned resp_id, uint32_t data,
              bool error, bool terminal, bool wb_waiting = false) {
        ++cycle;
        ++st.cycles;
        for (int i : {s2, mshr})
            if (i >= 0) check(cycle - slots[i].issued < 512, "CPU request timeout");

        bool busy = mshr >= 0;
        bool s2_hit = hit();
        bool new_miss = s2 >= 0 && !s2_hit;
        bool retiring = resp_valid && resp_ready;
        bool conflict = valid && s2_hit && retiring && slots[s2].req.store() &&
                        !in.store() && !((in.addr ^ slots[s2].req.addr) & 28);
        bool same = valid && busy && !((in.addr ^ owner().req.addr) & 0x7e0);
        // SELECT occupies one cycle. A dirty eviction adds VICTIM_READ and WB_REQ.
        bool setup = busy && (cycle - allocated <= (owner().expected.writeback ? 3 : 1)
                              || wb_waiting);
        bool blocked = setup || terminal || responding;
        bool allow = !blocked && !same && !conflict && (s2 < 0 || (s2_hit && retiring));
        check(ready == allow, "CPU admission");
        check(!(responding && s2_hit) && resp_valid == (s2_hit || responding),
              "response timing");
        if (terminal) {
            check(busy, "orphan completion");
            if (s2_hit) ++st.overlaps;
        }
        // Count every cycle a second miss cannot transfer, including the
        // last request's wait when the CPU no longer offers another request.
        if (new_miss && busy) ++st.wait_mshr;
        if (valid && !ready) {
            if (resp_valid && !resp_ready) ++st.response;
            else if (new_miss && busy) ++st.full;
            else if (same) ++st.same_set;
            else if (conflict) ++st.bank;
            else ++st.control;
        }
        if (resp_valid) {
            check(int(resp_id) == (s2_hit ? s2 : mshr), "wrong CPU ID");
            auto& x = slots[resp_id];
            check(data == x.expected.word && error == x.error, "CPU data/error");
            if (!resp_ready) ++st.holds;
            else {
                ++st.completed;
                st.latency += cycle - x.issued;
                if (s2_hit) {
                    if (busy) ++st.under;
                    s2 = -1;
                } else {
                    mshr = -1;
                    responding = false;
                }
            }
        }
        if (terminal && !resp_valid) responding = true;
        // A retiring miss cannot accept the next miss on the same edge.
        if (new_miss && !busy) {
            mshr = s2;
            s2 = -1;
            allocated = cycle;
        }
        if (valid && ready) {
            check(s2 < 0 && int(next_id) != mshr, "ID reused while live");
            // Same-set accesses serialize, so updating the reference at
            // acceptance is equivalent to committing independently per set.
            auto expected = ref.accept(in, fault);
            check(!fault || !expected.hit, "fault must target a miss");
            s2 = next_id;
            slots[s2] = {cycle, next_id, in, expected, fault};
            history.push_back(slots[s2]);
            if (history.size() > 16) history.pop_front();
            do { next_id = (next_id + 1) % 16; } while (int(next_id) == mshr);
            st.hits += expected.hit;
            if (busy && !expected.hit) ++st.queued;
        }
        if (!valid) ++st.tail;
        return retiring && !s2_hit;
    }

    void finish_run(const Stats& st, size_t count) const {
        check(empty() && !responding && st.completed == count, "not drained");
        check(st.cycles == count + st.control + st.full + st.same_set +
              st.bank + st.response + st.tail, "cycle accounting");
    }
};
