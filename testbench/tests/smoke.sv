// P0 only: verify the simulator and clock without depending on cache RTL.
module smoke (
    input  logic clk_i,
    input  logic data_i,
    output logic data_o
);
    always_ff @(posedge clk_i)
        data_o <= data_i;
endmodule
