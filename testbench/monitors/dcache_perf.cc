#include "dcache_perf.h"
#include "svdpi.h"

PerfSample dpi::observed;
unsigned dpi::sample_count = 0;

// Each test executable simulates one core. The driver consumes the sample
// after eval() returns, outside the DPI callback.
extern "C" void dcache_perf_sample(svBit hit, svBit miss, svBit busy, svBit priority_wait,
                                   svBit same_set, svBit bank, svBit stall, svBit hold) {
    dpi::observed = {bool(hit), bool(miss), bool(busy), bool(priority_wait),
                     bool(same_set), bool(bank), bool(stall), bool(hold)};
    ++dpi::sample_count;
}
