module dcache_pkg_test;
    import dcache_pkg::*;

    // Check against the fixed V0 layout, independently of the derived widths.
    task automatic check_addr(input addr_t addr);
        assert (get_tag(addr) == addr[31:11] &&
                get_index(addr) == addr[10:5] &&
                get_bank(addr) == addr[4:2] &&
                get_line_addr(addr) == {addr[31:5], 5'b0})
            else $fatal(1, "Address decode failed at %08h", addr);
    endtask

    initial begin
        line_t line;
        assert (NUM_SETS == 64 && NUM_WAYS == 4 && NUM_BANKS == 8);
        assert ($bits(addr_t) == 32 && $bits(tag_t) == 21 && $bits(index_t) == 6);
        assert ($bits(bank_t) == 3 && $bits(way_t) == 2 && $bits(strb_t) == 4);
        assert ($bits(word_t) == 32 && $bits(line_t) == 256);
        assert (AXI_BEATS == 8 && $bits(beat_t) == 3 && $bits(axi_strb_t) == 4);
        assert ($bits(cpu_req_t) == 73 && $bits(cpu_resp_t) == 37);
        assert ($bits(line_rd_req_t) == 35 && $bits(line_rd_resp_t) == 260);
        assert ($bits(line_wr_req_t) == 291 && $bits(line_wr_resp_t) == 4);

        // Sweep every set, bank and byte at three tags, including 0xffffffff.
        for (int unsigned i = 0; i < 2048; i++) begin
            check_addr(i);
            check_addr(32'h8000_0000 + i);
            check_addr(32'hffff_f800 + i);
        end
        for (int i = 11; i < 32; i++)
            check_addr(32'h1 << i);

        line = {32'd7, 32'd6, 32'd5, 32'd4, 32'd3, 32'd2, 32'd1, 32'd0};
        for (int unsigned i = 0; i < 8; i++)
            assert (get_word(line, bank_t'(i)) == i)
                else $fatal(1, "Word selection failed at bank %0d", i);

        $display("P1 dcache_pkg PASS");
        $finish;
    end
endmodule
