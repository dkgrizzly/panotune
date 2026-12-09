// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Unit Testbench for PanoTune Audio Subsystem (SPEC-007)

`timescale 1ns / 1ps

module tb_audio_subsys;

    reg clk_25 = 1'b0;
    always #20 clk_25 = ~clk_25; // 25.000 MHz

    reg mclk_12288 = 1'b0;
    always #40.690 mclk_12288 = ~mclk_12288; // 12.288 MHz

    reg rst_n = 1'b0;

    // AHB-Lite Master Driver Signals
    reg         ctrl_hsel   = 1'b0;
    reg         i2s_hsel    = 1'b0;
    reg  [1:0]  htrans      = 2'b00;
    reg         hwrite      = 1'b0;
    reg  [31:0] haddr       = 32'd0;
    reg  [31:0] hwdata      = 32'd0;
    wire [31:0] ctrl_hrdata, i2s_hrdata;
    wire        ctrl_hready, ctrl_hresp, i2s_hready, i2s_hresp;

    // IDT ICS307M Wires
    wire idt_sclk, idt_data, idt_strobe;

    // Open-drain I2C Bus
    wire audio_scl, audio_sda;
    pullup(audio_scl);
    pullup(audio_sda);

    // DMA Memory Bus <-> sim_ram
    wire        mem_req, mem_we, mem_burst, mem_rvalid, mem_ready;
    wire [24:2] mem_addr;
    wire [31:0] mem_wdata, mem_rdata;
    wire [3:0]  mem_wstrb;

    // I2S Wires
    wire aud_irq, audio_bclk, audio_daclrc, audio_dacdat;

    idt_i2c_ctrl u_idt_i2c (
        .clk           (clk_25),
        .rst_n         (rst_n),
        .hsel          (ctrl_hsel),
        .htrans        (htrans),
        .hwrite        (hwrite),
        .haddr         (haddr),
        .hwdata        (hwdata),
        .hready_in     (1'b1),
        .hrdata        (ctrl_hrdata),
        .hreadyout     (ctrl_hready),
        .hresp         (ctrl_hresp),
        .audio_mclk_in (mclk_12288),
        .idt_sclk      (idt_sclk),
        .idt_data      (idt_data),
        .idt_strobe    (idt_strobe),
        .audio_scl     (audio_scl),
        .audio_sda     (audio_sda)
    );

    audio_i2s_dma u_i2s_dma (
        .clk            (clk_25),
        .rst_n          (rst_n),
        .hsel           (i2s_hsel),
        .htrans         (htrans),
        .hwrite         (hwrite),
        .haddr          (haddr),
        .hwdata         (hwdata),
        .hready_in      (1'b1),
        .hrdata         (i2s_hrdata),
        .hreadyout      (i2s_hready),
        .hresp          (i2s_hresp),
        .aud_mem_req    (mem_req),
        .aud_mem_we     (mem_we),
        .aud_mem_burst  (mem_burst),
        .aud_mem_addr   (mem_addr),
        .aud_mem_wdata  (mem_wdata),
        .aud_mem_wstrb  (mem_wstrb),
        .aud_mem_rdata  (mem_rdata),
        .aud_mem_rvalid (mem_rvalid),
        .aud_mem_ready  (mem_ready),
        .aud_irq        (aud_irq),
        .audio_mclk     (mclk_12288),
        .audio_bclk     (audio_bclk),
        .audio_daclrc   (audio_daclrc),
        .audio_dacdat   (audio_dacdat),
        .audio_adclrc   (),
        .audio_adcdat   (1'b0)
    );

    sim_ram #(
        .ADDR_BITS (10),
        .LATENCY   (3)
    ) u_ram (
        .clk        (clk_25),
        .rst_n      (rst_n),
        .mem_req    (mem_req),
        .mem_we     (mem_we),
        .mem_burst  (mem_burst),
        .mem_addr   (mem_addr),
        .mem_wdata  (mem_wdata),
        .mem_wstrb  (mem_wstrb),
        .mem_rdata  (mem_rdata),
        .mem_rvalid (mem_rvalid),
        .mem_ready  (mem_ready)
    );

    // -------------------------------------------------------------------------
    // Behavioral IDT ICS307M Shift Receiver
    // -------------------------------------------------------------------------
    reg [23:0] idt_shift_cap = 24'd0;
    reg [23:0] idt_latched   = 24'd0;
    integer    idt_bit_cnt   = 0;
    integer    idt_strobes   = 0;

    always @(posedge idt_sclk) begin
        idt_shift_cap <= {idt_shift_cap[22:0], idt_data};
        idt_bit_cnt   <= idt_bit_cnt + 1;
    end
    always @(posedge idt_strobe) begin
        idt_latched <= idt_shift_cap;
        idt_strobes <= idt_strobes + 1;
    end

    // -------------------------------------------------------------------------
    // Behavioral WM8750BL I2C Slave (7-bit addr 0x1A -> write byte 0x34)
    // -------------------------------------------------------------------------
    reg        i2c_slv_active  = 1'b0;
    reg        i2c_slv_sda_low = 1'b0;
    reg [3:0]  i2c_slv_bit     = 4'd0;
    reg [2:0]  i2c_slv_byte_n  = 3'd0;
    reg [7:0]  i2c_slv_sh      = 8'd0;
    reg        i2c_slv_match   = 1'b0;
    reg [7:0]  i2c_slv_b0      = 8'd0;
    reg [7:0]  i2c_slv_b1      = 8'd0;
    reg [6:0]  wm_log_reg [0:15];
    reg [8:0]  wm_log_val [0:15];
    integer    wm_log_cnt      = 0;

    assign audio_sda = i2c_slv_sda_low ? 1'b0 : 1'bz;

    always @(negedge audio_sda) begin
        if (audio_scl === 1'b1) begin
            i2c_slv_active  <= 1'b1;
            i2c_slv_bit     <= 4'd0;
            i2c_slv_byte_n  <= 3'd0;
            i2c_slv_match   <= 1'b0;
            i2c_slv_sda_low <= 1'b0;
        end
    end

    always @(posedge audio_sda) begin
        if (audio_scl === 1'b1) begin
            i2c_slv_active  <= 1'b0;
            i2c_slv_sda_low <= 1'b0;
        end
    end

    always @(posedge audio_scl) begin
        if (i2c_slv_active) begin
            if (i2c_slv_bit < 4'd8)
                i2c_slv_sh <= {i2c_slv_sh[6:0], audio_sda};
            i2c_slv_bit <= i2c_slv_bit + 4'd1;
        end
    end

    always @(negedge audio_scl) begin
        if (i2c_slv_active) begin
            if (i2c_slv_bit == 4'd8) begin
                // Entering ACK bit 9 (all 8 data bits sampled on posedge)
                if (i2c_slv_byte_n == 3'd0) begin
                    i2c_slv_match   <= (i2c_slv_sh == 8'h34);
                    i2c_slv_sda_low <= (i2c_slv_sh == 8'h34);
                end else begin
                    i2c_slv_sda_low <= i2c_slv_match;
                    if (i2c_slv_byte_n == 3'd1)
                        i2c_slv_b0 <= i2c_slv_sh;
                    else if (i2c_slv_byte_n == 3'd2 && i2c_slv_match) begin
                        i2c_slv_b1              <= i2c_slv_sh;
                        wm_log_reg[wm_log_cnt]  <= i2c_slv_b0[7:1];
                        wm_log_val[wm_log_cnt]  <= {i2c_slv_b0[0], i2c_slv_sh};
                        wm_log_cnt              <= wm_log_cnt + 1;
                    end
                end
            end else if (i2c_slv_bit == 4'd9) begin
                i2c_slv_sda_low <= 1'b0;
                i2c_slv_bit     <= 4'd0;
                i2c_slv_byte_n  <= i2c_slv_byte_n + 3'd1;
            end
        end
    end

    // -------------------------------------------------------------------------
    // Behavioral Philips I2S Receiver (captures L24/R24 on rising audio_bclk)
    // -------------------------------------------------------------------------
    reg        i2s_prev_lrc = 1'b0;
    reg [5:0]  i2s_slot     = 6'd0;
    reg [23:0] i2s_sh_l     = 24'd0;
    reg [23:0] i2s_sh_r     = 24'd0;
    reg        i2s_started  = 1'b0;
    reg [23:0] cap_l [0:127];
    reg [23:0] cap_r [0:127];
    integer    cap_cnt      = 0;
    integer    bclk_per_l   = 0;
    integer    bclk_per_r   = 0;
    reg        enable_cap   = 1'b0;

    always @(posedge audio_bclk) begin
        if (!enable_cap) begin
            i2s_started <= 1'b0;
            i2s_slot    <= 6'd0;
            i2s_prev_lrc <= audio_daclrc;
            bclk_per_l  <= 0;
            bclk_per_r  <= 0;
        end else begin
            // Philips I2S: falling LRC marks bit 0 of frame
            if (i2s_prev_lrc == 1'b1 && audio_daclrc == 1'b0) begin
                if (i2s_started && cap_cnt < 128) begin
                    cap_l[cap_cnt] <= i2s_sh_l;
                    cap_r[cap_cnt] <= i2s_sh_r;
                    cap_cnt        <= cap_cnt + 1;
                    if (bclk_per_l != 32 || bclk_per_r != 32) begin
                        $display("FAIL: invalid I2S half-frame BCLK counts L=%0d R=%0d", bclk_per_l, bclk_per_r);
                        $fatal;
                    end
                end
                i2s_started <= 1'b1;
                i2s_slot    <= 6'd1;
                bclk_per_l  <= 1;
                bclk_per_r  <= 0;
            end else if (!i2s_started && audio_daclrc == 1'b0 && i2s_slot == 6'd0) begin
                // Very first frame begins with daclrc==0 at bit 0
                i2s_started <= 1'b1;
                i2s_slot    <= 6'd1;
                bclk_per_l  <= 1;
                bclk_per_r  <= 0;
            end else if (i2s_started) begin
                // Slot 1..24 = Left MSB..LSB (1-BCLK delay after LRC fall)
                if (i2s_slot >= 6'd1 && i2s_slot <= 6'd24)
                    i2s_sh_l <= {i2s_sh_l[22:0], audio_dacdat};
                // Slot 33..56 = Right MSB..LSB (1-BCLK delay after LRC rise)
                if (i2s_slot >= 6'd33 && i2s_slot <= 6'd56)
                    i2s_sh_r <= {i2s_sh_r[22:0], audio_dacdat};

                if (audio_daclrc == 1'b0)
                    bclk_per_l <= bclk_per_l + 1;
                else
                    bclk_per_r <= bclk_per_r + 1;
                i2s_slot <= i2s_slot + 6'd1;
            end
            i2s_prev_lrc <= audio_daclrc;
        end
    end

    // -------------------------------------------------------------------------
    // AHB Helper Tasks
    // -------------------------------------------------------------------------
    task ahb_write;
        input        use_i2s;
        input [31:0] addr;
        input [31:0] val;
        begin
            @(posedge clk_25);
            ctrl_hsel <= !use_i2s;
            i2s_hsel  <= use_i2s;
            htrans    <= 2'b10;
            hwrite    <= 1'b1;
            haddr     <= addr;
            @(posedge clk_25);
            ctrl_hsel <= 1'b0;
            i2s_hsel  <= 1'b0;
            htrans    <= 2'b00;
            hwrite    <= 1'b0;
            hwdata    <= val;
            @(posedge clk_25);
        end
    endtask

    task ahb_read;
        input         use_i2s;
        input  [31:0] addr;
        output [31:0] val;
        begin
            @(posedge clk_25);
            ctrl_hsel <= !use_i2s;
            i2s_hsel  <= use_i2s;
            htrans    <= 2'b10;
            hwrite    <= 1'b0;
            haddr     <= addr;
            @(posedge clk_25);
            ctrl_hsel <= 1'b0;
            i2s_hsel  <= 1'b0;
            htrans    <= 2'b00;
            @(posedge clk_25);
            val = use_i2s ? i2s_hrdata : ctrl_hrdata;
        end
    endtask

    task i2c_exec;
        input  [31:0] cmd;
        output [31:0] st;
        begin
            ahb_write(1'b0, 32'h1000_3014, cmd);
            st = 32'h100;
            while (st[8])
                ahb_read(1'b0, 32'h1000_3018, st);
        end
    endtask

    task wm_write;
        input [6:0] rega;
        input [8:0] val9;
        reg [31:0] st;
        begin
            i2c_exec(32'h100, st);
            i2c_exec(32'h334, st);
            if (st[9]) begin $display("FAIL: WM NACK addr"); $fatal; end
            i2c_exec(32'h300 | {24'd0, rega, val9[8]}, st);
            if (st[9]) begin $display("FAIL: WM NACK b0"); $fatal; end
            i2c_exec(32'h300 | {24'd0, val9[7:0]}, st);
            if (st[9]) begin $display("FAIL: WM NACK b1"); $fatal; end
            i2c_exec(32'h200, st);
        end
    endtask

    // -------------------------------------------------------------------------
    // Main Test Sequence
    // -------------------------------------------------------------------------
    reg [31:0] rdata;
    reg [31:0] bass_peak, treb_peak;
    integer k;
    integer dup_found;
    integer drop_found;
    reg [15:0] l16, r16;
    real pi_v, amp_l, amp_r;
    reg signed [15:0] bass_l_p, bass_r_p, treb_l_p, treb_r_p;

    initial begin
        rst_n = 1'b0;
        repeat (10) @(posedge clk_25);
        rst_n = 1'b1;
        repeat (5) @(posedge clk_25);

        // 1. IDT ICS307M Serialization & MCLK Counter Verification
        ahb_write(1'b0, 32'h1000_3000, 32'h0030_1C17);
        rdata = 32'd1;
        while (rdata[0]) ahb_read(1'b0, 32'h1000_3004, rdata);
        if (idt_latched !== 24'h301C17 || idt_strobes != 1) begin
            $display("FAIL: IDT word1 mismatch got=0x%06X strobes=%0d", idt_latched, idt_strobes);
            $fatal;
        end

        ahb_write(1'b0, 32'h1000_3000, 32'h0032_43CA);
        rdata = 32'd1;
        while (rdata[0]) ahb_read(1'b0, 32'h1000_3004, rdata);
        if (idt_latched !== 24'h3243CA || idt_strobes != 2) begin
            $display("FAIL: IDT word2 mismatch got=0x%06X strobes=%0d", idt_latched, idt_strobes);
            $fatal;
        end

        repeat (2200) @(posedge clk_25); // > 2 windows (2048 cycles)
        ahb_read(1'b0, 32'h1000_3004, rdata);
        if (rdata[31:16] < 16'd495 || rdata[31:16] > 16'd512) begin
            $display("FAIL: MCLK edge counter out of range: %0d", rdata[31:16]);
            $fatal;
        end

        // 2. WM8750BL Open-Drain I2C Verification (ACK & NACK)
        ahb_write(1'b0, 32'h1000_3010, 32'd4); // Fast I2C in sim (~1.25 MHz)
        wm_write(7'h0F, 9'h000); // R15 Reset
        wm_write(7'h19, 9'h0C0); // R25 PWR1
        wm_write(7'h07, 9'h00A); // R7 I2S 24-bit slave
        if (wm_log_cnt != 3 ||
            wm_log_reg[0] !== 7'h0F || wm_log_val[0] !== 9'h000 ||
            wm_log_reg[1] !== 7'h19 || wm_log_val[1] !== 9'h0C0 ||
            wm_log_reg[2] !== 7'h07 || wm_log_val[2] !== 9'h00A) begin
            $display("FAIL: WM8750 I2C slave mismatch cnt=%0d", wm_log_cnt);
            $fatal;
        end

        // Wrong I2C address should set ack_err=1
        i2c_exec(32'h100, rdata);
        i2c_exec(32'h336, rdata);
        if (rdata[9] !== 1'b1) begin
            $display("FAIL: Expected I2C NACK on 0x36");
            $fatal;
        end
        i2c_exec(32'h200, rdata);

        // 3. 16-bit Packed Stereo DMA + I2S + Peak VU + IRQs + Hardware Slip
        for (k = 0; k < 16; k = k + 1) begin
            l16 = 16'h0100 * (k + 1);
            r16 = 16'hFE00 - (16'h0100 * k); // Negative peaks up to |-0x0F00| or |-0x0200|
            if (k == 5) begin
                l16 = 16'h4321;
                r16 = -16'h5678; // 0xA988 -> abs = 0x5678
            end
            u_ram.mem[k] = {r16, l16};
        end

        cap_cnt    = 0;
        enable_cap = 1'b1;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020); // fifo_clr
        ahb_write(1'b1, 32'h1000_4008, 32'h0000_0000); // DMA_BASE = 0
        ahb_write(1'b1, 32'h1000_400C, 32'h0000_0040); // DMA_LEN = 64 B (16 frames)
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_00C3); // tx_en | dma_en | irq_half | irq_wrap

        while (cap_cnt < 18) @(posedge clk_25);

        for (k = 0; k < 16; k = k + 1) begin
            if (cap_l[k] !== {u_ram.mem[k][15:0], 8'd0} ||
                cap_r[k] !== {u_ram.mem[k][31:16], 8'd0}) begin
                $display("FAIL: 16b I2S frame %0d got L=%06X R=%06X exp L=%06X R=%06X",
                         k, cap_l[k], cap_r[k], {u_ram.mem[k][15:0], 8'd0}, {u_ram.mem[k][31:16], 8'd0});
                $fatal;
            end
        end
        if (cap_l[16] !== {u_ram.mem[0][15:0], 8'd0}) begin
            $display("FAIL: DMA ring wrap frame 16 mismatch");
            $fatal;
        end

        ahb_read(1'b1, 32'h1000_4014, rdata);
        if ((rdata & 32'h3) !== 32'h3 || !aud_irq) begin
            $display("FAIL: expected half+wrap IRQ flags, got 0x%08X aud_irq=%b", rdata, aud_irq);
            $fatal;
        end
        ahb_write(1'b1, 32'h1000_4014, 32'h7); // W1C

        ahb_read(1'b1, 32'h1000_4020, rdata); // AUD_PEAK_LR
        if (rdata !== 32'h5678_4321) begin
            $display("FAIL: AUD_PEAK_LR got=0x%08X exp=0x56784321", rdata);
            $fatal;
        end
        ahb_write(1'b1, 32'h1000_4020, 32'h1); // clear peaks

        // Reset DMA to a clean monotonic ramp in ring 64..128 and verify +1/+1 slip & -1 drop
        enable_cap = 1'b0;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020); // stop + fifo_clr
        repeat (16) @(posedge clk_25);
        for (k = 0; k < 64; k = k + 1)
            u_ram.mem[16 + k] = {16'(k + 16'h1001), 16'(k + 16'h0001)};

        cap_cnt      = 0;
        i2s_started  = 1'b0;
        i2s_slot     = 6'd0;
        i2s_prev_lrc = 1'b0;
        bclk_per_l   = 0;
        bclk_per_r   = 0;
        @(posedge clk_25);
        enable_cap = 1'b1;
        ahb_write(1'b1, 32'h1000_4008, 32'h0000_0040); // DMA_BASE = 64
        ahb_write(1'b1, 32'h1000_400C, 32'h0000_0100); // DMA_LEN = 256 B (64 frames)
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0003); // tx_en | dma_en

        while (cap_cnt < 4) @(posedge clk_25);
        ahb_write(1'b1, 32'h1000_4024, 32'h0000_0003); // +1 Duplicate slip
        rdata = 32'h1;
        while (rdata[0]) ahb_read(1'b1, 32'h1000_4024, rdata);
        while (cap_cnt < 10) @(posedge clk_25);
        ahb_write(1'b1, 32'h1000_4024, 32'h0000_0001); // -1 Drop slip
        rdata = 32'h1;
        while (rdata[0]) ahb_read(1'b1, 32'h1000_4024, rdata);
        while (cap_cnt < 20) @(posedge clk_25);

        dup_found = 0;
        drop_found = 0;
        for (k = 1; k < 20; k = k + 1) begin
            if (cap_l[k] === cap_l[k - 1] && cap_r[k] === cap_r[k - 1])
                dup_found = dup_found + 1;
            if ((cap_l[k][23:8] - cap_l[k - 1][23:8]) == 16'd2)
                drop_found = drop_found + 1;
        end
        ahb_read(1'b1, 32'h1000_4028, rdata);
        if (dup_found != 1 || drop_found != 1 || rdata !== 32'h0001_0001) begin
            $display("FAIL: micro-slip dup=%0d drop=%0d cnt=0x%08X", dup_found, drop_found, rdata);
            $fatal;
        end

        // 4. 24-bit Stereo @ 128fs (rate_2x=1) Verification
        enable_cap = 1'b0;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020);
        repeat (16) @(posedge clk_25);
        for (k = 0; k < 8; k = k + 1) begin
            u_ram.mem[128 + 2*k]     = 32'h0024_0000 + (k * 32'h0001_0101);
            u_ram.mem[128 + 2*k + 1] = 32'h00D5_0000 + (k * 32'h0000_1234);
        end
        cap_cnt      = 0;
        i2s_started  = 1'b0;
        i2s_slot     = 6'd0;
        i2s_prev_lrc = 1'b0;
        bclk_per_l   = 0;
        bclk_per_r   = 0;
        @(posedge clk_25);
        enable_cap = 1'b1;
        ahb_write(1'b1, 32'h1000_4008, 32'h0000_0200); // DMA_BASE = 512
        ahb_write(1'b1, 32'h1000_400C, 32'h0000_0040); // DMA_LEN = 64 B (8 24b frames)
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_000F); // tx_en | dma_en | fmt_24b | rate_2x

        while (cap_cnt < 9) @(posedge clk_25);
        for (k = 0; k < 8; k = k + 1) begin
            if (cap_l[k] !== u_ram.mem[128 + 2*k][23:0] ||
                cap_r[k] !== u_ram.mem[128 + 2*k + 1][23:0]) begin
                $display("FAIL: 24b I2S frame %0d mismatch", k);
                $fatal;
            end
        end

        // 5. Underrun behavior check (stop DMA, leave tx_en=1)
        enable_cap = 1'b0;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020);
        repeat (16) @(posedge clk_25);
        cap_cnt      = 0;
        i2s_started  = 1'b0;
        i2s_slot     = 6'd0;
        i2s_prev_lrc = 1'b0;
        bclk_per_l   = 0;
        bclk_per_r   = 0;
        enable_cap   = 1'b1;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0021); // tx_en only + fifo_clr
        while (cap_cnt < 3) @(posedge clk_25);
        ahb_read(1'b1, 32'h1000_401C, rdata);
        if (rdata < 32'd2 || cap_l[1] !== 24'd0 || cap_r[1] !== 24'd0) begin
            $display("FAIL: underrun check cnt=%0d L=%06X R=%06X", rdata, cap_l[1], cap_r[1]);
            $fatal;
        end
        ahb_read(1'b1, 32'h1000_4018, rdata);
        if (rdata < 32'd10) begin
            $display("FAIL: frames_played=%0d too low", rdata);
            $fatal;
        end

        // 6. Verify 1024 x 32-bit (4 KB) CDC BRAM FIFO depth & overflow drop
        enable_cap = 1'b0;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020); // stop + fifo_clr
        repeat (16) @(posedge clk_25);
        for (k = 0; k < 1024; k = k + 1)
            ahb_write(1'b1, 32'h1000_4034, {16'(16'h2000 + k[15:0]), 16'(16'h1000 + k[15:0])});
        ahb_read(1'b1, 32'h1000_4004, rdata); // AUD_STATUS
        if (rdata[10:0] !== 11'd1024 || rdata[11] !== 1'b0 || rdata[12] !== 1'b1) begin
            $display("FAIL: 1024-word FIFO full status mismatch: 0x%08X", rdata);
            $fatal;
        end
        ahb_write(1'b1, 32'h1000_4034, 32'hDEAD_BEEF); // Extra write must be safely dropped
        ahb_read(1'b1, 32'h1000_4004, rdata);
        if (rdata[10:0] !== 11'd1024 || rdata[12] !== 1'b1) begin
            $display("FAIL: 1024-word FIFO overflow status mismatch: 0x%08X", rdata);
            $fatal;
        end
        cap_cnt      = 0;
        i2s_started  = 1'b0;
        i2s_slot     = 6'd0;
        i2s_prev_lrc = 1'b0;
        bclk_per_l   = 0;
        bclk_per_r   = 0;
        @(posedge clk_25);
        enable_cap = 1'b1;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0001); // tx_en only (drain from 1024-word FIFO)
        while (cap_cnt < 5) @(posedge clk_25);
        for (k = 0; k < 4; k = k + 1) begin
            if (cap_l[k] !== {16'(16'h1000 + k[15:0]), 8'd0} ||
                cap_r[k] !== {16'(16'h2000 + k[15:0]), 8'd0}) begin
                $display("FAIL: 1024-word FIFO readout frame %0d L=%06X R=%06X", k, cap_l[k], cap_r[k]);
                $fatal;
            end
        end

        // 7. Hardware Bass/Treble VU DSP Frequency Separation (~150 Hz on L, ~8 kHz on R @ 48 kHz)
        enable_cap = 1'b0;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020); // stop + fifo_clr
        ahb_write(1'b1, 32'h1000_4020, 32'h1); // clear full-range peaks
        ahb_write(1'b1, 32'h1000_402C, 32'h1); // clear bass peaks
        ahb_write(1'b1, 32'h1000_4030, 32'h1); // clear treb peaks
        repeat (16) @(posedge clk_25);

        pi_v = 3.14159265358979323846;
        // 320 frames = 1 full cycle of 150 Hz @ 48 kHz; fits inside 1024-word FIFO!
        for (k = 0; k < 480; k = k + 1) begin
            amp_l = 16000.0 * $sin(2.0 * pi_v * 150.0 * k / 48000.0);
            amp_r = 16000.0 * $sin(2.0 * pi_v * 8000.0 * k / 48000.0);
            l16 = $rtoi(amp_l);
            r16 = $rtoi(amp_r);
            ahb_write(1'b1, 32'h1000_4034, {r16, l16});
        end
        // Discard transient on first ~80 frames by letting them run, then clear peaks and let steady state run
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0001); // tx_en
        repeat (521 * 120) @(posedge clk_25); // ~120 frames played (~2.5 ms)
        ahb_write(1'b1, 32'h1000_402C, 32'h1); // clear bass peaks after step transient
        ahb_write(1'b1, 32'h1000_4030, 32'h1); // clear treb peaks after step transient
        repeat (521 * 320) @(posedge clk_25); // ~320 more frames played (150 Hz full cycle)

        ahb_read(1'b1, 32'h1000_402C, bass_peak);
        ahb_read(1'b1, 32'h1000_4030, treb_peak);
        bass_l_p = bass_peak[15:0];
        bass_r_p = bass_peak[31:16];
        treb_l_p = treb_peak[15:0];
        treb_r_p = treb_peak[31:16];
        $display("VU DSP peaks @150Hz(L)/8kHz(R): Bass=(L:%0d, R:%0d) Treb=(L:%0d, R:%0d)",
                 bass_l_p, bass_r_p, treb_l_p, treb_r_p);
        if (bass_l_p < 16'd12000 || treb_l_p > 16'd2000 ||
            treb_r_p < 16'd12000 || bass_r_p > 16'd2000) begin
            $display("FAIL: Bass/Treble VU separation failed!");
            $fatal;
        end
        ahb_write(1'b1, 32'h1000_402C, 32'h1);
        ahb_write(1'b1, 32'h1000_4030, 32'h1);
        ahb_read(1'b1, 32'h1000_402C, rdata);
        if (rdata !== 32'd0) begin $display("FAIL: Bass peak W1C did not clear: 0x%08X", rdata); $fatal; end
        ahb_read(1'b1, 32'h1000_4030, rdata);
        if (rdata !== 32'd0) begin $display("FAIL: Treb peak W1C did not clear: 0x%08X", rdata); $fatal; end

        // 8. Hardware Equal-Power Mono Downmixer + Saturation + Pre-Mono Stereo VU Tap
        enable_cap = 1'b0;
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0020); // stop + fifo_clr
        ahb_write(1'b1, 32'h1000_4020, 32'h1);
        repeat (16) @(posedge clk_25);
        // Frame 0: L=+16000, R=0 -> 0.7071 * 16000 = +11313 -> {0x2C31, 0x00}..{0x2C31, 0x80}
        u_ram.mem[256] = {16'sd0,     16'sd16000};
        // Frame 1: L=+30000, R=+30000 -> saturates to 24'h7FFFFF
        u_ram.mem[257] = {16'sd30000, 16'sd30000};
        // Frame 2: L=-32768, R=-32768 -> saturates to 24'h800000
        u_ram.mem[258] = {16'h8000,   16'h8000};
        // Frame 3: L=+8000, R=-8000 -> exact cancellation to 0
        u_ram.mem[259] = {-16'sd8000, 16'sd8000};
        for (k = 4; k < 16; k = k + 1)
            u_ram.mem[256 + k] = 32'd0;

        cap_cnt      = 0;
        i2s_started  = 1'b0;
        i2s_slot     = 6'd0;
        i2s_prev_lrc = 1'b0;
        bclk_per_l   = 0;
        bclk_per_r   = 0;
        @(posedge clk_25);
        enable_cap = 1'b1;
        ahb_write(1'b1, 32'h1000_4008, 32'h0000_0400); // DMA_BASE = 1024 (word 256)
        ahb_write(1'b1, 32'h1000_400C, 32'h0000_0040); // DMA_LEN = 64 B (16 frames)
        ahb_write(1'b1, 32'h1000_4000, 32'h0000_0203); // tx_en | dma_en | mono_en

        while (cap_cnt < 5) @(posedge clk_25);
        if (cap_l[0] !== cap_r[0] || cap_l[0][23:8] < 16'd11310 || cap_l[0][23:8] > 16'd11316) begin
            $display("FAIL: Mono downmix 16000+0 got L=%06X R=%06X (L16=%0d)",
                     cap_l[0], cap_r[0], $signed(cap_l[0][23:8]));
            $fatal;
        end
        if (cap_l[1] !== 24'h7FFFFF || cap_r[1] !== 24'h7FFFFF) begin
            $display("FAIL: Mono downmix +sat got L=%06X R=%06X", cap_l[1], cap_r[1]);
            $fatal;
        end
        if (cap_l[2] !== 24'h800000 || cap_r[2] !== 24'h800000) begin
            $display("FAIL: Mono downmix -sat got L=%06X R=%06X", cap_l[2], cap_r[2]);
            $fatal;
        end
        if (cap_l[3] !== 24'd0 || cap_r[3] !== 24'd0) begin
            $display("FAIL: Mono downmix phase cancel got L=%06X R=%06X", cap_l[3], cap_r[3]);
            $fatal;
        end

        ahb_read(1'b1, 32'h1000_4020, rdata); // pre-mono VU peaks
        if (rdata[15:0] !== 16'd32768 || rdata[31:16] !== 16'd32768) begin
            $display("FAIL: Pre-mono stereo VU peak mismatch: 0x%08X", rdata);
            $fatal;
        end

        $display("PASS: tb_audio_subsys verified IDT ICS307M, MCLK counter, WM8750 I2C, 16/24b I2S DMA, 128fs/256fs, Peak VU, Bass/Treble DSP, Mono Downmix, +/-1 micro-slip, underrun, and 1024x32 FIFO.");
        $finish;
    end

    // Safety timeout (20 ms)
    initial begin
        #20000000;
        $display("FAIL: tb_audio_subsys timeout");
        $fatal;
    end

endmodule
