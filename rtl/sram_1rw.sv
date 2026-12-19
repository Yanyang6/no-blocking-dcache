// One synchronous port. DEPTH must be a power of two >= 2.
module sram_1rw #(
    parameter int unsigned DEPTH      = 64,
    parameter int unsigned DATA_WIDTH = 32,
    parameter int unsigned MASK_WIDTH = 4
) (
    input  logic                     clk_i,
    input  logic                     en_i,
    input  logic                     we_i,
    input  logic [$clog2(DEPTH)-1:0] addr_i,
    input  logic [DATA_WIDTH-1:0]    wdata_i,
    input  logic [MASK_WIDTH-1:0]    wmask_i,
    output logic [DATA_WIDTH-1:0]    rdata_o
);
    localparam int unsigned LANE_WIDTH = DATA_WIDTH / MASK_WIDTH;
    logic [DATA_WIDTH-1:0] mem [0:DEPTH-1];

    // No reset: the cache uses separate valid bits to guard unread entries.
    always_ff @(posedge clk_i) begin
        if (en_i) begin
            if (we_i) begin
                for (int lane = 0; lane < MASK_WIDTH; lane++) begin
                    if (wmask_i[lane])
                        mem[addr_i][lane*LANE_WIDTH +: LANE_WIDTH]
                            <= wdata_i[lane*LANE_WIDTH +: LANE_WIDTH];
                end
            end else begin
                rdata_o <= mem[addr_i];
            end
        end
    end

`ifndef SYNTHESIS
    initial begin
        assert (DEPTH >= 2 && (DEPTH & (DEPTH - 1)) == 0);
        assert (DATA_WIDTH > 0 && MASK_WIDTH > 0 && DATA_WIDTH % MASK_WIDTH == 0);
    end
    // A stalled cache pipeline relies on disabled banks holding their output.
    // A frozen second miss relies on held tags through another set's fill.
    assert property (@(posedge clk_i) (!en_i || we_i) |=> $stable(rdata_o));
`endif
endmodule
