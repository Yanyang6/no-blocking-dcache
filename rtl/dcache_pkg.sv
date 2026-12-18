package dcache_pkg;
    // V0 configuration shared by all modules in this build.
    localparam int unsigned ADDR_WIDTH       = 32;
    localparam int unsigned CPU_DATA_WIDTH   = 32;
    localparam int unsigned CPU_ID_WIDTH     = 4;
    localparam int unsigned CACHE_SIZE_BYTES = 8192;
    localparam int unsigned LINE_SIZE_BYTES  = 32;
    localparam int unsigned NUM_WAYS         = 4;
    localparam int unsigned AXI_DATA_WIDTH   = 32;
    localparam int unsigned AXI_ID_WIDTH     = 3;

    // One bank stores one CPU word per set in each way.
    localparam int unsigned WORD_BYTES     = CPU_DATA_WIDTH / 8;
    localparam int unsigned LINE_WIDTH     = LINE_SIZE_BYTES * 8;
    localparam int unsigned NUM_SETS       = CACHE_SIZE_BYTES / (NUM_WAYS * LINE_SIZE_BYTES);
    localparam int unsigned NUM_BANKS      = LINE_SIZE_BYTES / WORD_BYTES;
    localparam int unsigned BYTE_WIDTH     = $clog2(WORD_BYTES);
    localparam int unsigned BANK_WIDTH     = $clog2(NUM_BANKS);
    localparam int unsigned OFFSET_WIDTH   = $clog2(LINE_SIZE_BYTES);
    localparam int unsigned INDEX_WIDTH    = $clog2(NUM_SETS);
    localparam int unsigned TAG_WIDTH      = ADDR_WIDTH - INDEX_WIDTH - OFFSET_WIDTH;
    localparam int unsigned WAY_WIDTH      = $clog2(NUM_WAYS);
    localparam int unsigned AXI_BEATS      = LINE_WIDTH / AXI_DATA_WIDTH;
    localparam int unsigned AXI_STRB_WIDTH = AXI_DATA_WIDTH / 8;

    typedef logic [ADDR_WIDTH-1:0]     addr_t;
    typedef logic [TAG_WIDTH-1:0]      tag_t;
    typedef logic [INDEX_WIDTH-1:0]    index_t;
    typedef logic [BANK_WIDTH-1:0]     bank_t;
    typedef logic [WAY_WIDTH-1:0]      way_t;
    typedef logic [CPU_DATA_WIDTH-1:0] word_t;
    typedef logic [WORD_BYTES-1:0]     strb_t;
    typedef logic [LINE_WIDTH-1:0]     line_t;
    typedef logic [CPU_ID_WIDTH-1:0]   cpu_id_t;
    typedef logic [AXI_ID_WIDTH-1:0]   axi_id_t;
    typedef logic [AXI_STRB_WIDTH-1:0] axi_strb_t;
    typedef logic [$clog2(AXI_BEATS)-1:0] beat_t;

    // Payloads only. Valid and ready are separate handshake signals.
    typedef struct packed {
        cpu_id_t id;
        addr_t   addr;
        logic    write;
        word_t   wdata;
        strb_t   wstrb;
    } cpu_req_t;

    typedef struct packed {
        cpu_id_t id;
        word_t   rdata;
        logic    error;
    } cpu_resp_t;

    typedef struct packed {
        addr_t   addr;
        axi_id_t id;
    } line_rd_req_t;

    typedef struct packed {
        line_t   data;
        axi_id_t id;
        logic    error;
    } line_rd_resp_t;

    typedef struct packed {
        addr_t   addr;
        axi_id_t id;
        line_t   data;
    } line_wr_req_t;

    typedef struct packed {
        axi_id_t id;
        logic    error;
    } line_wr_resp_t;

    // Byte address, from MSB to LSB: tag | set index | bank | byte.
    function automatic tag_t get_tag(input addr_t addr);
        return tag_t'(addr >> (OFFSET_WIDTH + INDEX_WIDTH));
    endfunction

    function automatic index_t get_index(input addr_t addr);
        return index_t'(addr >> OFFSET_WIDTH);
    endfunction

    function automatic bank_t get_bank(input addr_t addr);
        return bank_t'(addr >> BYTE_WIDTH);
    endfunction

    function automatic addr_t get_line_addr(input addr_t addr);
        return addr & ~addr_t'(LINE_SIZE_BYTES - 1);
    endfunction

    // Bank 0 holds the lowest-addressed word in the low bits of the line.
    function automatic word_t get_word(input line_t line, input bank_t bank);
        return line[bank * CPU_DATA_WIDTH +: CPU_DATA_WIDTH];
    endfunction
endpackage
