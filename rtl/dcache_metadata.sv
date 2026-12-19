module dcache_metadata
    import dcache_pkg::*;
(
    input  logic                clk_i,
    input  logic                rst_n_i,
    input  index_t              query_index_i,
    output logic [NUM_WAYS-1:0] valid_o,
    output logic [NUM_WAYS-1:0] dirty_o,

    // V1: Store Hit and Refill Install share one write port.
    input  index_t              update_index_i,
    input  way_t                update_way_i,
    input  logic                store_hit_i,
    input  logic                install_i,
    input  logic                install_dirty_i
);
    logic [NUM_WAYS-1:0] valid_q [0:NUM_SETS-1];
    logic [NUM_WAYS-1:0] dirty_q [0:NUM_SETS-1];

    assign valid_o = valid_q[query_index_i];
    assign dirty_o = dirty_q[query_index_i];

    always_ff @(posedge clk_i) begin
        if (!rst_n_i) begin
            valid_q <= '{default: '0};
            dirty_q <= '{default: '0};
        end else if (install_i) begin
            valid_q[update_index_i][update_way_i] <= 1'b1;
            dirty_q[update_index_i][update_way_i] <= install_dirty_i;
        end else if (store_hit_i) begin
            dirty_q[update_index_i][update_way_i] <= 1'b1;
        end
    end

`ifndef SYNTHESIS
    assert property (@(posedge clk_i) disable iff (!rst_n_i)
        !(install_i && store_hit_i));
    assert property (@(posedge clk_i) disable iff (!rst_n_i)
        store_hit_i |-> valid_q[update_index_i][update_way_i]);
    assert property (@(posedge clk_i) disable iff (!rst_n_i)
        (dirty_o & ~valid_o) == '0);
`endif
endmodule
