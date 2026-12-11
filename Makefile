CXX := g++
CXXFLAGS := -O3 -std=c++17 -Wall -Wextra
PYTHON := python3
BUILD := build

BINS := $(BUILD)/test_correctness \
        $(BUILD)/exp1_theory \
        $(BUILD)/exp2_engineering \
        $(BUILD)/exp2a_99pct \
        $(BUILD)/exp3_phase_diagram \
        $(BUILD)/exp4_gamma_sweep

.PHONY: all build test run plot clean

all: test run plot

$(BUILD):
	mkdir -p $(BUILD)

build: $(BINS)

$(BUILD)/%: src/%.cpp src/hash_tables.hpp src/hash_common.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

test: $(BUILD)/test_correctness
	./$(BUILD)/test_correctness

run: build
	./$(BUILD)/exp1_theory
	./$(BUILD)/exp2_engineering
	./$(BUILD)/exp2a_99pct
	./$(BUILD)/exp3_phase_diagram
	./$(BUILD)/exp4_gamma_sweep

plot:
	$(PYTHON) scripts/plot_exp1a_clean.py
	$(PYTHON) scripts/plot_exp2a_v2.py
	$(PYTHON) scripts/plot_exp3_clean.py
	$(PYTHON) scripts/plot_exp4_gamma.py

clean:
	rm -rf $(BUILD)
