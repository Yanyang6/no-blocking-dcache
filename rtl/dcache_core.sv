// Single-MSHR core with set-level blocking. The line interface is independent of AXI beat timing.
module dcache_core
    import dcache_pkg::*;
(
    input  logic      clk_i,
    input  logic      rst_n_i,
    input  logic      req_valid_i,
    output logic      req_ready_o,
    input  cpu_req_t  req_i,
    output logic      resp_valid_o,
    input  logic      resp_ready_i,
    output cpu_resp_t resp_o,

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
    // S1 uses the incoming request directly. SRAM outputs and the request
    // registers below advance at the same edge.
    index_t s1_index, s2_index;
    bank_t s1_bank, s2_bank;
    logic s1_fire, bank_conflict;
    logic s2_valid_q;
    cpu_req_t s2_req_q;
    logic [NUM_WAYS-1:0] s2_way_valid_q, valid_vec, dirty_vec, hit_vec;
    tag_t tags [0:NUM_WAYS-1];
    word_t words [0:NUM_WAYS-1];
    way_t hit_way;
    logic hit_valid, hit_fire, store_fire;
    cpu_resp_t hit_resp;

    logic s1_block, set_conflict;
    logic miss_valid, miss_ready, miss_busy, miss_resp_valid;
    cpu_resp_t miss_resp;
    index_t miss_index, update_index;
    way_t candidate_way, victim_way, update_way;
    logic victim_read, install, install_dirty;
    tag_t install_tag;
    line_t victim_data, install_data;

    assign s1_index = get_index(req_i.addr);
    assign s1_bank  = get_bank(req_i.addr);
    assign s2_index = get_index(s2_req_q.addr);
    assign s2_bank  = get_bank(s2_req_q.addr);

    // S2 compares all ways. Only a valid way can contribute to the hit.
    always_comb begin
        hit_way = '0;
        for (int w = 0; w < NUM_WAYS; w++) begin
            hit_vec[w] = s2_way_valid_q[w] && tags[w] == get_tag(s2_req_q.addr);
            if (hit_vec[w]) hit_way = way_t'(w);
        end
    end
    assign hit_valid  = rst_n_i && s2_valid_q && (|hit_vec);
    assign miss_valid = rst_n_i && s2_valid_q && !(|hit_vec);

    // A younger hit may return while the MSHR is busy. RESP excludes hits.
    assign hit_resp = '{id: s2_req_q.id, rdata: s2_req_q.write ? '0 : words[hit_way],
                        error: 1'b0};
    assign resp_valid_o = hit_valid || miss_resp_valid;
    assign resp_o = miss_resp_valid ? miss_resp : hit_resp;
    assign hit_fire = hit_valid && resp_ready_i;
    assign store_fire = hit_fire && s2_req_q.write;

    // A miss cannot be replaced by a new S1 request even on its handoff edge.
    // A bank conflict blocks only the incoming load, never the retiring store.
    assign bank_conflict = store_fire && req_valid_i && !req_i.write && s1_bank == s2_bank;
    assign set_conflict = miss_busy && req_valid_i && s1_index == miss_index;
    assign req_ready_o = rst_n_i && !s1_block && !set_conflict &&
                         (!s2_valid_q || hit_fire) && !bank_conflict;
    assign s1_fire = req_valid_i && req_ready_o;

    always_ff @(posedge clk_i) begin
        if (!rst_n_i) begin
            s2_valid_q <= 1'b0;
        end else if (s1_fire) begin
            s2_valid_q <= 1'b1;
            s2_req_q <= req_i;
            s2_way_valid_q <= valid_vec;
        end else if (hit_fire || (miss_valid && miss_ready)) begin
            s2_valid_q <= 1'b0;
        end
    end

    dcache_tag_array u_tag (
        .clk_i,
        .read_en_i     (s1_fire),
        .read_index_i  (s1_index),
        .read_tags_o   (tags),
        .write_en_i    (install),
        .write_index_i (miss_index),
        .write_way_i   (victim_way),
        .write_tag_i   (install_tag)
    );

    dcache_data_array u_data (
        .clk_i,
        .word_read_en_i     (s1_fire && !req_i.write),
        .word_read_index_i  (s1_index),
        .word_read_bank_i   (s1_bank),
        .s2_bank_i          (s2_bank),
        .read_words_o       (words),
        .word_write_en_i    (store_fire),
        .word_write_index_i (s2_index),
        .word_write_way_i   (hit_way),
        .word_write_bank_i  (s2_bank),
        .word_write_data_i  (s2_req_q.wdata),
        .word_write_mask_i  (s2_req_q.wstrb),
        .victim_way_i       (victim_way),
        .line_read_en_i     (victim_read),
        .line_read_index_i  (miss_index),
        .read_line_o        (victim_data),
        .line_write_en_i    (install),
        .line_write_index_i (miss_index),
        .line_write_data_i  (install_data)
    );

    // Query the incoming set for S1, but the saved miss set during SELECT.
    assign update_index = install ? miss_index : s2_index;
    assign update_way = install ? victim_way : hit_way;
    dcache_metadata u_metadata (
        .clk_i, .rst_n_i,
        .query_index_i   (s1_block ? miss_index : s1_index),
        .valid_o         (valid_vec),
        .dirty_o         (dirty_vec),
        .update_index_i  (update_index),
        .update_way_i    (update_way),
        .store_hit_i     (store_fire),
        .install_i       (install),
        .install_dirty_i (install_dirty)
    );

    dcache_plru u_plru (
        .clk_i, .rst_n_i,
        .query_index_i   (miss_index),
        .candidate_way_o (candidate_way),
        .update_en_i     (hit_fire || install),
        .update_index_i  (update_index),
        .update_way_i    (update_way)
    );

    dcache_miss_handler u_miss (
        .clk_i, .rst_n_i,
        .miss_valid_i    (miss_valid),
        .miss_ready_o    (miss_ready),
        .miss_req_i      (s2_req_q),
        .busy_o          (miss_busy),
        .s1_block_o      (s1_block),
        .completion_grant_i (!hit_valid),
        .resp_valid_o    (miss_resp_valid),
        .resp_ready_i    (resp_ready_i),
        .resp_o          (miss_resp),
        .index_o         (miss_index),
        .tags_i          (tags),
        .valid_i         (valid_vec),
        .dirty_i         (dirty_vec),
        .candidate_way_i (candidate_way),
        .victim_way_o    (victim_way),
        .line_read_en_o  (victim_read),
        .victim_data_i   (victim_data),
        .install_o       (install),
        .install_tag_o   (install_tag),
        .install_data_o  (install_data),
        .install_dirty_o (install_dirty),
        .rd_req_valid_o, .rd_req_ready_i, .rd_req_o,
        .rd_resp_valid_i, .rd_resp_ready_o, .rd_resp_i,
        .wr_req_valid_o, .wr_req_ready_i, .wr_req_o,
        .wr_resp_valid_i, .wr_resp_ready_o, .wr_resp_i
    );

`ifndef SYNTHESIS
    default clocking cb @(posedge clk_i); endclocking
    default disable iff (!rst_n_i);
    assert property (s2_valid_q |-> $onehot0(hit_vec));
    assert property (s1_block |-> !req_ready_o);
    assert property (s1_fire && miss_busy |-> s1_index != miss_index);
    assert property (s2_valid_q && miss_busy |-> s2_index != miss_index);
    assert property (install |-> !s1_fire && !hit_valid);
    assert property (miss_valid && !miss_ready |=>
                     miss_valid && $stable({s2_req_q, s2_way_valid_q}));
    assert property (miss_valid |-> !s1_fire);
    assert property (miss_valid && miss_ready |=> miss_busy && !s2_valid_q);
    assert property (bank_conflict |=> !s2_valid_q);
    assert property (hit_valid && !resp_ready_i |=>
                     s2_valid_q && $stable({s2_req_q, s2_way_valid_q}));
    assert property (resp_valid_o && !resp_ready_i |=> resp_valid_o && $stable(resp_o));
    assert property (!(hit_valid && miss_resp_valid));
    // Check the entire set, including ways unrelated to the current hit.
    always_ff @(posedge clk_i) begin
        if (rst_n_i && s2_valid_q) begin
            for (int a = 0; a < NUM_WAYS; a++)
                for (int b = a + 1; b < NUM_WAYS; b++)
                    if (s2_way_valid_q[a] && s2_way_valid_q[b])
                        assert (tags[a] != tags[b]);
        end
    end
`endif
endmodule
