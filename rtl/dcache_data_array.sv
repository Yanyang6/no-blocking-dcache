// The core grants accesses before driving these enables. Each bank is 1RW.
module dcache_data_array
    import dcache_pkg::*;
(
    input  logic   clk_i,

    // S1 launches a read. S2 selects the synchronous outputs with its saved bank.
    input  logic   word_read_en_i,
    input  index_t word_read_index_i,
    input  bank_t  word_read_bank_i,
    input  bank_t  s2_bank_i,
    output word_t  read_words_o [0:NUM_WAYS-1],

    input  logic   word_write_en_i,
    input  index_t word_write_index_i,
    input  way_t   word_write_way_i,
    input  bank_t  word_write_bank_i,
    input  word_t  word_write_data_i,
    input  strb_t  word_write_mask_i,

    // The miss handler holds victim_way_i through WB_REQ and refill.
    input  way_t   victim_way_i,
    input  logic   line_read_en_i,
    input  index_t line_read_index_i,
    output line_t  read_line_o,
    input  logic   line_write_en_i,
    input  index_t line_write_index_i,
    input  line_t  line_write_data_i
);
    word_t bank_data [0:NUM_WAYS-1][0:NUM_BANKS-1];

    for (genvar w = 0; w < NUM_WAYS; w++) begin : gen_way
        logic read_line, write_line;
        assign read_line  = line_read_en_i  && victim_way_i == way_t'(w);
        assign write_line = line_write_en_i && victim_way_i == way_t'(w);
        assign read_words_o[w] = bank_data[w][s2_bank_i];

        for (genvar b = 0; b < NUM_BANKS; b++) begin : gen_bank
            logic read_word, write_word;
            index_t index;

            assign read_word = word_read_en_i && word_read_bank_i == bank_t'(b);
            assign write_word = word_write_en_i && word_write_way_i == way_t'(w)
                                && word_write_bank_i == bank_t'(b);
            assign index = write_line ? line_write_index_i :
                           read_line  ? line_read_index_i  :
                           write_word ? word_write_index_i : word_read_index_i;

            sram_1rw #(
                .DEPTH(NUM_SETS), .DATA_WIDTH(CPU_DATA_WIDTH), .MASK_WIDTH(WORD_BYTES)
            ) u_data (
                .clk_i,
                .en_i    (read_word || write_word || read_line || write_line),
                .we_i    (write_word || write_line),
                .addr_i  (index),
                .wdata_i (write_line ? get_word(line_write_data_i, bank_t'(b)) : word_write_data_i),
                .wmask_i (write_line ? '1 : word_write_mask_i),
                .rdata_o (bank_data[w][b])
            );

`ifndef SYNTHESIS
            assert property (@(posedge clk_i)
                $onehot0({read_word, write_word, read_line, write_line}));
`endif
        end
    end

    for (genvar b = 0; b < NUM_BANKS; b++) begin : gen_victim
        assign read_line_o[b*CPU_DATA_WIDTH +: CPU_DATA_WIDTH] = bank_data[victim_way_i][b];
    end

`ifndef SYNTHESIS
    // V0 blocks the pipeline during victim reads and refill installation.
    assert property (@(posedge clk_i)
        (line_read_en_i || line_write_en_i) |-> !(word_read_en_i || word_write_en_i));
`endif
endmodule
