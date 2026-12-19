// One pre-update sample per rising edge. No simulation hooks in synthesis RTL.
module dcache_perf (
    input logic clk_i, rst_n_i,
    input logic hit_fire, miss_valid, miss_busy, hit_priority,
    input logic set_conflict, bank_conflict, stalled, held
);
    import "DPI-C" function void dcache_perf_sample(
        input bit hit, miss, busy, priority_wait, same_set, bank, stall, hold
    );

    always @(posedge clk_i) begin
        if (rst_n_i)
            dcache_perf_sample(hit_fire, miss_valid, miss_busy, hit_priority,
                               set_conflict, bank_conflict, stalled, held);
    end
endmodule

bind dcache_core dcache_perf u_perf (
    .clk_i, .rst_n_i,
    .hit_fire, .miss_valid, .miss_busy,
    .hit_priority (u_miss.completion_pending && hit_valid),
    .set_conflict, .bank_conflict,
    .stalled      (req_valid_i && !req_ready_o),
    .held         (resp_valid_o && !resp_ready_i)
);
