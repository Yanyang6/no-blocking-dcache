// V1 single MSHR. Independent hits may proceed while memory is busy.
module dcache_miss_handler
    import dcache_pkg::*;
(
    input  logic      clk_i,
    input  logic      rst_n_i,
    input  logic      miss_valid_i,
    output logic      miss_ready_o,
    input  cpu_req_t  miss_req_i,
    output logic      busy_o,
    output logic      s1_block_o,
    input  logic      completion_grant_i,
    output logic      resp_valid_o,
    input  logic      resp_ready_i,
    output cpu_resp_t resp_o,

    // Held S2 tag outputs, plus metadata and PLRU queried at index_o.
    output index_t index_o,
    input  tag_t   tags_i [0:NUM_WAYS-1],
    input  logic [NUM_WAYS-1:0] valid_i,
    input  logic [NUM_WAYS-1:0] dirty_i,
    input  way_t   candidate_way_i,
    output way_t   victim_way_o,
    output logic   line_read_en_o,
    input  line_t  victim_data_i,

    // One pulse updates data, tag, metadata and PLRU at index_o/victim_way_o.
    output logic   install_o,
    output tag_t   install_tag_o,
    output line_t  install_data_o,
    output logic   install_dirty_o,

    output logic          rd_req_valid_o,
    input  logic          rd_req_ready_i,
    output line_rd_req_t  rd_req_o,
    input  logic          rd_resp_valid_i,
    output logic          rd_resp_ready_o,
    input  line_rd_resp_t rd_resp_i,
    output logic          wr_req_valid_o,
    input  logic          wr_req_ready_i,
    output line_wr_req_t  wr_req_o,
    input  logic          wr_resp_valid_i,
    output logic          wr_resp_ready_o,
    input  line_wr_resp_t wr_resp_i
);
    typedef enum logic [2:0] {
        IDLE, SELECT, VICTIM_READ, WB_REQ, WB_WAIT, REFILL_REQ, REFILL_WAIT, RESP
    } state_t;
    state_t state_q;
    cpu_req_t req_q;
    way_t selected_way, victim_way_q;
    tag_t victim_tag_q;
    word_t resp_data_q;
    logic error_q;
    bank_t bank;

    // Stop new lookups as soon as a terminal response is offered. A hit
    // already in S2 retires first, even if the CPU stalls for several cycles.
    logic write_fault, completion_pending;
    assign write_fault = state_q == WB_WAIT && wr_resp_valid_i && wr_resp_i.error;
    assign completion_pending = write_fault || (state_q == REFILL_WAIT && rd_resp_valid_i);
    assign s1_block_o = state_q == SELECT || state_q == VICTIM_READ ||
                        state_q == WB_REQ || state_q == RESP || completion_pending;

    assign busy_o = state_q != IDLE;
    assign miss_ready_o = rst_n_i && !busy_o;
    assign resp_valid_o = rst_n_i && state_q == RESP;
    assign resp_o = '{id: req_q.id, rdata: resp_data_q, error: error_q};
    assign index_o = get_index(req_q.addr);
    assign bank = get_bank(req_q.addr);

    // Descending priority loop: the lowest invalid way wins.
    always_comb begin
        selected_way = candidate_way_i;
        for (int w = NUM_WAYS-1; w >= 0; w--) begin
            if (!valid_i[w]) selected_way = way_t'(w);
        end
    end

    assign victim_way_o = victim_way_q;
    assign line_read_en_o = rst_n_i && state_q == VICTIM_READ;
    assign wr_req_valid_o = rst_n_i && state_q == WB_REQ;
    assign wr_req_o = '{addr: {victim_tag_q, index_o, {OFFSET_WIDTH{1'b0}}},
                        id: '0, data: victim_data_i};
    assign wr_resp_ready_o = rst_n_i && state_q == WB_WAIT &&
                             (!write_fault || completion_grant_i);
    assign rd_req_valid_o = rst_n_i && state_q == REFILL_REQ;
    assign rd_req_o = '{addr: get_line_addr(req_q.addr), id: '0};
    assign rd_resp_ready_o = rst_n_i && state_q == REFILL_WAIT && completion_grant_i;

    // Consume the controller's buffer directly on the successful refill edge.
    assign install_o = rd_resp_ready_o && rd_resp_valid_i && !rd_resp_i.error;
    assign install_tag_o = get_tag(req_q.addr);
    assign install_dirty_o = req_q.write;
    always_comb begin
        install_data_o = rd_resp_i.data;
        for (int lane = 0; lane < WORD_BYTES; lane++) begin
            if (req_q.write && req_q.wstrb[lane])
                install_data_o[bank*CPU_DATA_WIDTH + lane*8 +: 8] = req_q.wdata[lane*8 +: 8];
        end
    end

    always_ff @(posedge clk_i) begin
        if (!rst_n_i) begin
            state_q <= IDLE;
            error_q <= 1'b0;
        end else begin
            unique case (state_q)
                IDLE: if (miss_valid_i) begin
                    req_q <= miss_req_i;
                    error_q <= 1'b0;
                    resp_data_q <= '0;
                    state_q <= SELECT;
                end
                SELECT: begin
                    victim_way_q <= selected_way;
                    victim_tag_q <= tags_i[selected_way];
                    if (valid_i[selected_way] && dirty_i[selected_way])
                        state_q <= VICTIM_READ;
                    else
                        state_q <= REFILL_REQ;
                end
                VICTIM_READ: state_q <= WB_REQ;
                WB_REQ: if (wr_req_ready_i) state_q <= WB_WAIT;
                WB_WAIT: if (wr_resp_valid_i && wr_resp_ready_o) begin
                    error_q <= wr_resp_i.error;
                    state_q <= wr_resp_i.error ? RESP : REFILL_REQ;
                end
                REFILL_REQ: if (rd_req_ready_i) state_q <= REFILL_WAIT;
                REFILL_WAIT: if (rd_resp_valid_i && rd_resp_ready_o) begin
                    error_q <= rd_resp_i.error;
                    if (!req_q.write && !rd_resp_i.error)
                        resp_data_q <= get_word(rd_resp_i.data, bank);
                    state_q <= RESP;
                end
                RESP: if (resp_ready_i) state_q <= IDLE;
            endcase
        end
    end

`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (completion_pending && !completion_grant_i |=>
                     $stable(state_q) && !resp_valid_o);
    assert property (install_o |-> completion_grant_i && s1_block_o);
    assert property (resp_valid_o |-> s1_block_o && busy_o);
    assert property (state_q == SELECT && valid_i[selected_way] && dirty_i[selected_way]
                     |=> line_read_en_o);
    assert property (wr_req_valid_o && !wr_req_ready_i |=> wr_req_valid_o && $stable(wr_req_o));
    assert property (rd_req_valid_o && !rd_req_ready_i |=> rd_req_valid_o && $stable(rd_req_o));
    assert property (wr_resp_ready_o && wr_resp_valid_i |-> wr_resp_i.id == '0);
    assert property (rd_resp_ready_o && rd_resp_valid_i |-> rd_resp_i.id == '0);
    assert property (wr_resp_ready_o && wr_resp_valid_i && wr_resp_i.error |=> resp_valid_o && resp_o.error);
    assert property (install_o |=> resp_valid_o && !resp_o.error && !install_o);
    assert property (resp_valid_o && !resp_ready_i |=> resp_valid_o && $stable(resp_o));
`else
    // V1 has only one outstanding transaction. IDs are checked only by SVA.
    wire unused_ids = ^{rd_resp_i.id, wr_resp_i.id};
`endif
endmodule
