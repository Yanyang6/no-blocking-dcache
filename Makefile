export CCACHE_DIR ?= $(CURDIR)/build/ccache
export CCACHE_TEMPDIR ?= $(CURDIR)/build/ccache-tmp

TOP       ?= smoke
TRACE     ?= 0
JOBS      ?= 4
VERILATOR ?= verilator
VIEWER    ?= gtkwave
TB        ?= testbench/tests/$(TOP).cc
OUT       := build/v1/$(TOP)/trace-$(TRACE)
FLAGS     := --top-module $(TOP) --assert -Wall -f rtl/files.f $(EXTRA_FLAGS)
ifneq ($(filter dcache_core dcache_top,$(TOP)),)
PERF_SRC := testbench/monitors/dcache_perf.sv testbench/monitors/dcache_perf.cc
endif
ifeq ($(TOP),smoke)
FLAGS     += testbench/tests/smoke.sv
endif
ifeq ($(TRACE),1)
FLAGS     += --trace-fst
endif

.PHONY: lint build run wave clean
lint:
	$(VERILATOR) --lint-only $(FLAGS)

build:
	@mkdir -p $(OUT)
	$(VERILATOR) --cc --exe --build -j $(JOBS) $(FLAGS) $(abspath $(PERF_SRC)) --Mdir $(OUT) \
		-CFLAGS "-I$(CURDIR)/testbench/include" $(abspath $(TB)) $(abspath $(wildcard testbench/src/*.cc))

run: build
	cd $(OUT) && ./V$(TOP) $(ARGS)

# Test drivers write wave.fst when VM_TRACE is enabled.
wave:
	$(MAKE) run TRACE=1
	$(VIEWER) build/v1/$(TOP)/trace-1/wave.fst

clean:
	rm -rf build

# The package has no ports or clock. Run its self-checking SystemVerilog test.
.PHONY: test-pkg
test-pkg:
	@mkdir -p build/dcache_pkg_test
	$(VERILATOR) --binary -j $(JOBS) --assert -Wall --top-module dcache_pkg_test \
		--Mdir build/dcache_pkg_test -f rtl/files.f testbench/tests/dcache_pkg_test.sv
	build/dcache_pkg_test/Vdcache_pkg_test

# Keep the two parameterizations in separate Verilator build directories.
.PHONY: test-sram
test-sram:
	$(MAKE) run TOP=sram_1rw
	$(MAKE) run TOP=sram_1rw OUT=build/v1/sram_1rw/tag-$(TRACE) \
		EXTRA_FLAGS="-GDATA_WIDTH=21 -GMASK_WIDTH=1 -CFLAGS -DTAG_SRAM"

.PHONY: test-plru test-metadata
test-plru:
	$(MAKE) run TOP=dcache_plru

test-metadata:
	$(MAKE) run TOP=dcache_metadata

.PHONY: test-tag test-data
test-tag:
	$(MAKE) run TOP=dcache_tag_array

test-data:
	$(MAKE) run TOP=dcache_data_array

.PHONY: test-axi
test-axi:
	$(MAKE) run TOP=axi4_line_controller

.PHONY: test-miss
test-miss:
	$(MAKE) run TOP=dcache_miss_handler

.PHONY: test-core
test-core:
	$(MAKE) run TOP=dcache_core

.PHONY: test-top test-v1
test-top:
	$(MAKE) run TOP=dcache_top

test-v1: test-pkg test-sram test-plru test-metadata test-tag test-data test-axi test-miss test-core test-top

# Each workload starts with a fresh DUT, AXI memory and reference model.
SEED ?= 12
COUNT ?= 50000
.PHONY: bench-v1
bench-v1:
	$(MAKE) build TOP=dcache_top TRACE=0
	@set -e; for workload in hot stream conflict random mixed; do \
		build/v1/dcache_top/trace-0/Vdcache_top $(SEED) $(COUNT) $$workload; \
	done

# Use the unmodified P12 driver and RTL in an isolated build tree.
V0_REV := b839349c6f5b813827820c99ac4a809613855953
V0_DIR := build/baseline-$(V0_REV)
.PHONY: test-v0 bench-v0 compare-v1
$(V0_DIR)/Makefile:
	@mkdir -p $(V0_DIR)
	git archive $(V0_REV) Makefile rtl testbench | tar -x -C $(V0_DIR)

test-v0 bench-v0: $(V0_DIR)/Makefile
	$(MAKE) -C $(V0_DIR) $@

compare-v1:
	@mkdir -p build/v1
	$(MAKE) bench-v0 > build/v1/baseline.log
	$(MAKE) bench-v1 > build/v1/bench.log
	python3 testbench/compare.py build/v1/baseline.log build/v1/bench.log
