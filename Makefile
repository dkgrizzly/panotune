# SPDX-License-Identifier: GPL-3.0-or-later
# PanoTune — Top-Level Build & Verification Makefile

SHELL := /bin/bash

PART           := xc3s1600e-5-fg320
ISE_SETTINGS   ?= /opt/Xilinx/14.7/ISE_DS/settings64.sh
OPENFPGALOADER ?= $(shell command -v /home/grizzly/.local/bin/openFPGALoader || command -v openFPGALoader)
CABLE          ?= dirtyJtag

YOSYS          ?= yosys
IVERILOG       ?= iverilog
VVP            ?= vvp
VERILATOR      ?= verilator
RV_PREFIX      ?= riscv64-unknown-elf-
RV_GCC         := $(RV_PREFIX)gcc
RV_OBJDUMP     := $(RV_PREFIX)objdump
RV_SIZE        := $(RV_PREFIX)size
PYTHON         ?= python3

BUILD_DIR      := build

.PHONY: help check-tools check-licenses smoke-sim smoke-synth smoke-bit smoke-prog rv32-check clean

help:
	@echo "PanoTune Build Targets:"
	@echo "  make check-tools    - Verify all required gateware/firmware/programmer tools"
	@echo "  make check-licenses - Audit SPDX GPL-3.0-or-later compliance"
	@echo "  make smoke-sim      - Run Milestone 0 Icarus Verilog smoke testbench"
	@echo "  make smoke-synth    - Synthesize Milestone 0 smoke_top with Yosys"
	@echo "  make smoke-bit      - Place, route, time & generate smoke_top.bit (ISE 14.7 CLI)"
	@echo "  make smoke-prog     - Load smoke_top.bit into XC3S1600E SRAM via DirtyJTAG"
	@echo "  make rv32-check     - Verify RV32IMC + picolibc compilation & ELF32 output"
	@echo "  make clean          - Remove build/ and obj_dir/ artifacts"

check-tools:
	@echo "=== Checking PanoTune Toolchain ==="
	@$(YOSYS) -V
	@$(IVERILOG) -V | head -n 1
	@$(VERILATOR) --version
	@$(RV_GCC) --version | head -n 1
	@test -f "$(ISE_SETTINGS)" || (echo "ERROR: ISE settings not found at $(ISE_SETTINGS)" && exit 1)
	@echo "ISE 14.7 CLI: $(ISE_SETTINGS)"
	@test -x "$(OPENFPGALOADER)" || (echo "ERROR: openFPGALoader not found" && exit 1)
	@echo "openFPGALoader: $(OPENFPGALOADER)"

check-licenses:
	@$(PYTHON) tools/check_licenses.py

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

smoke-sim: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_smoke.vvp \
		rtl/top/smoke_top.v sim/tb/tb_smoke.v
	$(VVP) $(BUILD_DIR)/tb_smoke.vvp

smoke-synth: $(BUILD_DIR)
	$(YOSYS) -q -l $(BUILD_DIR)/smoke_synth.log -p "\
		read_verilog rtl/top/smoke_top.v; \
		synth_xilinx -family xc3se -ise -flatten -top smoke_top; \
		delete t:\$$scopeinfo; \
		stat; \
		write_edif $(BUILD_DIR)/smoke_top.edif"
	@grep -E "Number of cells:|DCM_SP|RAMB16|MULT18X18" $(BUILD_DIR)/smoke_synth.log || true

smoke-bit: smoke-synth
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	ngdbuild -p $(PART) -uc ../constraints/smoke_g1.ucf smoke_top.edif smoke_top.ngd && \
	map -p $(PART) -pr b -w -o smoke_top_map.ncd smoke_top.ngd smoke_top.pcf && \
	par -w smoke_top_map.ncd smoke_top.ncd smoke_top.pcf && \
	trce -v 3 -s 5 -n 3 -fastpaths smoke_top.ncd smoke_top.pcf -o smoke_top.twr && \
	bitgen -w smoke_top.ncd smoke_top.bit smoke_top.pcf
	@ls -lh $(BUILD_DIR)/smoke_top.bit
	@grep -E "Timing errors:|0 errors" $(BUILD_DIR)/smoke_top.twr | head -n 5 || true

smoke-prog:
	$(OPENFPGALOADER) -c $(CABLE) $(BUILD_DIR)/smoke_top.bit

rv32-check: $(BUILD_DIR)
	$(RV_GCC) -march=rv32imc -mabi=ilp32 -Os -Wall -Werror -ffreestanding -nostdlib \
		-Wl,-e,_start -Ttext=0x40000000 tools/rv32_smoke.c -o $(BUILD_DIR)/rv32_smoke_nostdlib.elf
	$(RV_GCC) -march=rv32imc -mabi=ilp32 -Os -Wall -Werror -DUSE_PICOLIBC --specs=picolibc.specs \
		-Wl,--defsym=__flash=0x40000000,--defsym=__ram=0x40080000 \
		tools/rv32_smoke.c -o $(BUILD_DIR)/rv32_smoke_picolibc.elf
	$(RV_OBJDUMP) -f $(BUILD_DIR)/rv32_smoke_nostdlib.elf | grep -E "elf32-(littleriscv|riscv)"
	$(RV_OBJDUMP) -f $(BUILD_DIR)/rv32_smoke_picolibc.elf | grep -E "elf32-(littleriscv|riscv)"
	$(RV_SIZE) $(BUILD_DIR)/rv32_smoke_nostdlib.elf $(BUILD_DIR)/rv32_smoke_picolibc.elf

clean:
	rm -rf $(BUILD_DIR) obj_dir
