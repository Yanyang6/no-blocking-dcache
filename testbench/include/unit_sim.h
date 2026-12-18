#pragma once

#include "verilated.h"
#if VM_TRACE
#include "verilated_fst_c.h"
#endif

// Drive inputs before step(false), then sample around step(true).
template <typename Dut>
struct UnitSim {
    VerilatedContext context;
    Dut dut{&context};
#if VM_TRACE
    VerilatedFstC trace;
#endif

    UnitSim() {
#if VM_TRACE
        context.traceEverOn(true);
        dut.trace(&trace, 2);
        trace.open("wave.fst");
#endif
    }

    void step(bool clk) {
        dut.clk_i = clk;
        dut.eval();
#if VM_TRACE
        trace.dump(context.time());
#endif
        context.timeInc(1);
    }

    ~UnitSim() {
        dut.final();
#if VM_TRACE
        trace.close();
#endif
    }
};
