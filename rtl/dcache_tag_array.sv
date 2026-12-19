// S1 reads all tags in parallel. Refill writes exactly one way.
module dcache_tag_array
    import dcache_pkg::*;
(
    input  logic   clk_i,
    input  logic   read_en_i,
    input  index_t read_index_i,
    output tag_t   read_tags_o [0:NUM_WAYS-1],

    input  logic   write_en_i,
    input  index_t write_index_i,
    input  way_t   write_way_i,
    input  tag_t   write_tag_i
);
    for (genvar w = 0; w < NUM_WAYS; w++) begin : gen_way
        logic write_way;
        assign write_way = write_en_i && write_way_i == way_t'(w);

        sram_1rw #(
            .DEPTH(NUM_SETS), .DATA_WIDTH(TAG_WIDTH), .MASK_WIDTH(1)
        ) u_tag (
            .clk_i,
            .en_i    (read_en_i || write_way),
            .we_i    (write_way),
            .addr_i  (write_way ? write_index_i : read_index_i),
            .wdata_i (write_tag_i),
            .wmask_i (1'b1),
            .rdata_o (read_tags_o[w])
        );
    end

`ifndef SYNTHESIS
    assert property (@(posedge clk_i) !(read_en_i && write_en_i));
`endif
endmodule
