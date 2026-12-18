#include "Vsmoke.h"
#include <cstdio>
#if VM_TRACE
#include "verilated_fst_c.h"
#endif

int main(int argc, char** argv) {
    VerilatedContext context;
    context.commandArgs(argc, argv);
    Vsmoke dut{&context};
#if VM_TRACE
    context.traceEverOn(true);
    VerilatedFstC trace;
    dut.trace(&trace, 1);
    trace.open("wave.fst");
#endif
    auto step = [&](bool clk) {
        dut.clk_i = clk;
        dut.eval();
#if VM_TRACE
        trace.dump(context.time());
#endif
        context.timeInc(1);
    };

    bool passed = true;
    for (int i = 0; i < 8; ++i) {
        dut.data_i = i & 1;
        step(false);
        if (i > 0 && dut.data_o == dut.data_i) passed = false;
        step(true);
        if (dut.data_o != dut.data_i) passed = false;
    }
    dut.final();
#if VM_TRACE
    trace.close();
#endif
    std::puts(passed ? "P0 smoke PASS" : "P0 smoke FAIL");
    return passed ? 0 : 1;
}
