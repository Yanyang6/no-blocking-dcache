// V0 cache boundary. All buffering belongs to the core or AXI controller.
module dcache_top
    import dcache_pkg::*;
(
    input  logic clk_i,
    input  logic rst_n_i,

    input  logic    req_valid_i,
    output logic    req_ready_o,
    input  cpu_id_t req_id_i,
    input  addr_t   req_addr_i,
    input  logic    req_write_i,
    input  word_t   req_wdata_i,
    input  strb_t   req_wstrb_i,

    output logic    resp_valid_o,
    input  logic    resp_ready_i,
    output cpu_id_t resp_id_o,
    output word_t   resp_rdata_o,
    output logic    resp_error_o,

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
    cpu_req_t req;
    cpu_resp_t resp;
    assign req = '{id: req_id_i, addr: req_addr_i, write: req_write_i,
                   wdata: req_wdata_i, wstrb: req_wstrb_i};
    assign resp_id_o = resp.id;
    assign resp_rdata_o = resp.rdata;
    assign resp_error_o = resp.error;

    logic rd_req_valid, rd_req_ready, rd_resp_valid, rd_resp_ready;
    logic wr_req_valid, wr_req_ready, wr_resp_valid, wr_resp_ready;
    line_rd_req_t  rd_req;
    line_rd_resp_t rd_resp;
    line_wr_req_t  wr_req;
    line_wr_resp_t wr_resp;

    dcache_core u_core (
        .clk_i, .rst_n_i,
        .req_valid_i, .req_ready_o, .req_i(req),
        .resp_valid_o, .resp_ready_i, .resp_o(resp),
        .rd_req_valid_o(rd_req_valid), .rd_req_ready_i(rd_req_ready), .rd_req_o(rd_req),
        .rd_resp_valid_i(rd_resp_valid), .rd_resp_ready_o(rd_resp_ready), .rd_resp_i(rd_resp),
        .wr_req_valid_o(wr_req_valid), .wr_req_ready_i(wr_req_ready), .wr_req_o(wr_req),
        .wr_resp_valid_i(wr_resp_valid), .wr_resp_ready_o(wr_resp_ready), .wr_resp_i(wr_resp)
    );

    axi4_line_controller u_axi (
        .clk_i, .rst_n_i,
        .rd_req_valid_i(rd_req_valid), .rd_req_ready_o(rd_req_ready), .rd_req_i(rd_req),
        .rd_resp_valid_o(rd_resp_valid), .rd_resp_ready_i(rd_resp_ready), .rd_resp_o(rd_resp),
        .wr_req_valid_i(wr_req_valid), .wr_req_ready_o(wr_req_ready), .wr_req_i(wr_req),
        .wr_resp_valid_o(wr_resp_valid), .wr_resp_ready_i(wr_resp_ready), .wr_resp_o(wr_resp),

        .arvalid_o, .arready_i, .araddr_o, .arid_o, .arlen_o, .arsize_o, .arburst_o,
        .arlock_o, .arcache_o, .arprot_o, .arqos_o, .arregion_o,
        .rvalid_i, .rready_o, .rid_i, .rdata_i, .rresp_i, .rlast_i,
        .awvalid_o, .awready_i, .awaddr_o, .awid_o, .awlen_o, .awsize_o, .awburst_o,
        .awlock_o, .awcache_o, .awprot_o, .awqos_o, .awregion_o,
        .wvalid_o, .wready_i, .wdata_o, .wstrb_o, .wlast_o,
        .bvalid_i, .bready_o, .bid_i, .bresp_i
    );

`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (req_valid_i && !req_ready_o |=> req_valid_i && $stable(req));
    assert property (resp_valid_o && !resp_ready_i |=>
                     resp_valid_o && $stable({resp_id_o, resp_rdata_o, resp_error_o}));
    assert property (!(rd_req_valid && wr_req_valid));
    assert property (!(arvalid_o && (awvalid_o || wvalid_o)));
`endif
endmodule
