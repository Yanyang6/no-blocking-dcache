export CCACHE_DIR ?= $(CURDIR)/build/ccache
export CCACHE_TEMPDIR ?= $(CURDIR)/build/ccache-tmp

TOP       ?= smoke
TRACE     ?= 0
JOBS      ?= 4
VERILATOR ?= verilator
VIEWER    ?= gtkwave
TB        ?= testbench/tests/$(TOP).cc
OUT       := build/$(TOP)/trace-$(TRACE)
FLAGS     := --top-module $(TOP) --assert -Wall -f rtl/files.f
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
	$(VERILATOR) --cc --exe --build -j $(JOBS) $(FLAGS) --Mdir $(OUT) \
		-CFLAGS "-I$(CURDIR)/testbench/include" $(abspath $(TB)) $(abspath $(wildcard testbench/src/*.cc))

run: build
	cd $(OUT) && ./V$(TOP) $(ARGS)

# Test drivers write wave.fst when VM_TRACE is enabled.
wave:
	$(MAKE) run TRACE=1
	$(VIEWER) build/$(TOP)/trace-1/wave.fst

clean:
	rm -rf build
