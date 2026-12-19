#include "Vaxi4_line_controller.h"
#include "axi_memory.h"
#include "unit_sim.h"
#include <cstdio>
#include <cstdlib>

int main() {
    UnitSim<Vaxi4_line_controller> sim;
    auto& d = sim.dut;
    std::mt19937 rng(7);
    AxiMemory mem(77);
    unsigned cycle = 0, seq = 0;
    auto check = [&](bool ok, const char* why) {
        if (!ok) {
            std::fprintf(stderr, "P7 txn=%u cycle=%u: %s\n", seq, cycle, why);
            std::exit(1);
        }
    };
    d.rst_n_i = 0;
    sim.step(false);
    sim.step(true);
    check(!d.arvalid_o && !d.awvalid_o && !d.wvalid_o, "reset");
    d.rst_n_i = 1;

    // Every write competes with a read of the same line. Keep the read pending
    // until the controller releases the write response, then verify readback.
    for (; seq < 1024; ++seq) {
        using Order = AxiMemory::Order;
        mem.order = seq == 0 ? Order::AddressFirst : seq == 1 ? Order::DataFirst :
                    seq == 2 ? Order::Together : Order::Random;
        mem.bad_beat = (seq % 16 < 8) ? int(seq % 16) : -1;
        mem.fail_write = seq % 13 == 4;
        uint32_t addr = seq == 0 ? 0xffffffe0u : rng() & ~31u;
        unsigned wid = seq % 8, rid = 7 - wid;
        Line old, data;
        for (auto& x : old) x = rng();
        for (auto& x : data) x = rng();
        mem.memory[addr] = old;
        Line expected = mem.fail_write ? old : data;
        put_write(d.wr_req_i, addr, wid, data);
        d.rd_req_i = line_header(addr, rid);
        d.wr_req_valid_i = d.rd_req_valid_i = 1;
        bool wrote = false, done = false;
        unsigned wr_stall = 0, rd_stall = 0, beats = 0;
        int aw = -1, last = -1;
        for (int t = 0; t < 256 && !done; ++t) {
            ++cycle;
            d.wr_resp_ready_i = wr_stall >= 3;
            d.rd_resp_ready_i = rd_stall >= 3;
            mem.drive(d);
            sim.step(false);
            bool take_w = d.wr_req_valid_i && d.wr_req_ready_o;
            bool take_r = d.rd_req_valid_i && d.rd_req_ready_o;
            if (!t) check(take_w && !take_r, "write priority");
            if (t && !take_r) check(!d.wr_req_ready_o && !d.rd_req_ready_o, "busy");
            if (take_r) check(wrote, "premature read");
            if (d.awvalid_o) {
                check(aw < 0 && d.awaddr_o == addr && d.awid_o == wid, "AW");
                if (d.awready_i) aw = t;
            }
            if (d.wvalid_o) {
                check(beats < 8 && d.wdata_o == data[beats], "W data");
                if (d.wready_i && ++beats == 8) last = t;
            }
            if (d.arvalid_o) check(wrote && d.araddr_o == addr && d.arid_o == rid, "AR");
            if (d.wr_resp_valid_o) {
                check(!wrote && mem.writes == seq + 1, "write completion");
                check(d.wr_resp_o == ((wid << 1) | mem.fail_write), "write response");
                check(mem.memory.at(addr) == expected, "backing memory");
                ++wr_stall;
                wrote = d.wr_resp_ready_i;
            }
            if (d.rd_resp_valid_o) {
                check(wrote && mem.reads == seq + 1, "read completion");
                check((d.rd_resp_o[0] & 15) == ((rid << 1) | (mem.bad_beat >= 0)), "read ID/error");
                check(read_response_data(d.rd_resp_o) == expected, "refill data");
                ++rd_stall;
                done = d.rd_resp_ready_i;
            }
            mem.sample(d);
            sim.step(true);
            if (take_w) {
                d.wr_req_valid_i = 0;
                put_write(d.wr_req_i, 0, 0, Line{});
            }
            if (take_r) {
                d.rd_req_valid_i = 0;
                d.rd_req_i = 0;
            }
        }
        check(done, "timeout");
        if (seq == 0) check(aw < last, "AW first");
        if (seq == 1) check(aw > last, "W first");
        if (seq == 2) check(aw == last, "simultaneous");
    }
    std::printf("P7 AXI: %u writes + %u reads, stalls, ordering and errors PASS\n",
                mem.writes, mem.reads);
}
