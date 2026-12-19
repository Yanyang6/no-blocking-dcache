#include "Vdcache_miss_handler.h"
#include "line_io.h"
#include "unit_sim.h"
#include <cstdio>
#include <cstdlib>
#include <random>

int main() {
    UnitSim<Vdcache_miss_handler> sim;
    auto& d = sim.dut;
    std::mt19937 rng(8);
    unsigned cycle = 0, seq = 0, writes = 0, installs = 0, errors = 0;
    auto check = [&](bool ok, const char* why) {
        if (!ok) {
            std::fprintf(stderr, "P14 txn=%u cycle=%u: %s\n", seq, cycle, why);
            std::exit(1);
        }
    };
    d.rst_n_i = 0;
    sim.step(false);
    sim.step(true);
    check(!d.busy_o && !d.install_o && !d.resp_valid_o, "reset");
    d.rst_n_i = 1;

    for (; seq < 4096; ++seq) {
        // Cross every mask and bank with invalid, clean, dirty and fault paths.
        unsigned path = (seq / 128) % 8;
        unsigned mask = seq & 15, bank = (seq >> 4) & 7;
        bool store = (seq / 1024) & 1;
        unsigned valid = path == 0 ? (seq % 15) : 15;
        unsigned candidate = rng() % 4, victim = candidate;
        for (unsigned w = 0; w < 4; ++w) {
            if (!(valid & (1u << w))) {
                victim = w;
                break;
            }
        }
        // Other dirty ways must neither trigger nor suppress this writeback.
        bool wb = path >= 2 && path != 5;
        bool wb_error = path == 3, rd_error = path == 4 || path == 5;
        unsigned dirty = rng() & valid & ~(1u << victim);
        if (wb) dirty |= 1u << victim;
        bool error = wb_error || rd_error;
        unsigned id = rng() & 15;
        uint32_t addr = (rng() & ~31u) | (bank << 2) | (rng() & 3);
        unsigned set = (addr >> 5) & 63;
        uint32_t data = rng();
        Line old, line;
        for (auto& x : old) x = rng();
        for (auto& x : line) x = rng();
        Line expected = line;
        if (store) {
            for (unsigned lane = 0; lane < 4; ++lane) {
                if (!(mask & (1u << lane))) continue;
                uint32_t bits = 0xffu << (8 * lane);
                expected[bank] = (expected[bank] & ~bits) | (data & bits);
            }
        }
        // cpu_req_t = {id[3:0], addr[31:0], write, wdata[31:0], wstrb[3:0]}.
        d.miss_req_i[0] = (data << 4) | mask;
        d.miss_req_i[1] = (addr << 5) | (unsigned(store) << 4) | (data >> 28);
        d.miss_req_i[2] = (id << 5) | (addr >> 27);
        d.valid_i = valid;
        d.dirty_i = dirty;
        d.candidate_way_i = candidate;
        for (unsigned w = 0; w < 4; ++w) d.tags_i[w] = (addr >> 11) ^ (w + 1);
        uint32_t wb_addr = (d.tags_i[victim] << 11) | (set << 5);
        int read_at = -1, write_at = -1, refill_at = -1;
        unsigned write_delay = rng() % 6, read_delay = rng() % 6;
        unsigned stalls = 0, denied = 0;
        bool wrote = false, refilled = false, done = false;
        for (int t = 0; t < 128 && !done; ++t) {
            ++cycle;
            d.miss_valid_i = t == 0;
            d.wr_req_ready_i = t >= 6 && (rng() & 1);
            d.rd_req_ready_i = t >= 5 && (rng() & 1);
            d.wr_resp_valid_i = write_at >= 0 && !wrote && t > write_at + int(write_delay);
            d.wr_resp_i = wb_error;
            d.rd_resp_valid_i = refill_at >= 0 && !refilled && t > refill_at + int(read_delay);
            put_read_response(d.rd_resp_i, d.rd_resp_valid_i ? line : Line{}, 0, rd_error);
            // Hold every terminal response for three clocks. A successful
            // write must still advance to refill without a completion grant.
            bool terminal = d.rd_resp_valid_i || (d.wr_resp_valid_i && wb_error);
            d.completion_grant_i = denied >= 3;
            d.resp_ready_i = stalls >= 3;
            for (unsigned i = 0; i < 8; ++i)
                d.victim_data_i[i] = read_at >= 0 ? old[i] : 0;
            sim.step(false);
            check(d.busy_o == (t != 0) && d.miss_ready_o == (t == 0), "busy");
            bool block = t == 1 || (wb && t >= 2 && write_at < 0) ||
                         terminal || refilled || (wrote && wb_error);
            check(d.s1_block_o == block, "S1 block window");
            if (d.wr_resp_valid_i)
                check(d.wr_resp_ready_o == (!wb_error || denied >= 3), "write grant");
            if (d.rd_resp_valid_i)
                check(d.rd_resp_ready_o == (denied >= 3), "read grant");
            if (terminal && !d.completion_grant_i) ++denied;
            if (t) check(d.index_o == set, "index");
            if (t >= 2) check(d.victim_way_o == victim, "invalid priority / PLRU");
            if (d.line_read_en_o) {
                check(wb && read_at < 0 && t == 2, "victim read");
                read_at = t;
            }
            if (d.wr_req_valid_o) {
                check(read_at >= 0 && t > read_at && write_at < 0, "unexpected write");
                uint64_t header = (uint64_t(d.wr_req_o[9]) << 32) | d.wr_req_o[8];
                check(header == line_header(wb_addr, 0), "victim address");
                for (unsigned i = 0; i < 8; ++i)
                    check(d.wr_req_o[i] == old[i], "victim data");
                if (d.wr_req_ready_i) {
                    write_at = t;
                    ++writes;
                }
            }
            if (d.rd_req_valid_o) {
                check((!wb || wrote) && !wb_error && refill_at < 0, "refill order");
                check(d.rd_req_o == line_header(addr & ~31u, 0), "refill address");
                if (d.rd_req_ready_i) refill_at = t;
            }
            bool accept = d.rd_resp_valid_i && d.rd_resp_ready_o;
            check(d.install_o == (accept && !error), "install pulse");
            if (d.install_o) {
                ++installs;
                check(d.install_tag_o == (addr >> 11) && d.install_dirty_o == store, "metadata");
                for (unsigned i = 0; i < 8; ++i)
                    check(d.install_data_o[i] == expected[i], "line merge");
            }
            if (d.resp_valid_o) {
                check(wb_error ? wrote : refilled, "early response");
                uint32_t word = store || error ? 0 : line[bank];
                uint64_t response = (uint64_t(id) << 33) | (uint64_t(word) << 1) | error;
                check(d.resp_o == response, "CPU response");
                ++stalls;
                done = d.resp_ready_i;
            }
            if (d.wr_resp_valid_i && d.wr_resp_ready_o) wrote = true;
            if (accept) refilled = true;
            sim.step(true);
            for (int i = 0; i < 3; ++i) d.miss_req_i[i] = 0;
        }
        check(denied == 3 && done && !d.busy_o && wrote == wb && refilled == !wb_error, "completion");
        errors += error;
    }
    check(installs + errors == seq, "install count");
    std::printf("P14 Miss: %u transactions, %u writebacks, %u installs, %u errors PASS\n",
                seq, writes, installs, errors);
}
