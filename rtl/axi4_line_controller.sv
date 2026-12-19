// V0: one transaction, including its pending line response, owns the controller.
module axi4_line_controller
    import dcache_pkg::*;
(
    input  logic clk_i,
    input  logic rst_n_i,

    input  logic          rd_req_valid_i,
    output logic          rd_req_ready_o,
    input  line_rd_req_t  rd_req_i,
    output logic          rd_resp_valid_o,
    input  logic          rd_resp_ready_i,
    output line_rd_resp_t rd_resp_o,
    input  logic          wr_req_valid_i,
    output logic          wr_req_ready_o,
    input  line_wr_req_t  wr_req_i,
    output logic          wr_resp_valid_o,
    input  logic          wr_resp_ready_i,
    output line_wr_resp_t wr_resp_o,

    output logic    arvalid_o,
    input  logic    arready_i,
    output addr_t   araddr_o,
    output axi_id_t arid_o,
    output logic [7:0] arlen_o,
    output logic [2:0] arsize_o,
    output logic [1:0] arburst_o,
    output logic       arlock_o,
    output logic [3:0] arcache_o,
    output logic [2:0] arprot_o,
    output logic [3:0] arqos_o,
    output logic [3:0] arregion_o,

    input  logic    rvalid_i,
    output logic    rready_o,
    input  axi_id_t rid_i,
    input  logic [AXI_DATA_WIDTH-1:0] rdata_i,
    input  logic [1:0] rresp_i,
    input  logic       rlast_i,

    output logic    awvalid_o,
    input  logic    awready_i,
    output addr_t   awaddr_o,
    output axi_id_t awid_o,
    output logic [7:0] awlen_o,
    output logic [2:0] awsize_o,
    output logic [1:0] awburst_o,
    output logic       awlock_o,
    output logic [3:0] awcache_o,
    output logic [2:0] awprot_o,
    output logic [3:0] awqos_o,
    output logic [3:0] awregion_o,

    output logic      wvalid_o,
    input  logic      wready_i,
    output logic [AXI_DATA_WIDTH-1:0] wdata_o,
    output axi_strb_t wstrb_o,
    output logic      wlast_o,

    input  logic       bvalid_i,
    output logic       bready_o,
    input  axi_id_t    bid_i,
    input  logic [1:0] bresp_i
);
    typedef enum logic [1:0] {RD_IDLE, SEND_AR, RECEIVE_R, RD_RESP} read_state_t;
    typedef enum logic [1:0] {WR_IDLE, SEND, WAIT_B, WR_RESP} write_state_t;
    read_state_t rd_state_q;
    write_state_t wr_state_q;

    localparam beat_t LAST_BEAT = beat_t'(AXI_BEATS - 1);
    logic idle;
    assign idle = rst_n_i && rd_state_q == RD_IDLE && wr_state_q == WR_IDLE;
    assign wr_req_ready_o = idle;
    assign rd_req_ready_o = idle && !wr_req_valid_i;

    // Full-width INCR bursts. Normal non-cacheable, non-bufferable downstream.
    assign arlen_o    = 8'(AXI_BEATS - 1);
    assign arsize_o   = 3'($clog2(AXI_STRB_WIDTH));
    assign arburst_o  = 2'b01;
    assign arlock_o   = 1'b0;
    assign arcache_o  = 4'b0010;
    assign arprot_o   = '0;
    assign arqos_o    = '0;
    assign arregion_o = '0;
    assign awlen_o    = arlen_o;
    assign awsize_o   = arsize_o;
    assign awburst_o  = arburst_o;
    assign awlock_o   = arlock_o;
    assign awcache_o  = arcache_o;
    assign awprot_o   = arprot_o;
    assign awqos_o    = arqos_o;
    assign awregion_o = arregion_o;

    // Read engine. Drain the whole burst even if an intermediate beat fails.
    line_rd_req_t rd_q;
    line_t refill_q;
    beat_t rd_beat_q;
    logic rd_error_q;
    assign arvalid_o = rst_n_i && rd_state_q == SEND_AR;
    assign araddr_o = rd_q.addr;
    assign arid_o = rd_q.id;
    assign rready_o = rst_n_i && rd_state_q == RECEIVE_R;
    assign rd_resp_valid_o = rst_n_i && rd_state_q == RD_RESP;
    assign rd_resp_o = '{data: refill_q, id: rd_q.id, error: rd_error_q};

    always_ff @(posedge clk_i) begin
        if (!rst_n_i) begin
            rd_state_q <= RD_IDLE;
            rd_beat_q <= '0;
            rd_error_q <= 1'b0;
        end else begin
            unique case (rd_state_q)
                RD_IDLE: if (rd_req_valid_i && rd_req_ready_o) begin
                    rd_q <= rd_req_i;
                    rd_beat_q <= '0;
                    rd_error_q <= 1'b0;
                    rd_state_q <= SEND_AR;
                end
                SEND_AR: if (arready_i) rd_state_q <= RECEIVE_R;
                RECEIVE_R: if (rvalid_i) begin
                    refill_q[rd_beat_q*AXI_DATA_WIDTH +: AXI_DATA_WIDTH] <= rdata_i;
                    rd_error_q <= rd_error_q || rresp_i != 2'b00;
                    if (rlast_i) rd_state_q <= RD_RESP;
                    else rd_beat_q <= rd_beat_q + 1'b1;
                end
                RD_RESP: if (rd_resp_ready_i) rd_state_q <= RD_IDLE;
            endcase
        end
    end

    // Write engine. Both channels can start as soon as the line is captured.
    line_wr_req_t wr_q;
    beat_t wr_beat_q;
    logic aw_done_q, w_done_q, wr_error_q;
    logic aw_fire, w_fire, last_fire;
    assign awvalid_o = rst_n_i && wr_state_q == SEND && !aw_done_q;
    assign awaddr_o = wr_q.addr;
    assign awid_o = wr_q.id;
    assign wvalid_o = rst_n_i && wr_state_q == SEND && !w_done_q;
    assign wdata_o = wr_q.data[wr_beat_q*AXI_DATA_WIDTH +: AXI_DATA_WIDTH];
    assign wstrb_o = '1;
    assign wlast_o = wr_beat_q == LAST_BEAT;
    assign bready_o = rst_n_i && wr_state_q == WAIT_B;
    assign wr_resp_valid_o = rst_n_i && wr_state_q == WR_RESP;
    assign wr_resp_o = '{id: wr_q.id, error: wr_error_q};
    assign aw_fire = awvalid_o && awready_i;
    assign w_fire = wvalid_o && wready_i;
    assign last_fire = w_fire && wlast_o;

    always_ff @(posedge clk_i) begin
        if (!rst_n_i) begin
            wr_state_q <= WR_IDLE;
            wr_beat_q <= '0;
            aw_done_q <= 1'b0;
            w_done_q <= 1'b0;
            wr_error_q <= 1'b0;
        end else begin
            unique case (wr_state_q)
                WR_IDLE: if (wr_req_valid_i && wr_req_ready_o) begin
                    wr_q <= wr_req_i;
                    wr_beat_q <= '0;
                    aw_done_q <= 1'b0;
                    w_done_q <= 1'b0;
                    wr_error_q <= 1'b0;
                    wr_state_q <= SEND;
                end
                SEND: begin
                    if (aw_fire) aw_done_q <= 1'b1;
                    if (last_fire) w_done_q <= 1'b1;
                    else if (w_fire) wr_beat_q <= wr_beat_q + 1'b1;
                    // Include handshakes at this edge, not just registered flags.
                    if ((aw_done_q || aw_fire) && (w_done_q || last_fire))
                        wr_state_q <= WAIT_B;
                end
                WAIT_B: if (bvalid_i) begin
                    wr_error_q <= bresp_i != 2'b00;
                    wr_state_q <= WR_RESP;
                end
                WR_RESP: if (wr_resp_ready_i) wr_state_q <= WR_IDLE;
            endcase
        end
    end

`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (rd_state_q == RD_IDLE || wr_state_q == WR_IDLE);
    assert property (arvalid_o |-> araddr_o == get_line_addr(araddr_o));
    assert property (awvalid_o |-> awaddr_o == get_line_addr(awaddr_o));
    assert property (arvalid_o && !arready_i |=> arvalid_o && $stable({arid_o, araddr_o}));
    assert property (awvalid_o && !awready_i |=> awvalid_o && $stable({awid_o, awaddr_o}));
    assert property (wvalid_o && !wready_i |=> wvalid_o && $stable({wdata_o, wlast_o, wstrb_o}));
    assert property (rvalid_i && rready_o |-> rid_i == rd_q.id && rlast_i == (rd_beat_q == LAST_BEAT));
    assert property (bvalid_i && bready_o |-> bid_i == wr_q.id && aw_done_q && w_done_q);
    assert property (rd_resp_valid_o && !rd_resp_ready_i |=> rd_resp_valid_o && $stable(rd_resp_o));
    assert property (wr_resp_valid_o && !wr_resp_ready_i |=> wr_resp_valid_o && $stable(wr_resp_o));
`else
    // One outstanding burst in V0. Response IDs are checked by SVA only.
    wire unused_ids = ^{rid_i, bid_i};
`endif
endmodule
