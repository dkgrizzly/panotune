# SPDX-License-Identifier: GPL-3.0-or-later
# PanoTune — Top-Level Build & Verification Makefile

SHELL := /bin/bash

PART           := xc3s1600e-5-fg320
G2_PART        ?= xc6slx150-2-fgg484
G2C_PART       ?= xc6slx100-3-fgg484
ISE_SETTINGS   ?= /opt/Xilinx/14.7/ISE_DS/settings64.sh
OPENFPGALOADER ?= $(shell command -v /home/grizzly/.local/bin/openFPGALoader || command -v openFPGALoader)
XC3SPROG       ?= xc3sprog
CABLE          ?= dirtyJtag

YOSYS          ?= yosys
IVERILOG       ?= iverilog
VVP            ?= vvp
VERILATOR      ?= verilator
RV_PREFIX      ?= riscv64-unknown-elf-
RV_GCC         := $(RV_PREFIX)gcc
RV_OBJCOPY     := $(RV_PREFIX)objcopy
RV_OBJDUMP     := $(RV_PREFIX)objdump
RV_SIZE        := $(RV_PREFIX)size
RV_ARCH        := -march=rv32imc_zicsr_zifencei -mabi=ilp32
PYTHON         ?= python3
HOST_SAN_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -g
HOST_SAN_ENV   := ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

BUILD_DIR      := build

PT_VERSION     := $(shell tr -d '[:space:]' < VERSION)
PT_VER_MAJOR   := $(word 1,$(subst ., ,$(PT_VERSION)))
PT_VER_MINOR   := $(word 2,$(subst ., ,$(PT_VERSION)))
PT_VER_PATCH   := $(word 3,$(subst ., ,$(PT_VERSION)))
PT_GIT_REV     := $(shell git rev-parse --short=8 HEAD 2>/dev/null || echo 00000000)
PT_GIT_DIRTY   := $(shell git status --porcelain 2>/dev/null | grep -q . && echo 1 || echo 0)
PT_FW_DEFS     := -DPT_FW_VERSION=\"$(PT_VERSION)\" -DPT_FW_GIT_REV=\"$(PT_GIT_REV)\" -DPT_FW_GIT_DIRTY=$(PT_GIT_DIRTY)

HAZARD3_INC    := -Irtl/third_party/hazard3 -Irtl/third_party/hazard3/arith
HAZARD3_SRCS   := \
	rtl/third_party/hazard3/hazard3_cpu_2port.v \
	rtl/third_party/hazard3/hazard3_core.v \
	rtl/third_party/hazard3/hazard3_frontend.v \
	rtl/third_party/hazard3/hazard3_decode.v \
	rtl/third_party/hazard3/hazard3_instr_decompress.v \
	rtl/third_party/hazard3/hazard3_csr.v \
	rtl/third_party/hazard3/hazard3_irq_ctrl.v \
	rtl/third_party/hazard3/hazard3_pmp.v \
	rtl/third_party/hazard3/hazard3_power_ctrl.v \
	rtl/third_party/hazard3/hazard3_regfile_1w2r.v \
	rtl/third_party/hazard3/hazard3_triggers.v \
	rtl/third_party/hazard3/arith/hazard3_alu.v \
	rtl/third_party/hazard3/arith/hazard3_branchcmp.v \
	rtl/third_party/hazard3/arith/hazard3_mul_fast.v \
	rtl/third_party/hazard3/arith/hazard3_muldiv_seq.v \
	rtl/third_party/hazard3/arith/hazard3_onehot_encode.v \
	rtl/third_party/hazard3/arith/hazard3_onehot_priority.v \
	rtl/third_party/hazard3/arith/hazard3_onehot_priority_dynamic.v \
	rtl/third_party/hazard3/arith/hazard3_priority_encode.v \
	rtl/third_party/hazard3/arith/hazard3_shift_barrel.v

NET_RTL_SRCS   := \
	rtl/net/eth_crc32.v \
	rtl/net/eth_crc32_8b.v \
	rtl/net/dp_bram_8x32.v \
	rtl/net/eth_mdio.v \
	rtl/net/eth_mac.v

USB_RTL_SRCS   := \
	rtl/usb/isp1760_bridge.v \
	rtl/usb/ulpi_usb_host.v

AUDIO_RTL_SRCS := \
	rtl/audio/dp_bram_1024x32_cdc.v \
	rtl/audio/idt_i2c_ctrl.v \
	rtl/audio/audio_i2s_dma.v

VGA_RTL_SRCS   := \
	rtl/audio/dp_bram_512x32_cdc.v \
	rtl/vga/vga_text_ctrl.v

CRYPTO_RTL_SRCS := \
	rtl/third_party/secworks/aes/aes_sbox.v \
	rtl/third_party/secworks/aes/aes_inv_sbox.v \
	rtl/third_party/secworks/aes/aes_key_mem.v \
	rtl/third_party/secworks/aes/aes_encipher_block.v \
	rtl/third_party/secworks/aes/aes_decipher_block.v \
	rtl/third_party/secworks/aes/aes_core.v \
	rtl/third_party/secworks/chacha/chacha_qr.v \
	rtl/third_party/secworks/chacha/chacha_core.v \
	rtl/crypto/aes_enc_core.v \
	rtl/crypto/ghash_core.v \
	rtl/crypto/crypto_accel.v

SOC_RTL_SRCS   := \
	$(HAZARD3_SRCS) \
	rtl/cpu/icache.v \
	rtl/cpu/dcache.v \
	rtl/cpu/ahb_interconnect.v \
	rtl/mem/boot_sram.v \
	rtl/mem/spi_master.v \
	rtl/periph/timer_irq.v \
	rtl/periph/uart_dbg.v \
	rtl/periph/gpio_ctrl.v \
	$(NET_RTL_SRCS) \
	$(USB_RTL_SRCS) \
	$(AUDIO_RTL_SRCS) \
	$(VGA_RTL_SRCS) \
	$(CRYPTO_RTL_SRCS) \
	rtl/top/panotune_soc.v

LPDDR_SRCS     := \
	rtl/mem/lpddr_phy_s3e.v \
	rtl/mem/lpddr_ctrl.v

DDR2_SRCS      := \
	rtl/mem/ddr2_phy_s6.v \
	rtl/mem/ddr2_ctrl.v

G2_RTL_SRCS    := \
	rtl/vga/dvi_ch7301_tx.v \
	rtl/boards/g2/g2_clock_reset.v \
	rtl/boards/g2/g2_audio_clkgen.v \
	rtl/boards/g2/panotune_g2_top.v

.PHONY: help check-tools check-licenses smoke-sim smoke-synth smoke-bit smoke-prog \
        gateware-bin release test-all test-flash-tools \
        rv32-check fw-boot fw-audio fw-usb fw-net fw-modules test-m1-unit test-m1-boot test-m2-lpddr test-m2-boot \
        test-m3-rtl test-m3-codecs test-m3-audio test-m4-bridge test-m4-usb test-m5a-mac test-m5a-netboot \
        test-m5b-unit test-m5b-net test-m6-unit test-m6-verilator test-m7-rtl test-m7-verilator \
        test-m10-unit test-m10-verilator test-m9-unit test-m9-verilator test-m11-unit test-m11-verilator \
        test-m12a-unit test-m12a-verilator test-m12b-unit test-m12b-verilator \
        test-m12c-unit test-m12c-verilator test-m13-unit test-m13-verilator \
        test-m14-unit test-m14-verilator test-m15-unit test-m15-verilator \
        test-m16-unit test-m16-verilator \
        test-m17-unit test-m17-verilator test-m18-rtl test-m19-unit test-m19-verilator \
        test-g2-ddr2 test-g2-eth test-g2-ulpi test-g2-dvi test-g2-unit test-g2-verilator \
        soc-g2-synth soc-g2-ngd soc-g2-bit soc-g2-prog \
        test-img-unit test-hid-unit test-host-san soc-synth soc-bit soc-prog clean

help:
	@echo "PanoTune Build Targets (Users):"
	@echo "  make release        - Build full release bundle (gateware.bin, net_app.ptfw, *.pmod, manifest.json)"
	@echo "  make soc-bit        - Build panotune_top.bit + gateware.bin FPGA bitstream (Yosys + ISE 14.7)"
	@echo "  make gateware-bin   - Extract raw build/gateware.bin from build/panotune_top.bit"
	@echo "  make fw-net         - Build net_app.bin (TCP/IP, Web UI, Icecast, SlimProto)"
	@echo "  make fw-modules     - Build loadable *.pmod modules (snapcast, rtp_udp, mpd, sendspin, maxmod)"
	@echo "  make fw-audio       - Build audio_app.bin (Audio codecs & I2S test/playback)"
	@echo "  make fw-usb         - Build usb_app.bin (Standalone USB host & FAT32 player)"
	@echo "  make soc-prog       - Load panotune_top_jtag.bit into FPGA SRAM via DirtyJTAG"
	@echo "  make clean          - Remove build/ and obj_dir/ artifacts"
	@echo ""
	@echo "PanoTune Verification Targets (Developers — see CONTRIBUTING.md):"
	@echo "  make test-all       - Run the complete M0-M15 RTL, codec, host sanitizer & Verilator regression"
	@echo "  make check-tools    - Verify all developer gateware/firmware/sim tools"
	@echo "  make check-licenses - Audit SPDX GPL-3.0-or-later compliance"
	@echo "  make rv32-check     - Verify RV32IMC + picolibc compilation & ELF32 output"
	@echo "  make test-m1-unit   - Run Milestone 1 Icarus unit tests (caches + periphs)"
	@echo "  make test-m2-lpddr  - Run Milestone 2 JEDEC Mobile LPDDR stress testbench"
	@echo "  make test-m2-boot   - Run Verilator full-SoC + LPDDR LZ4 boot + CRC fault tests"
	@echo "  make test-m3-rtl    - Run Milestone 3 audio I2S/I2C/IDT RTL unit testbench"
	@echo "  make test-m3-codecs - Verify fixed-point WAV/FLAC/MP3 accuracy & SNR"
	@echo "  make test-m3-audio  - Run Verilator full-SoC audio CPU%% & .wav capture"
	@echo "  make test-m4-bridge - Run Milestone 4 ISP1760 AHB bridge Icarus testbench"
	@echo "  make test-m4-usb    - Run Verilator full-SoC USB/FAT32/HID/.pmod test"
	@echo "  make test-m5a-mac   - Run Milestone 5a Ethernet MAC + MDIO Icarus testbench"
	@echo "  make test-m5a-netboot - Run Verilator full-SoC DHCP/ARP/ICMP/UDP netboot test"
	@echo "  make test-m5b-unit  - Run host TCP/IP/mDNS/HTTP/Icecast/SlimProto unit tests"
	@echo "  make test-m5b-net   - Run Verilator full-SoC Web UI/SSE/PTCF/Icecast/SlimProto test"
	@echo "  make test-m6-unit   - Run host M6 snapcast.pmod & rtp_udp.pmod unit tests"
	@echo "  make test-m6-verilator - Run Verilator full-SoC snapcast & rtp_udp module test"
	@echo "  make test-m10-unit  - Run host M10 mpd.pmod TCP 6600 server unit tests"
	@echo "  make test-m10-verilator - Run Verilator full-SoC mpd.pmod module test"
	@echo "  make test-m11-unit  - Run host M11 Dynamic Codec ABI & maxmod.pmod unit tests"
	@echo "  make test-m11-verilator - Run Verilator full-SoC maxmod.pmod tracker module test"
	@echo "  make test-m12a-unit - Run host M12a flac.pmod unit tests"
	@echo "  make test-m12a-verilator - Run Verilator full-SoC flac.pmod streaming test"
	@echo "  make test-m12b-unit - Run host M12b mp3.pmod unit tests"
	@echo "  make test-m12b-verilator - Run Verilator full-SoC mp3.pmod streaming test"
	@echo "  make smoke-sim / smoke-synth / smoke-bit / smoke-prog - M0 bring-up targets"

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

# ------------------------------------------------------------------------------
# Milestone 0 Targets
# ------------------------------------------------------------------------------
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
		write_edif -pvector ang $(BUILD_DIR)/smoke_top.edif"
	$(PYTHON) tools/fix_xilinx_edif.py $(BUILD_DIR)/smoke_top.edif
	@grep -E "Number of cells:|DCM_SP|RAMB16|MULT18X18" $(BUILD_DIR)/smoke_synth.log || true

smoke-bit: smoke-synth
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	ngdbuild -p $(PART) -uc ../constraints/smoke_g1.ucf smoke_top.edif smoke_top.ngd && \
	map -p $(PART) -pr b -w -o smoke_top_map.ncd smoke_top.ngd smoke_top.pcf && \
	par -w smoke_top_map.ncd smoke_top.ncd smoke_top.pcf && \
	trce -v 3 -s 5 -n 3 -fastpaths smoke_top.ncd smoke_top.pcf -o smoke_top.twr && \
	bitgen -w -g StartupClk:Cclk smoke_top.ncd smoke_top.bit smoke_top.pcf && \
	bitgen -w -g StartupClk:JtagClk smoke_top.ncd smoke_top_jtag.bit smoke_top.pcf
	@ls -lh $(BUILD_DIR)/smoke_top.bit $(BUILD_DIR)/smoke_top_jtag.bit
	@grep -E "Timing errors:|0 errors" $(BUILD_DIR)/smoke_top.twr | head -n 5 || true

smoke-prog:
	$(OPENFPGALOADER) -c $(CABLE) $(BUILD_DIR)/smoke_top_jtag.bit

rv32-check: $(BUILD_DIR)
	$(RV_GCC) -march=rv32imc -mabi=ilp32 -Os -Wall -Werror -ffreestanding -nostdlib \
		-Wl,-e,_start -Ttext=0x40000000 tools/rv32_smoke.c -o $(BUILD_DIR)/rv32_smoke_nostdlib.elf
	$(RV_GCC) -march=rv32imc -mabi=ilp32 -Os -Wall -Werror -DUSE_PICOLIBC --specs=picolibc.specs \
		-Wl,--defsym=__flash=0x40000000,--defsym=__ram=0x40080000 \
		tools/rv32_smoke.c -o $(BUILD_DIR)/rv32_smoke_picolibc.elf
	$(RV_OBJDUMP) -f $(BUILD_DIR)/rv32_smoke_nostdlib.elf | grep -E "elf32-(littleriscv|riscv)"
	$(RV_OBJDUMP) -f $(BUILD_DIR)/rv32_smoke_picolibc.elf | grep -E "elf32-(littleriscv|riscv)"
	$(RV_SIZE) $(BUILD_DIR)/rv32_smoke_nostdlib.elf $(BUILD_DIR)/rv32_smoke_picolibc.elf

# ------------------------------------------------------------------------------
# Milestone 1 Targets
# ------------------------------------------------------------------------------
fw-boot: $(BUILD_DIR)
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib \
		-Ifw/boot -Wl,-T,fw/boot/boot.ld \
		fw/boot/start.S fw/boot/boot_main.c fw/boot/eth_netboot.c fw/boot/lz4_dec.c \
		-o $(BUILD_DIR)/boot.elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/boot.elf $(BUILD_DIR)/boot.bin
	$(RV_SIZE) $(BUILD_DIR)/boot.elf
	$(PYTHON) tools/bin2hex32.py $(BUILD_DIR)/boot.bin -o $(BUILD_DIR)/boot.hex --words 2048

	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib \
		-Ifw/boot -Wl,-T,fw/boot/test_app.ld \
		fw/boot/test_app_start.S fw/boot/test_app.c \
		-o $(BUILD_DIR)/test_app.elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/test_app.elf $(BUILD_DIR)/test_app.bin
	$(RV_SIZE) $(BUILD_DIR)/test_app.elf
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/test_app.bin -o $(BUILD_DIR)/test_app.ptfw \
		--flash-hex $(BUILD_DIR)/flash_sim.hex
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/test_app.bin -o $(BUILD_DIR)/test_app_bad.ptfw \
		--corrupt-crc --flash-hex $(BUILD_DIR)/flash_sim_bad.hex

test-m1-unit: $(BUILD_DIR)
	$(IVERILOG) -g2012 -Wall -o $(BUILD_DIR)/tb_caches.vvp \
		rtl/cpu/icache.v rtl/cpu/dcache.v rtl/cpu/ahb_interconnect.v \
		sim/models/sim_ram.v sim/tb/tb_caches.v
	$(VVP) $(BUILD_DIR)/tb_caches.vvp
	$(IVERILOG) -g2012 -Wall -o $(BUILD_DIR)/tb_periph.vvp \
		rtl/periph/timer_irq.v rtl/periph/uart_dbg.v rtl/periph/gpio_ctrl.v \
		rtl/mem/spi_master.v sim/models/m25p80_model.v sim/tb/tb_periph.v
	$(VVP) $(BUILD_DIR)/tb_periph.vvp

test-m2-lpddr: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_lpddr.vvp \
		$(LPDDR_SRCS) sim/models/lpddr_model.v sim/tb/tb_lpddr.v
	$(VVP) $(BUILD_DIR)/tb_lpddr.vvp

test-m2-boot: fw-boot
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_boot.cpp \
		--Mdir $(BUILD_DIR)/obj_m2_ok -o tb_soc_boot_ok
	$(BUILD_DIR)/obj_m2_ok/tb_soc_boot_ok
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_bad.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_boot.cpp \
		--Mdir $(BUILD_DIR)/obj_m2_bad -o tb_soc_boot_bad
	$(BUILD_DIR)/obj_m2_bad/tb_soc_boot_bad --expect-crc-err

test-m1-boot: test-m2-boot

test-m3-rtl: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_audio_subsys.vvp \
		$(AUDIO_RTL_SRCS) sim/models/sim_ram.v sim/tb/tb_audio_subsys.v
	$(VVP) $(BUILD_DIR)/tb_audio_subsys.vvp

test-m3-codecs:
	$(PYTHON) tools/test_codecs.py

AUDIO_FW_SRCS := \
	fw/audio_app/audio_app_start.S \
	fw/audio_app/audio_app.c \
	fw/drivers/idt_ics307.c \
	fw/drivers/wm8750.c \
	fw/drivers/audio_dma.c \
	fw/codecs/codec_wav.c \
	fw/codecs/codec_flac.c \
	fw/codecs/codec_mp3.c

fw-audio: $(BUILD_DIR)
	$(PYTHON) tools/mk_test_audio.py -o $(BUILD_DIR)/test_audio_clips.h
	$(RV_GCC) $(RV_ARCH) -O2 -Wall -Werror -ffreestanding -nostdlib \
		-Ifw/boot -Ifw/drivers -Ifw/codecs -I$(BUILD_DIR) -Wl,-T,fw/audio_app/audio_app.ld \
		$(AUDIO_FW_SRCS) -o $(BUILD_DIR)/audio_app.elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/audio_app.elf $(BUILD_DIR)/audio_app.bin
	$(RV_SIZE) $(BUILD_DIR)/audio_app.elf
	$(RV_GCC) $(RV_ARCH) -O2 -Wall -Werror -ffreestanding -nostdlib -DSIM_M3_SELFTEST \
		-Ifw/boot -Ifw/drivers -Ifw/codecs -I$(BUILD_DIR) -Wl,-T,fw/audio_app/audio_app.ld \
		$(AUDIO_FW_SRCS) -o $(BUILD_DIR)/audio_app_sim.elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/audio_app_sim.elf $(BUILD_DIR)/audio_app_sim.bin
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/audio_app_sim.bin -o $(BUILD_DIR)/audio_app_sim.ptfw \
		--flash-hex $(BUILD_DIR)/flash_sim_m3.hex

test-m3-audio: fw-boot fw-audio
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m3.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_audio.cpp \
		--Mdir $(BUILD_DIR)/obj_m3_audio -o tb_soc_audio
	$(BUILD_DIR)/obj_m3_audio/tb_soc_audio

test-m4-bridge: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_isp1760_bridge.vvp \
		$(USB_RTL_SRCS) sim/tb/tb_isp1760_bridge.v
	$(VVP) $(BUILD_DIR)/tb_isp1760_bridge.vvp

USB_FW_SRCS := \
	fw/usb_app/usb_app_start.S \
	fw/usb_app/usb_app.c \
	fw/drivers/usb_isp1760.c \
	fw/drivers/usb_ulpi.c \
	fw/drivers/usb_msc.c \
	fw/drivers/fat32.c \
	fw/drivers/usb_hid.c \
	fw/kernel/standalone_ui.c \
	fw/kernel/pmod_loader.c

fw-usb: $(BUILD_DIR)
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-asynchronous-unwind-tables -Ifw/kernel -c fw/modules/sample_codec.c \
		-o $(BUILD_DIR)/sample_codec.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/sample_codec.o -o $(BUILD_DIR)/sample_codec.pmod
	$(PYTHON) tools/mk_test_fat32.py --pmod $(BUILD_DIR)/sample_codec.pmod -o $(BUILD_DIR)/test_usb.img
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib \
		-Ifw/boot -Ifw/drivers -Ifw/kernel -Wl,-T,fw/usb_app/usb_app.ld \
		$(USB_FW_SRCS) -o $(BUILD_DIR)/usb_app.elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/usb_app.elf $(BUILD_DIR)/usb_app.bin
	$(RV_SIZE) $(BUILD_DIR)/usb_app.elf
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -DSIM_M4_SELFTEST \
		-Ifw/boot -Ifw/drivers -Ifw/kernel -Wl,-T,fw/usb_app/usb_app.ld \
		$(USB_FW_SRCS) -o $(BUILD_DIR)/usb_app_sim.elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/usb_app_sim.elf $(BUILD_DIR)/usb_app_sim.bin
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/usb_app_sim.bin -o $(BUILD_DIR)/usb_app_sim.ptfw \
		--flash-hex $(BUILD_DIR)/flash_sim_m4.hex

test-m4-usb: fw-boot fw-usb
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m4.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_usb.cpp \
		--Mdir $(BUILD_DIR)/obj_m4_usb -o tb_soc_usb
	$(BUILD_DIR)/obj_m4_usb/tb_soc_usb

test-m5a-mac: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_eth_mac.vvp \
		$(NET_RTL_SRCS) sim/tb/tb_eth_mac.v
	$(VVP) $(BUILD_DIR)/tb_eth_mac.vvp

test-m5a-netboot: fw-boot
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_bad.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_eth.cpp \
		--Mdir $(BUILD_DIR)/obj_m5a_eth -o tb_soc_eth
	$(BUILD_DIR)/obj_m5a_eth/tb_soc_eth

LFS_DEFS    := -DLFS_CONFIG=vfs_lfs_config.h
LFS_SRCS    := fw/third_party/littlefs/lfs.c fw/third_party/littlefs/lfs_util.c

NET_FW_HOT_SRCS := \
	fw/net_app/net_app_start.S \
	fw/drivers/audio_dma.c \
	fw/kernel/pmod_loader.c \
	fw/codecs/codec_wav.c \
	fw/net/net_stack.c \
	fw/net/http_server.c \
	fw/net/stream_engine.c

NET_FW_COLD_SRCS := \
	fw/net_app/net_app.c \
	fw/drivers/idt_ics307.c \
	fw/drivers/wm8750.c \
	fw/drivers/spi_flash.c \
	fw/drivers/usb_isp1760.c \
	fw/drivers/usb_ulpi.c \
	fw/drivers/usb_msc.c \
	fw/drivers/fat32.c \
	fw/drivers/vfs.c \
	$(LFS_SRCS) \
	fw/drivers/usb_hid.c \
	fw/drivers/vga_console.c \
	fw/drivers/led_fx.c \
	fw/kernel/pmod_usb_mgr.c \
	fw/kernel/playlist.c \
	fw/net/clock_cron.c \
	fw/net/https_client.c \
	fw/net/ota_mgr.c

NET_FW_INC := -Ifw/boot -Ifw/drivers -Ifw/third_party/littlefs -Ifw/kernel -Ifw/codecs -Ifw/net -I$(BUILD_DIR)

define build_net_fw
	@mkdir -p $(2) && rm -f $(2)/*.o
	@for f in $(NET_FW_COLD_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib $(3) $(PT_FW_DEFS) $(LFS_DEFS) \
			$(NET_FW_INC) -c $$f -o $(2)/$$(basename $$f .c).o || exit 1; \
	done
	$(RV_GCC) $(RV_ARCH) -O2 -Wall -Werror -ffreestanding -nostdlib $(3) $(PT_FW_DEFS) $(LFS_DEFS) \
		$(NET_FW_INC) -Wl,-T,fw/net_app/net_app.ld \
		$(NET_FW_HOT_SRCS) $(2)/*.o -o $(BUILD_DIR)/$(1).elf
	$(RV_OBJCOPY) -O binary $(BUILD_DIR)/$(1).elf $(BUILD_DIR)/$(1).bin
endef

fw-net: $(BUILD_DIR)
	$(PYTHON) tools/mk_webui.py webui/index.html -o $(BUILD_DIR)/webui_assets.h
	$(call build_net_fw,net_app,$(BUILD_DIR)/net_objs,)
	$(RV_SIZE) $(BUILD_DIR)/net_app.elf
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/net_app.bin -o $(BUILD_DIR)/net_app.ptfw
	$(call build_net_fw,net_app_sim,$(BUILD_DIR)/net_sim_objs,-DSIM_M5B_SELFTEST)
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/net_app_sim.bin -o $(BUILD_DIR)/net_app_sim.ptfw \
		--flash-hex $(BUILD_DIR)/flash_sim_m5b.hex

fw-net-m15-sim: fw-boot fw-net
	$(call build_net_fw,net_app_m15_sim,$(BUILD_DIR)/net_m15_objs,-DSIM_M4_SELFTEST -DSIM_M5B_SELFTEST -DSIM_M15_USB)
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/net_app_m15_sim.bin -o $(BUILD_DIR)/net_app_m15_sim.ptfw \
		--flash-hex $(BUILD_DIR)/flash_sim_m15.hex

fw-net-m17-sim: fw-boot fw-net
	$(call build_net_fw,net_app_m17_sim,$(BUILD_DIR)/net_m17_objs,-DSIM_M4_SELFTEST -DSIM_M5B_SELFTEST -DSIM_M15_USB -DSIM_M17_FAST_BANNER)
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/net_app_m17_sim.bin -o $(BUILD_DIR)/net_app_m17_sim.ptfw \
		--flash-hex $(BUILD_DIR)/flash_sim_m17.hex

test-m15-verilator: fw-boot fw-modules fw-net-m15-sim
	$(PYTHON) tools/mk_test_fat32_m15.py -o $(BUILD_DIR)/test_usb_m15.img --build-dir $(BUILD_DIR)
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m15.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m15.cpp \
		--Mdir $(BUILD_DIR)/obj_m15 -o tb_soc_m15
	$(BUILD_DIR)/obj_m15/tb_soc_m15

test-m5b-unit: fw-usb
	gcc -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DNET_HOST_TEST -DPMOD_HOST_TEST -Ifw/net -Ifw/boot -Ifw/drivers -Ifw/kernel \
		tools/test_m5b_unit.c fw/net/net_stack.c fw/net/http_server.c \
		fw/modules/icecast_pmod.c fw/modules/slimproto_pmod.c fw/drivers/fat32.c fw/drivers/led_fx.c \
		-o $(BUILD_DIR)/test_m5b_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m5b_unit

test-m5b-net: fw-boot fw-usb fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_net.cpp \
		--Mdir $(BUILD_DIR)/obj_m5b_net -o tb_soc_net
	$(BUILD_DIR)/obj_m5b_net/tb_soc_net

OPUS_INC := -Ifw/third_party/opus -Ifw/third_party/opus/include \
	-Ifw/third_party/opus/celt -Ifw/third_party/opus/silk -Ifw/third_party/opus/silk/fixed
OPUS_DEFS := -DHAVE_CONFIG_H

OPUS_HOT_SRCS := \
	fw/third_party/opus/celt/bands.c \
	fw/third_party/opus/celt/celt.c \
	fw/third_party/opus/celt/cwrs.c \
	fw/third_party/opus/celt/entcode.c \
	fw/third_party/opus/celt/entdec.c \
	fw/third_party/opus/celt/kiss_fft.c \
	fw/third_party/opus/celt/laplace.c \
	fw/third_party/opus/celt/mathops.c \
	fw/third_party/opus/celt/mdct.c \
	fw/third_party/opus/celt/rate.c \
	fw/third_party/opus/celt/vq.c \
	fw/third_party/opus/silk/decode_core.c

OPUS_COLD_SRCS := \
	fw/third_party/opus/src/opus.c \
	fw/third_party/opus/src/opus_decoder.c \
	fw/third_party/opus/celt/celt_decoder.c \
	fw/third_party/opus/celt/celt_lpc.c \
	fw/third_party/opus/celt/pitch.c \
	fw/third_party/opus/celt/quant_bands.c \
	fw/third_party/opus/celt/modes.c \
	fw/third_party/opus/celt/entenc.c \
	fw/third_party/opus/silk/CNG.c \
	fw/third_party/opus/silk/PLC.c \
	fw/third_party/opus/silk/NLSF_decode.c \
	fw/third_party/opus/silk/NLSF_stabilize.c \
	fw/third_party/opus/silk/NLSF_unpack.c \
	fw/third_party/opus/silk/NLSF2A.c \
	fw/third_party/opus/silk/LPC_analysis_filter.c \
	fw/third_party/opus/silk/LPC_inv_pred_gain.c \
	fw/third_party/opus/silk/LPC_fit.c \
	fw/third_party/opus/silk/bwexpander.c \
	fw/third_party/opus/silk/bwexpander_32.c \
	fw/third_party/opus/silk/check_control_input.c \
	fw/third_party/opus/silk/code_signs.c \
	fw/third_party/opus/silk/dec_API.c \
	fw/third_party/opus/silk/decode_frame.c \
	fw/third_party/opus/silk/decode_indices.c \
	fw/third_party/opus/silk/decode_parameters.c \
	fw/third_party/opus/silk/decode_pitch.c \
	fw/third_party/opus/silk/decode_pulses.c \
	fw/third_party/opus/silk/decoder_set_fs.c \
	fw/third_party/opus/silk/gain_quant.c \
	fw/third_party/opus/silk/init_decoder.c \
	fw/third_party/opus/silk/log2lin.c \
	fw/third_party/opus/silk/lin2log.c \
	fw/third_party/opus/silk/pitch_est_tables.c \
	fw/third_party/opus/silk/resampler.c \
	fw/third_party/opus/silk/resampler_down2.c \
	fw/third_party/opus/silk/resampler_down2_3.c \
	fw/third_party/opus/silk/resampler_private_AR2.c \
	fw/third_party/opus/silk/resampler_private_IIR_FIR.c \
	fw/third_party/opus/silk/resampler_private_down_FIR.c \
	fw/third_party/opus/silk/resampler_private_up2_HQ.c \
	fw/third_party/opus/silk/resampler_rom.c \
	fw/third_party/opus/silk/shell_coder.c \
	fw/third_party/opus/silk/sigm_Q15.c \
	fw/third_party/opus/silk/sort.c \
	fw/third_party/opus/silk/stereo_MS_to_LR.c \
	fw/third_party/opus/silk/stereo_decode_pred.c \
	fw/third_party/opus/silk/sum_sqr_shift.c \
	fw/third_party/opus/silk/table_LSF_cos.c \
	fw/third_party/opus/silk/tables_LTP.c \
	fw/third_party/opus/silk/tables_NLSF_CB_NB_MB.c \
	fw/third_party/opus/silk/tables_NLSF_CB_WB.c \
	fw/third_party/opus/silk/tables_gain.c \
	fw/third_party/opus/silk/tables_other.c \
	fw/third_party/opus/silk/tables_pitch_lag.c \
	fw/third_party/opus/silk/tables_pulses_per_block.c

OPUS_LINK_HOT := \
	bands.o vq.o cwrs.o entdec.o entcode.o mathops.o mdct.o kiss_fft.o \
	celt.o celt_decoder.o rate.o quant_bands.o laplace.o opus_pmod.o opus_decoder.o opus.o
OPUS_ALL_OBJS := opus_pmod.o $(notdir $(OPUS_HOT_SRCS:.c=.o)) $(notdir $(OPUS_COLD_SRCS:.c=.o))
OPUS_LINK_OBJS := $(addprefix $(BUILD_DIR)/opus_objs/, $(OPUS_LINK_HOT) $(filter-out $(OPUS_LINK_HOT), $(OPUS_ALL_OBJS)))

VORBIS_INC := -Ifw/third_party/tremor
VORBIS_DEFS :=
VORBIS_HOT_SRCS := \
	fw/third_party/tremor/mdct.c \
	fw/third_party/tremor/codebook.c \
	fw/third_party/tremor/res012.c \
	fw/third_party/tremor/floor1.c \
	fw/third_party/tremor/dsp.c \
	fw/third_party/tremor/mapping0.c \
	fw/third_party/tremor/bitwise.c \
	fw/third_party/tremor/floor0.c \
	fw/third_party/tremor/floor_lookup.c
VORBIS_COLD_SRCS := \
	fw/third_party/tremor/info.c
VORBIS_OBJS := $(addprefix $(BUILD_DIR)/vorbis_objs/, $(notdir $(VORBIS_HOT_SRCS:.c=.o)) vorbis_pmod.o $(notdir $(VORBIS_COLD_SRCS:.c=.o)))

MBED_INC   := -Ifw/third_party/mbedtls_compat/cfg -Ifw/third_party/mbedtls_compat/libc \
	-Ifw/third_party/mbedtls/include -Ifw/third_party/mbedtls/library
MBED_DEFS  := -DMBEDTLS_CONFIG_FILE=\"panotune_mbedtls_config.h\" -DMBEDTLS_PSA_CRYPTO_CONFIG_FILE=\"panotune_psa_crypto_config.h\"

MBED_HOT_SRCS := \
	fw/third_party/mbedtls/library/bignum.c \
	fw/third_party/mbedtls/library/bignum_core.c \
	fw/third_party/mbedtls/library/bignum_mod.c \
	fw/third_party/mbedtls/library/bignum_mod_raw.c \
	fw/third_party/mbedtls/library/ecdh.c \
	fw/third_party/mbedtls/library/ecdsa.c \
	fw/third_party/mbedtls/library/ecp.c \
	fw/third_party/mbedtls/library/ecp_curves.c \
	fw/third_party/mbedtls/library/ecp_curves_new.c \
	fw/third_party/mbedtls/library/hkdf.c \
	fw/third_party/mbedtls/library/chachapoly.c \
	fw/third_party/mbedtls/library/poly1305.c \
	fw/third_party/mbedtls/library/sha256.c \
	fw/third_party/mbedtls/library/sha512.c \
	fw/third_party/mbedtls/library/ssl_msg.c \
	fw/third_party/mbedtls/library/psa_crypto_aead.c \
	fw/third_party/mbedtls/library/psa_crypto_ecp.c \
	fw/third_party/mbedtls/library/psa_crypto_driver_wrappers_no_static.c \
	fw/third_party/mbedtls/library/rsa.c

MBED_COLD_SRCS := \
	fw/third_party/mbedtls/library/asn1parse.c \
	fw/third_party/mbedtls/library/asn1write.c \
	fw/third_party/mbedtls/library/base64.c \
	fw/third_party/mbedtls/library/block_cipher.c \
	fw/third_party/mbedtls/library/cipher.c \
	fw/third_party/mbedtls/library/cipher_wrap.c \
	fw/third_party/mbedtls/library/constant_time.c \
	fw/third_party/mbedtls/library/md.c \
	fw/third_party/mbedtls/library/oid.c \
	fw/third_party/mbedtls/library/pem.c \
	fw/third_party/mbedtls/library/pk.c \
	fw/third_party/mbedtls/library/pk_ecc.c \
	fw/third_party/mbedtls/library/pk_wrap.c \
	fw/third_party/mbedtls/library/pkparse.c \
	fw/third_party/mbedtls/library/platform.c \
	fw/third_party/mbedtls/library/platform_util.c \
	fw/third_party/mbedtls/library/psa_crypto.c \
	fw/third_party/mbedtls/library/psa_crypto_cipher.c \
	fw/third_party/mbedtls/library/psa_crypto_client.c \
	fw/third_party/mbedtls/library/psa_crypto_hash.c \
	fw/third_party/mbedtls/library/psa_crypto_mac.c \
	fw/third_party/mbedtls/library/psa_crypto_rsa.c \
	fw/third_party/mbedtls/library/psa_crypto_slot_management.c \
	fw/third_party/mbedtls/library/psa_util.c \
	fw/third_party/mbedtls/library/rsa_alt_helpers.c \
	fw/third_party/mbedtls/library/ssl_ciphersuites.c \
	fw/third_party/mbedtls/library/ssl_client.c \
	fw/third_party/mbedtls/library/ssl_tls.c \
	fw/third_party/mbedtls/library/ssl_tls12_client.c \
	fw/third_party/mbedtls/library/ssl_tls13_client.c \
	fw/third_party/mbedtls/library/ssl_tls13_generic.c \
	fw/third_party/mbedtls/library/ssl_tls13_keys.c \
	fw/third_party/mbedtls/library/x509.c \
	fw/third_party/mbedtls/library/x509_crt.c

TLS_OBJS := $(addprefix $(BUILD_DIR)/tls_objs/, tls_pmod.o tls_hw_alt.o tls_compat.o \
	$(notdir $(MBED_HOT_SRCS:.c=.o)) $(notdir $(MBED_COLD_SRCS:.c=.o)))

fw-modules: $(BUILD_DIR)
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -Ifw/net -c fw/modules/icecast_pmod.c \
		-o $(BUILD_DIR)/icecast.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/icecast.o -o $(BUILD_DIR)/icecast.pmod
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -Ifw/net -c fw/modules/slimproto_pmod.c \
		-o $(BUILD_DIR)/slimproto.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/slimproto.o -o $(BUILD_DIR)/slimproto.pmod
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -c fw/modules/snapcast_pmod.c \
		-o $(BUILD_DIR)/snapcast.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/snapcast.o -o $(BUILD_DIR)/snapcast.pmod
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -c fw/modules/rtp_udp_pmod.c \
		-o $(BUILD_DIR)/rtp_udp.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/rtp_udp.o -o $(BUILD_DIR)/rtp_udp.pmod
	$(RV_GCC) $(RV_ARCH) -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -c fw/modules/mpd_pmod.c \
		-o $(BUILD_DIR)/mpd.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/mpd.o -o $(BUILD_DIR)/mpd.pmod
	$(RV_GCC) $(RV_ARCH) -O2 -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -Ifw/modules -c fw/modules/sendspin_pmod.c \
		-o $(BUILD_DIR)/sendspin.o
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/sendspin.o -o $(BUILD_DIR)/sendspin.pmod
	$(RV_GCC) $(RV_ARCH) -std=gnu11 -Os -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel \
		-Ifw/third_party/maxmod/include -Ifw/third_party/maxmod -Ifw/third_party/maxmod/mmutil \
		-c fw/modules/maxmod_pmod.c -o $(BUILD_DIR)/maxmod.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/maxmod.o)" || (echo "ERROR: Undefined symbols in maxmod.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/maxmod.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/maxmod.o -o $(BUILD_DIR)/maxmod.pmod
	$(RV_GCC) $(RV_ARCH) -O3 -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -Ifw/codecs \
		-c fw/modules/flac_pmod.c -o $(BUILD_DIR)/flac.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/flac.o)" || (echo "ERROR: Undefined symbols in flac.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/flac.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/flac.o -o $(BUILD_DIR)/flac.pmod
	$(RV_GCC) $(RV_ARCH) -O3 -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -Ifw/codecs \
		-c fw/modules/mp3_pmod.c -o $(BUILD_DIR)/mp3.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/mp3.o)" || (echo "ERROR: Undefined symbols in mp3.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/mp3.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/mp3.o -o $(BUILD_DIR)/mp3.pmod
	@mkdir -p $(BUILD_DIR)/opus_objs && rm -f $(BUILD_DIR)/opus_objs/*.o
	$(RV_GCC) $(RV_ARCH) -std=gnu11 -O2 -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel $(OPUS_INC) $(OPUS_DEFS) \
		-c fw/modules/opus_pmod.c -o $(BUILD_DIR)/opus_objs/opus_pmod.o
	@for f in $(OPUS_HOT_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -O2 -ffreestanding -nostdlib -fno-pic -mno-relax \
			-fno-jump-tables -fno-asynchronous-unwind-tables \
			-Ifw/third_party/opus/compat $(OPUS_INC) $(OPUS_DEFS) \
			-c $$f -o $(BUILD_DIR)/opus_objs/$$(basename $$f .c).o || exit 1; \
	done
	@for f in $(OPUS_COLD_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -Os -ffreestanding -nostdlib -fno-pic -mno-relax \
			-fno-jump-tables -fno-asynchronous-unwind-tables \
			-Ifw/third_party/opus/compat $(OPUS_INC) $(OPUS_DEFS) \
			-c $$f -o $(BUILD_DIR)/opus_objs/$$(basename $$f .c).o || exit 1; \
	done
	$(RV_PREFIX)ld -melf32lriscv -r $(OPUS_LINK_OBJS) -o $(BUILD_DIR)/opus_raw.o
	$(RV_PREFIX)objcopy --strip-unneeded --remove-section=.comment --remove-section=.riscv.attributes \
		$(BUILD_DIR)/opus_raw.o $(BUILD_DIR)/opus.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/opus.o)" || (echo "ERROR: Undefined symbols in opus.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/opus.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/opus.o -o $(BUILD_DIR)/opus.pmod
	@mkdir -p $(BUILD_DIR)/vorbis_objs
	$(RV_GCC) $(RV_ARCH) -std=gnu11 -O3 -Wall -Werror -ffreestanding -nostdlib -fno-pic -mno-relax \
		-fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel -Ifw/third_party/tremor/compat $(VORBIS_INC) $(VORBIS_DEFS) -c fw/modules/vorbis_pmod.c \
		-o $(BUILD_DIR)/vorbis_objs/vorbis_pmod.o
	@for f in $(VORBIS_HOT_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -O3 -ffreestanding -nostdlib -fno-pic -mno-relax \
			-fno-jump-tables -fno-asynchronous-unwind-tables \
			-Ifw/third_party/tremor/compat $(VORBIS_INC) $(VORBIS_DEFS) \
			-c $$f -o $(BUILD_DIR)/vorbis_objs/$$(basename $$f .c).o || exit 1; \
	done
	@for f in $(VORBIS_COLD_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -Os -ffreestanding -nostdlib -fno-pic -mno-relax \
			-fno-jump-tables -fno-asynchronous-unwind-tables \
			-Ifw/third_party/tremor/compat $(VORBIS_INC) $(VORBIS_DEFS) \
			-c $$f -o $(BUILD_DIR)/vorbis_objs/$$(basename $$f .c).o || exit 1; \
	done
	$(RV_PREFIX)ld -melf32lriscv -r $(VORBIS_OBJS) -o $(BUILD_DIR)/vorbis_raw.o
	$(RV_PREFIX)objcopy --strip-unneeded --remove-section=.comment --remove-section=.riscv.attributes \
		$(BUILD_DIR)/vorbis_raw.o $(BUILD_DIR)/vorbis.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/vorbis.o)" || (echo "ERROR: Undefined symbols in vorbis.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/vorbis.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/vorbis.o -o $(BUILD_DIR)/vorbis.pmod
	$(RV_GCC) $(RV_ARCH) -O2 -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel \
		-c fw/modules/jpeg_pmod.c -o $(BUILD_DIR)/jpeg.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/jpeg.o)" || (echo "ERROR: Undefined symbols in jpeg.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/jpeg.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/jpeg.o -o $(BUILD_DIR)/jpeg.pmod
	$(RV_GCC) $(RV_ARCH) -O2 -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel \
		-c fw/modules/png_pmod.c -o $(BUILD_DIR)/png.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/png.o)" || (echo "ERROR: Undefined symbols in png.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/png.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/png.o -o $(BUILD_DIR)/png.pmod
	@mkdir -p $(BUILD_DIR)/tls_objs && rm -f $(BUILD_DIR)/tls_objs/*.o
	$(RV_GCC) $(RV_ARCH) -std=gnu11 -O2 -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel $(MBED_INC) $(MBED_DEFS) \
		-c fw/modules/tls_pmod.c -o $(BUILD_DIR)/tls_objs/tls_pmod.o
	$(RV_GCC) $(RV_ARCH) -std=gnu11 -O2 -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel $(MBED_INC) $(MBED_DEFS) \
		-c fw/modules/tls_hw_alt.c -o $(BUILD_DIR)/tls_objs/tls_hw_alt.o
	$(RV_GCC) $(RV_ARCH) -std=gnu11 -Os -Wall -Werror -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
		-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables -Ifw/kernel $(MBED_INC) $(MBED_DEFS) \
		-c fw/modules/tls_compat.c -o $(BUILD_DIR)/tls_objs/tls_compat.o
	@for f in $(MBED_HOT_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -O2 -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
			-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables \
			$(MBED_INC) $(MBED_DEFS) -c $$f -o $(BUILD_DIR)/tls_objs/$$(basename $$f .c).o || exit 1; \
	done
	@for f in $(MBED_COLD_SRCS); do \
		$(RV_GCC) $(RV_ARCH) -Os -ffreestanding -nostdlib -fno-builtin -fno-tree-loop-distribute-patterns \
			-fno-pic -mno-relax -fno-jump-tables -fno-asynchronous-unwind-tables \
			$(MBED_INC) $(MBED_DEFS) -c $$f -o $(BUILD_DIR)/tls_objs/$$(basename $$f .c).o || exit 1; \
	done
	$(RV_PREFIX)ld -melf32lriscv -r $(TLS_OBJS) -o $(BUILD_DIR)/tls_raw.o
	$(RV_PREFIX)objcopy --strip-unneeded --remove-section=.comment --remove-section=.riscv.attributes \
		$(BUILD_DIR)/tls_raw.o $(BUILD_DIR)/tls.o
	@test -z "$$($(RV_PREFIX)nm -u $(BUILD_DIR)/tls.o | grep -vE '^\s*U (memcpy|memset|memmove|memcmp)$$')" || \
		(echo "ERROR: Undefined symbols in tls.o:" && $(RV_PREFIX)nm -u $(BUILD_DIR)/tls.o && exit 1)
	$(PYTHON) tools/pack_pmod.py $(BUILD_DIR)/tls.o -o $(BUILD_DIR)/tls.pmod

test-m6-unit: $(BUILD_DIR)
	gcc -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel \
		tools/test_m6_unit.c fw/modules/snapcast_pmod.c fw/modules/rtp_udp_pmod.c \
		-o $(BUILD_DIR)/test_m6_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m6_unit

test-m6-verilator: fw-boot fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m6.cpp \
		--Mdir $(BUILD_DIR)/obj_m6 -o tb_soc_m6
	$(BUILD_DIR)/obj_m6/tb_soc_m6

test-m10-unit: $(BUILD_DIR)
	gcc -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel \
		tools/test_m10_unit.c fw/modules/mpd_pmod.c \
		-o $(BUILD_DIR)/test_m10_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m10_unit

test-m9-unit: $(BUILD_DIR)
	gcc -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel -Ifw/modules \
		tools/test_m9_unit.c fw/modules/sendspin_pmod.c \
		-o $(BUILD_DIR)/test_m9_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m9_unit

test-img-unit: $(BUILD_DIR)
	gcc -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel \
		tools/test_img_unit.c fw/modules/jpeg_pmod.c fw/modules/png_pmod.c \
		-o $(BUILD_DIR)/test_img_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_img_unit

test-hid-unit: $(BUILD_DIR)
	gcc -O2 -Wall -Werror $(HOST_SAN_FLAGS) -Ifw/drivers \
		tools/test_hid_unit.c fw/drivers/usb_hid.c \
		-o $(BUILD_DIR)/test_hid_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_hid_unit

test-host-san: test-m3-codecs test-m5b-unit test-m6-unit test-m9-unit test-m10-unit test-m11-unit test-m12a-unit test-m12b-unit test-m12c-unit test-m13-unit test-m14-unit test-m15-unit test-m16-unit test-m17-unit test-m18-unit test-m19-unit test-g2-unit test-img-unit test-hid-unit

test-m14-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST $(LFS_DEFS) -Ifw/kernel -Ifw/drivers -Ifw/third_party/littlefs -Ifw/boot \
		tools/test_m14_unit.c fw/drivers/fat32.c fw/drivers/vfs.c $(LFS_SRCS) fw/kernel/playlist.c \
		-o $(BUILD_DIR)/test_m14_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m14_unit

test-m14-verilator: fw-boot fw-modules fw-net-m15-sim
	$(PYTHON) tools/mk_test_fat32_m14.py -o $(BUILD_DIR)/test_usb_m14.img
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m15.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m14.cpp \
		--Mdir $(BUILD_DIR)/obj_m14 -o tb_soc_m14
	$(BUILD_DIR)/obj_m14/tb_soc_m14

test-m15-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST $(LFS_DEFS) -Ifw/kernel -Ifw/drivers -Ifw/third_party/littlefs -Ifw/boot \
		tools/test_m15_unit.c fw/drivers/fat32.c fw/drivers/vfs.c $(LFS_SRCS) fw/kernel/pmod_loader.c fw/kernel/pmod_usb_mgr.c \
		-o $(BUILD_DIR)/test_m15_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m15_unit

test-m16-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST $(LFS_DEFS) -Ifw/kernel -Ifw/drivers -Ifw/third_party/littlefs -Ifw/boot \
		tools/test_m16_unit.c fw/drivers/fat32.c fw/drivers/vfs.c $(LFS_SRCS) fw/kernel/pmod_loader.c fw/kernel/pmod_usb_mgr.c fw/kernel/playlist.c \
		-o $(BUILD_DIR)/test_m16_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m16_unit

test-m16-verilator: fw-boot fw-modules fw-net-m15-sim
	$(PYTHON) tools/mk_test_fat32_m16.py -o $(BUILD_DIR)/test_usb_m16.img --build-dir $(BUILD_DIR)
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m15.hex\" \
		-GFLASH_BYTES=4194304 \
		-GFLASH_JEDEC_ID=12722198 \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m16.cpp \
		--Mdir $(BUILD_DIR)/obj_m16 -o tb_soc_m16
	$(BUILD_DIR)/obj_m16/tb_soc_m16

test-m17-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DCLOCK_HOST_TEST -DSPI_FLASH_HOST_MOCK -Ifw/boot -Ifw/drivers -Ifw/net -Ifw/third_party/littlefs \
		tools/test_m17_unit.c fw/net/clock_cron.c fw/drivers/spi_flash.c \
		-o $(BUILD_DIR)/test_m17_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m17_unit

test-m18-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST $(LFS_DEFS) -Ifw/kernel -Ifw/net -Ifw/drivers -Ifw/third_party/littlefs -Ifw/boot \
		-Ifw/third_party/mbedtls_compat/cfg -Ifw/third_party/mbedtls/include -Ifw/third_party/mbedtls/library $(MBED_DEFS) \
		tools/test_m18_unit.c fw/modules/tls_pmod.c fw/modules/tls_hw_alt.c fw/modules/tls_compat.c \
		$(MBED_HOT_SRCS) $(MBED_COLD_SRCS) fw/modules/icecast_pmod.c fw/drivers/fat32.c fw/drivers/vfs.c $(LFS_SRCS) fw/kernel/playlist.c \
		-lssl -lcrypto -o $(BUILD_DIR)/test_m18_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m18_unit

test-m17-verilator: fw-boot fw-modules fw-net-m17-sim
	$(PYTHON) tools/mk_test_fat32_m16.py -o $(BUILD_DIR)/test_usb_m17.img --build-dir $(BUILD_DIR)
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m17.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m17.cpp \
		--Mdir $(BUILD_DIR)/obj_m17 -o tb_soc_m17
	$(BUILD_DIR)/obj_m17/tb_soc_m17

test-m18-verilator: fw-boot fw-audio fw-modules fw-net-m15-sim
	$(PYTHON) tools/mk_test_fat32_m18.py -o $(BUILD_DIR)/test_usb_m18.img --build-dir $(BUILD_DIR)
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m15.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m18.cpp \
		-LDFLAGS "-lssl -lcrypto" \
		--Mdir $(BUILD_DIR)/obj_m18 -o tb_soc_m18
	$(BUILD_DIR)/obj_m18/tb_soc_m18

test-m19-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror -Wno-nonnull-compare $(HOST_SAN_FLAGS) -DCLOCK_HOST_TEST -DPMOD_HOST_TEST -DSPI_FLASH_HOST_MOCK $(LFS_DEFS) \
		-Ifw/boot -Ifw/drivers -Ifw/kernel -Ifw/net -Ifw/third_party/littlefs \
		tools/test_m19_unit.c fw/net/ota_mgr.c fw/net/clock_cron.c fw/drivers/spi_flash.c \
		fw/drivers/fat32.c fw/drivers/vfs.c $(LFS_SRCS) fw/kernel/pmod_loader.c fw/kernel/pmod_usb_mgr.c \
		-o $(BUILD_DIR)/test_m19_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m19_unit

test-m19-verilator: fw-boot fw-audio fw-modules fw-net-m15-sim
	$(PYTHON) tools/mk_test_fat32_m18.py -o $(BUILD_DIR)/test_usb_m19.img --build-dir $(BUILD_DIR)
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m15.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m19.cpp \
		-LDFLAGS "-lssl -lcrypto" \
		--Mdir $(BUILD_DIR)/obj_m19 -o tb_soc_m19
	$(BUILD_DIR)/obj_m19/tb_soc_m19

test-m13-unit: $(BUILD_DIR)
	$(PYTHON) tools/mk_test_vorbis.py -o $(BUILD_DIR)/test_vorbis_clips.h
	gcc -std=gnu11 -O2 $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel -Ifw/boot -I$(BUILD_DIR) \
		$(VORBIS_INC) $(VORBIS_DEFS) \
		tools/test_m13_unit.c fw/kernel/pmod_loader.c fw/modules/vorbis_pmod.c \
		$(VORBIS_HOT_SRCS) $(VORBIS_COLD_SRCS) \
		-lm -o $(BUILD_DIR)/test_m13_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m13_unit

test-m13-verilator: fw-boot fw-modules fw-net test-m13-unit
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m13.cpp \
		--Mdir $(BUILD_DIR)/obj_m13 -o tb_soc_m13
	$(BUILD_DIR)/obj_m13/tb_soc_m13

test-m12c-unit: $(BUILD_DIR)
	$(PYTHON) tools/mk_test_opus.py -o $(BUILD_DIR)/test_opus_clip.h
	gcc -std=gnu11 -O2 $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel -Ifw/boot -I$(BUILD_DIR) \
		$(OPUS_INC) $(OPUS_DEFS) \
		tools/test_m12c_unit.c fw/kernel/pmod_loader.c fw/modules/opus_pmod.c \
		$(OPUS_HOT_SRCS) $(OPUS_COLD_SRCS) \
		-lm -o $(BUILD_DIR)/test_m12c_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m12c_unit

test-m12c-verilator: fw-boot fw-modules fw-net test-m12c-unit
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m12c.cpp \
		--Mdir $(BUILD_DIR)/obj_m12c -o tb_soc_m12c
	$(BUILD_DIR)/obj_m12c/tb_soc_m12c

test-m12b-unit: fw-audio
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel -Ifw/boot -Ifw/codecs -I$(BUILD_DIR) \
		tools/test_m12b_unit.c fw/kernel/pmod_loader.c fw/modules/mp3_pmod.c \
		-o $(BUILD_DIR)/test_m12b_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m12b_unit

test-m12b-verilator: fw-boot fw-audio fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m12b.cpp \
		--Mdir $(BUILD_DIR)/obj_m12b -o tb_soc_m12b
	$(BUILD_DIR)/obj_m12b/tb_soc_m12b

test-m12a-unit: fw-audio
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel -Ifw/boot -Ifw/codecs -I$(BUILD_DIR) \
		tools/test_m12a_unit.c fw/kernel/pmod_loader.c fw/modules/flac_pmod.c \
		-o $(BUILD_DIR)/test_m12a_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m12a_unit

test-m12a-verilator: fw-boot fw-audio fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION -I$(BUILD_DIR) $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m12a.cpp \
		--Mdir $(BUILD_DIR)/obj_m12a -o tb_soc_m12a
	$(BUILD_DIR)/obj_m12a/tb_soc_m12a

test-m11-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror $(HOST_SAN_FLAGS) -DPMOD_HOST_TEST -Ifw/kernel -Ifw/boot \
		-Ifw/third_party/maxmod/include -Ifw/third_party/maxmod -Ifw/third_party/maxmod/mmutil \
		tools/test_m11_unit.c fw/kernel/pmod_loader.c fw/modules/maxmod_pmod.c \
		-lm -o $(BUILD_DIR)/test_m11_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_m11_unit

test-m11-verilator: fw-boot fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m11.cpp \
		--Mdir $(BUILD_DIR)/obj_m11 -o tb_soc_m11
	$(BUILD_DIR)/obj_m11/tb_soc_m11

test-m9-verilator: fw-boot fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m9.cpp \
		--Mdir $(BUILD_DIR)/obj_m9 -o tb_soc_m9
	$(BUILD_DIR)/obj_m9/tb_soc_m9

test-m10-verilator: fw-boot fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m10.cpp \
		--Mdir $(BUILD_DIR)/obj_m10 -o tb_soc_m10
	$(BUILD_DIR)/obj_m10/tb_soc_m10

test-m7-rtl: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_vga_text.vvp \
		$(VGA_RTL_SRCS) rtl/net/dp_bram_8x32.v sim/tb/tb_vga_text.v
	$(VVP) $(BUILD_DIR)/tb_vga_text.vvp

test-m18-rtl: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_crypto.vvp \
		$(CRYPTO_RTL_SRCS) sim/tb/tb_crypto.v
	$(VVP) $(BUILD_DIR)/tb_crypto.vvp

test-m7-verilator: fw-boot fw-modules fw-net
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_m5b.hex\" \
		sim/verilator/soc_sim_top.v $(SOC_RTL_SRCS) $(LPDDR_SRCS) \
		sim/models/lpddr_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_m7.cpp \
		--Mdir $(BUILD_DIR)/obj_m7 -o tb_soc_m7
	$(BUILD_DIR)/obj_m7/tb_soc_m7

soc-synth: fw-boot
	$(YOSYS) -q -l $(BUILD_DIR)/soc_synth.log -p "\
		verilog_defines -DHAZARD3_NO_ASSERTIONS -DHAZARD3_REGFILE_RAM_STYLE_DISTRIBUTED \
		  -DGW_VER_MAJOR=8'd$(PT_VER_MAJOR) -DGW_VER_MINOR=8'd$(PT_VER_MINOR) \
		  -DGW_VER_PATCH=8'd$(PT_VER_PATCH) -DGW_VER_FLAGS=8'd$(PT_GIT_DIRTY) \
		  -DGW_GIT_REV=32'h$(PT_GIT_REV); \
		read_verilog $(HAZARD3_INC) $(SOC_RTL_SRCS) $(LPDDR_SRCS) rtl/top/clock_reset_gen.v rtl/top/panotune_top.v; \
		synth_xilinx -family xc3se -ise -flatten -nowidelut -top panotune_top; \
		delete t:\$$scopeinfo; \
		stat; \
		setundef -zero t:RAMB16*; \
		write_edif -pvector ang $(BUILD_DIR)/panotune_top.edif"
	$(PYTHON) tools/fix_xilinx_edif.py $(BUILD_DIR)/panotune_top.edif
	@grep -E "Number of cells:|DCM_SP|RAMB16|MULT18X18" $(BUILD_DIR)/soc_synth.log || true

soc-bit: soc-synth
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	ngdbuild -p $(PART) -uc ../constraints/m7_vga_g1.ucf panotune_top.edif panotune_top.ngd && \
	map -p $(PART) -pr b -w -o panotune_top_map.ncd panotune_top.ngd panotune_top.pcf && \
	par -ol high -w panotune_top_map.ncd panotune_top.ncd panotune_top.pcf && \
	trce -v 3 -s 5 -n 3 -fastpaths panotune_top.ncd panotune_top.pcf -o panotune_top.twr && \
	bitgen -w -g Binary:Yes -g StartupClk:Cclk panotune_top.ncd panotune_top.bit panotune_top.pcf && \
	cp -f panotune_top.bin gateware.bin && \
	bitgen -w -g StartupClk:JtagClk panotune_top.ncd panotune_top_jtag.bit panotune_top.pcf
	@ls -lh $(BUILD_DIR)/panotune_top.bit $(BUILD_DIR)/gateware.bin $(BUILD_DIR)/panotune_top_jtag.bit
	@grep -E "Timing errors:|0 errors" $(BUILD_DIR)/panotune_top.twr | head -n 5 || true

gateware-bin: $(BUILD_DIR)/gateware.bin

$(BUILD_DIR)/gateware.bin: $(BUILD_DIR)/panotune_top.bit tools/bit2bin.py
	$(PYTHON) tools/bit2bin.py $(BUILD_DIR)/panotune_top.bit -o $(BUILD_DIR)/gateware.bin

test-flash-tools:
	$(PYTHON) tools/test_panoflash.py

release: soc-bit fw-net fw-modules
	$(PYTHON) tools/mk_release.py --version $(PT_VERSION) --git-rev $(PT_GIT_REV) \
		--dirty $(PT_GIT_DIRTY) --build-dir $(BUILD_DIR) --out-dir $(BUILD_DIR)/release

test-all: check-licenses rv32-check test-host-san test-flash-tools \
          test-m1-unit test-m2-lpddr test-m2-boot \
          test-m3-rtl test-m3-audio \
          test-m4-bridge test-m4-usb \
          test-m5a-mac test-m5a-netboot test-m5b-net \
          test-m6-verilator test-m7-rtl test-m7-verilator \
          test-m9-verilator test-m10-verilator test-m11-verilator \
          test-m12a-verilator test-m12b-verilator test-m12c-verilator \
          test-m13-verilator test-m14-verilator test-m15-verilator test-m16-verilator test-m17-verilator \
          test-m18-rtl test-m18-verilator test-m19-verilator \
          test-g2-ddr2 test-g2-eth test-g2-ulpi test-g2-dvi test-g2-verilator
	@echo "=== ALL PANOTUNE M0-M20 REGRESSION TESTS PASSED ==="

soc-prog:
	$(OPENFPGALOADER) -c $(CABLE) $(BUILD_DIR)/panotune_top_jtag.bit

# -----------------------------------------------------------------------------
# Panologic G2 (XC6SLX150-2-FGG484, 128 MB DDR2, GMII, ULPI USB, CH7301C DVI)
# -----------------------------------------------------------------------------
test-g2-ddr2: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_g2_ddr2.vvp \
		rtl/mem/ddr2_phy_s6.v rtl/mem/ddr2_ctrl.v sim/ddr2_model.v sim/tb_ddr2_ctrl.v
	$(VVP) $(BUILD_DIR)/tb_g2_ddr2.vvp

test-g2-eth: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_g2_eth.vvp \
		rtl/net/eth_crc32.v rtl/net/eth_crc32_8b.v rtl/net/eth_mdio.v \
		rtl/net/dp_bram_8x32.v rtl/net/eth_mac.v sim/tb_eth_gmii.v
	$(VVP) $(BUILD_DIR)/tb_g2_eth.vvp

test-g2-ulpi: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_g2_ulpi.vvp \
		rtl/usb/ulpi_usb_host.v sim/tb_ulpi_usb.v
	$(VVP) $(BUILD_DIR)/tb_g2_ulpi.vvp

test-g2-dvi: $(BUILD_DIR)
	$(IVERILOG) -g2012 -DSIMULATION -Wall -o $(BUILD_DIR)/tb_g2_dvi.vvp \
		rtl/vga/dvi_ch7301_tx.v sim/tb_dvi_ch7301.v
	$(VVP) $(BUILD_DIR)/tb_g2_dvi.vvp

test-g2-unit: $(BUILD_DIR)
	gcc -std=gnu11 -O2 -Wall -Werror -Wno-nonnull-compare $(HOST_SAN_FLAGS) \
		-DPANOTUNE_HOST_BOARD_HOOK -DCLOCK_HOST_TEST -DPMOD_HOST_TEST -DSPI_FLASH_HOST_MOCK $(LFS_DEFS) \
		-Ifw/boot -Ifw/drivers -Ifw/kernel -Ifw/net -Ifw/third_party/littlefs \
		tools/test_g2_unit.c fw/net/ota_mgr.c fw/net/clock_cron.c fw/drivers/spi_flash.c \
		fw/drivers/fat32.c fw/drivers/vfs.c $(LFS_SRCS) fw/kernel/pmod_loader.c fw/kernel/pmod_usb_mgr.c \
		-o $(BUILD_DIR)/test_g2_unit
	$(HOST_SAN_ENV) $(BUILD_DIR)/test_g2_unit

test-g2-verilator: fw-boot fw-net
	$(call build_net_fw,net_app_g2_sim,$(BUILD_DIR)/net_g2_sim_objs,-DSIM_M5B_SELFTEST -DSIM_M15_USB -DSIM_M4_SELFTEST)
	$(PYTHON) tools/pack_fw.py $(BUILD_DIR)/net_app_g2_sim.bin -o $(BUILD_DIR)/net_app_g2_sim.ptfw \
		--g2 --factory-mac ca:fe:02 --flash-hex $(BUILD_DIR)/flash_sim_g2.hex
	$(VERILATOR) --cc --exe --build -j 4 -Wall -Wno-fatal \
		-DSIMULATION $(HAZARD3_INC) \
		--top-module soc_g2_sim_top \
		-GFLASH_INIT_HEX=\"build/flash_sim_g2.hex\" \
		sim/verilator/soc_g2_sim_top.v $(SOC_RTL_SRCS) $(DDR2_SRCS) \
		sim/ddr2_model.v sim/models/m25p80_model.v \
		sim/verilator/tb_soc_g2.cpp \
		--Mdir $(BUILD_DIR)/obj_g2 -o tb_soc_g2
	$(BUILD_DIR)/obj_g2/tb_soc_g2

soc-g2-synth: fw-boot
	$(YOSYS) -q -l $(BUILD_DIR)/g2_synth.log -p "\
		verilog_defines -DTARGET_XC6S -DHAZARD3_NO_ASSERTIONS -DHAZARD3_REGFILE_RAM_STYLE_DISTRIBUTED \
		  -DGW_VER_MAJOR=8'd$(PT_VER_MAJOR) -DGW_VER_MINOR=8'd$(PT_VER_MINOR) \
		  -DGW_VER_PATCH=8'd$(PT_VER_PATCH) -DGW_VER_FLAGS=8'd$(PT_GIT_DIRTY) \
		  -DGW_GIT_REV=32'h$(PT_GIT_REV); \
		read_verilog $(HAZARD3_INC) $(SOC_RTL_SRCS) $(DDR2_SRCS) $(G2_RTL_SRCS); \
		synth_xilinx -family xc6s -ise -flatten -nowidelut -top panotune_g2_top; \
		delete t:\$$scopeinfo; \
		stat; \
		setundef -zero t:RAMB16* t:RAMB8*; \
		write_edif -pvector ang $(BUILD_DIR)/panotune_g2_top.edif"
	$(PYTHON) tools/fix_xilinx_edif.py $(BUILD_DIR)/panotune_g2_top.edif
	@grep -E "Number of cells:|RAMB|DSP48" $(BUILD_DIR)/g2_synth.log || true

soc-g2-ngd: soc-g2-synth
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	ngdbuild -p $(G2_PART) -uc ../constraints/pano_g2.ucf panotune_g2_top.edif panotune_g2_top.ngd

soc-g2-bit: soc-g2-ngd
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	map -p $(G2_PART) -pr b -ol high -xe n -mt 2 -w -o panotune_g2_top_map.ncd panotune_g2_top.ngd panotune_g2_top.pcf && \
	par -ol high -xe n -mt 4 -w panotune_g2_top_map.ncd panotune_g2_top.ncd panotune_g2_top.pcf && \
	trce -v 3 -s 2 -n 3 -fastpaths panotune_g2_top.ncd panotune_g2_top.pcf -o panotune_g2_top.twr && \
	bitgen -w -g Binary:Yes -g StartupClk:Cclk -g ConfigRate:26 -g Compress panotune_g2_top.ncd panotune_g2_top.bit panotune_g2_top.pcf && \
	$(PYTHON) ../tools/bit2bin.py panotune_g2_top.bit -o gateware_g2.bin && \
	bitgen -w -g StartupClk:JtagClk panotune_g2_top.ncd panotune_g2_top_jtag.bit panotune_g2_top.pcf
	@ls -lh $(BUILD_DIR)/panotune_g2_top.bit $(BUILD_DIR)/gateware_g2.bin $(BUILD_DIR)/panotune_g2_top_jtag.bit

soc-g2-prog:
	$(XC3SPROG) -c xpc $(BUILD_DIR)/panotune_g2_top_jtag.bit

soc-g2c-synth: fw-boot
	$(YOSYS) -q -l $(BUILD_DIR)/g2c_synth.log -p "\
		verilog_defines -DTARGET_XC6S -DSYS_ID_G2C -DHAZARD3_NO_ASSERTIONS -DHAZARD3_REGFILE_RAM_STYLE_DISTRIBUTED \
		  -DGW_VER_MAJOR=8'd$(PT_VER_MAJOR) -DGW_VER_MINOR=8'd$(PT_VER_MINOR) \
		  -DGW_VER_PATCH=8'd$(PT_VER_PATCH) -DGW_VER_FLAGS=8'd$(PT_GIT_DIRTY) \
		  -DGW_GIT_REV=32'h$(PT_GIT_REV); \
		read_verilog $(HAZARD3_INC) $(SOC_RTL_SRCS) $(DDR2_SRCS) $(G2_RTL_SRCS); \
		synth_xilinx -family xc6s -ise -flatten -nowidelut -top panotune_g2_top; \
		delete t:\$$scopeinfo; \
		stat; \
		setundef -zero t:RAMB16* t:RAMB8*; \
		write_edif -pvector ang $(BUILD_DIR)/panotune_g2c_top.edif"
	$(PYTHON) tools/fix_xilinx_edif.py $(BUILD_DIR)/panotune_g2c_top.edif
	@grep -E "Number of cells:|RAMB|DSP48" $(BUILD_DIR)/g2c_synth.log || true

soc-g2c-ngd: soc-g2c-synth
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	ngdbuild -p $(G2C_PART) -uc ../constraints/pano_g2.ucf panotune_g2c_top.edif panotune_g2c_top.ngd

soc-g2c-bit: soc-g2c-ngd
	set -e; source "$(ISE_SETTINGS)" >/dev/null 2>&1; \
	cd $(BUILD_DIR) && \
	map -p $(G2C_PART) -pr b -ol high -xe n -mt 2 -w -o panotune_g2c_top_map.ncd panotune_g2c_top.ngd panotune_g2c_top.pcf && \
	par -ol high -xe n -mt 4 -w panotune_g2c_top_map.ncd panotune_g2c_top.ncd panotune_g2c_top.pcf && \
	trce -v 3 -s 3 -n 3 -fastpaths panotune_g2c_top.ncd panotune_g2c_top.pcf -o panotune_g2c_top.twr && \
	bitgen -w -g Binary:Yes -g StartupClk:Cclk -g ConfigRate:26 -g Compress panotune_g2c_top.ncd panotune_g2c_top.bit panotune_g2c_top.pcf && \
	$(PYTHON) ../tools/bit2bin.py panotune_g2c_top.bit -o gateware_g2c.bin && \
	bitgen -w -g StartupClk:JtagClk panotune_g2c_top.ncd panotune_g2c_top_jtag.bit panotune_g2c_top.pcf
	@ls -lh $(BUILD_DIR)/panotune_g2c_top.bit $(BUILD_DIR)/gateware_g2c.bin $(BUILD_DIR)/panotune_g2c_top_jtag.bit

clean:
	rm -rf $(BUILD_DIR) obj_dir
