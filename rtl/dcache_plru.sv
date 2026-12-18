// Four-way Tree-PLRU. The miss handler gives invalid ways priority.
module dcache_plru
    import dcache_pkg::*;
(
    input  logic   clk_i,
    input  logic   rst_n_i,
    input  index_t query_index_i,
    output way_t   candidate_way_o,

    input  logic   update_en_i,
    input  index_t update_index_i,
    input  way_t   update_way_i
);
    // Each bit points toward the less recently used child (0 left, 1 right).
    typedef struct packed {
        logic root;
        logic left;
        logic right;
    } tree_t;

    tree_t tree_q [0:NUM_SETS-1];
    tree_t query;

    assign query = tree_q[query_index_i];
    assign candidate_way_o = {query.root, query.root ? query.right : query.left};

    always_ff @(posedge clk_i) begin
        if (!rst_n_i) begin
            tree_q <= '{default: '0};
        end else if (update_en_i) begin
            // Point away from the accessed way. Leave the other subtree intact.
            tree_q[update_index_i].root <= ~update_way_i[1];
            if (update_way_i[1])
                tree_q[update_index_i].right <= ~update_way_i[0];
            else
                tree_q[update_index_i].left <= ~update_way_i[0];
        end
    end

`ifndef SYNTHESIS
    initial assert (NUM_WAYS == 4);
    assert property (@(posedge clk_i) disable iff (!rst_n_i)
        update_en_i |=> tree_q[$past(update_index_i)].root != $past(update_way_i[1]));
`endif
endmodule
