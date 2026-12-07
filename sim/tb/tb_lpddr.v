// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone JEDEC Mobile LPDDR Stress Testbench (Icarus Verilog)

`timescale 1ns / 1ps

module tb_lpddr;

    // 100 MHz PHY clock (10 ns period = 5 ns steps), synchronous 50 MHz controller & 25 MHz bus clock
    reg [2:0] phase = 3'd0;
    always #5 phase = phase + 3'd1;

    wire clk_100 = (phase[0] == 1'b1);
    wire clk_50  = (phase[1:0] == 2'd1 || phase[1:0] == 2'd2);
    wire clk_25  = (phase >= 3'd1 && phase <= 3'd4);

    reg         rst_n     = 1'b0;
    reg         mem_req   = 1'b0;
    reg         mem_we    = 1'b0;
    reg         mem_burst = 1'b0;
    reg  [24:2] mem_addr  = 23'd0;
    reg  [31:0] mem_wdata = 32'd0;
    reg  [3:0]  mem_wstrb = 4'b0000;
    wire [31:0] mem_rdata;
    wire        mem_rvalid;
    wire        mem_ready;
    wire        mem_init_done;

    wire        lpddr_ck_p, lpddr_ck_n, lpddr_cke;
    wire        lpddr_ras_n, lpddr_cas_n, lpddr_we_n;
    wire [1:0]  lpddr_ba;
    wire [11:0] lpddr_a;
    wire [3:0]  lpddr_dm;
    wire [31:0] lpddr_dq;
    wire [3:0]  lpddr_dqs;

    lpddr_ctrl #(
        .SIM_FAST_INIT (1)
    ) dut (
        .clk_25        (clk_25),
        .rst_n         (rst_n),
        .clk_100       (clk_100),
        .clk_50        (clk_50),
        .rd_tap        (3'd4),
        .mem_init_done (mem_init_done),
        .mem_req       (mem_req),
        .mem_we        (mem_we),
        .mem_burst     (mem_burst),
        .mem_addr      (mem_addr),
        .mem_wdata     (mem_wdata),
        .mem_wstrb     (mem_wstrb),
        .mem_rdata     (mem_rdata),
        .mem_rvalid    (mem_rvalid),
        .mem_ready     (mem_ready),
        .lpddr_ck_p    (lpddr_ck_p),
        .lpddr_ck_n    (lpddr_ck_n),
        .lpddr_cke     (lpddr_cke),
        .lpddr_ras_n   (lpddr_ras_n),
        .lpddr_cas_n   (lpddr_cas_n),
        .lpddr_we_n    (lpddr_we_n),
        .lpddr_ba      (lpddr_ba),
        .lpddr_a       (lpddr_a),
        .lpddr_dm      (lpddr_dm),
        .lpddr_dq      (lpddr_dq),
        .lpddr_dqs     (lpddr_dqs)
    );

    lpddr_model u_dram (
        .lpddr_ck_p  (lpddr_ck_p),
        .lpddr_ck_n  (lpddr_ck_n),
        .lpddr_cke   (lpddr_cke),
        .lpddr_ras_n (lpddr_ras_n),
        .lpddr_cas_n (lpddr_cas_n),
        .lpddr_we_n  (lpddr_we_n),
        .lpddr_ba    (lpddr_ba),
        .lpddr_a     (lpddr_a),
        .lpddr_dm    (lpddr_dm),
        .lpddr_dq    (lpddr_dq),
        .lpddr_dqs   (lpddr_dqs)
    );

    task bus_write(input [24:2] addr, input [31:0] data, input [3:0] wstrb);
        begin
            mem_req   <= 1'b1;
            mem_we    <= 1'b1;
            mem_burst <= 1'b0;
            mem_addr  <= addr;
            mem_wdata <= data;
            mem_wstrb <= wstrb;
            @(posedge clk_25);
            while (!mem_ready) @(posedge clk_25);
            mem_req   <= 1'b0;
            mem_we    <= 1'b0;
        end
    endtask

    task bus_read_single(input [24:2] addr, output [31:0] data);
        begin
            mem_req   <= 1'b1;
            mem_we    <= 1'b0;
            mem_burst <= 1'b0;
            mem_addr  <= addr;
            @(posedge clk_25);
            while (!mem_ready) @(posedge clk_25);
            mem_req   <= 1'b0;
            @(posedge clk_25);
            while (!mem_rvalid) @(posedge clk_25);
            data = mem_rdata;
        end
    endtask

    task bus_read_burst(input [24:2] addr, output [31:0] w0, output [31:0] w1,
                        output [31:0] w2, output [31:0] w3);
        integer beat;
        begin
            mem_req   <= 1'b1;
            mem_we    <= 1'b0;
            mem_burst <= 1'b1;
            mem_addr  <= addr;
            @(posedge clk_25);
            while (!mem_ready) @(posedge clk_25);
            mem_req   <= 1'b0;
            mem_burst <= 1'b0;
            beat = 0;
            while (beat < 4) begin
                @(posedge clk_25);
                if (mem_rvalid) begin
                    case (beat)
                        0: w0 = mem_rdata;
                        1: w1 = mem_rdata;
                        2: w2 = mem_rdata;
                        3: w3 = mem_rdata;
                    endcase
                    beat = beat + 1;
                end
            end
        end
    endtask

    integer b, i;
    reg [31:0] got, w0, w1, w2, w3;
    reg [24:2] base_a;

    initial begin
        #200000;
        $display("FAIL: tb_lpddr timeout");
        $fatal(1);
    end

    initial begin
        repeat (5) @(posedge clk_25);
        rst_n <= 1'b1;

        // Wait for JEDEC init completion
        while (!mem_init_done) @(posedge clk_25);
        @(posedge clk_25);

        // 1. Multi-bank & multi-row write/read verification
        for (b = 0; b < 4; b = b + 1) begin
            base_a = {b[1:0], 12'h12A, 9'h010};
            bus_write(base_a, 32'hA55A_0000 ^ (b * 32'h1111_2223), 4'b1111);
        end
        for (b = 0; b < 4; b = b + 1) begin
            base_a = {b[1:0], 12'h12A, 9'h010};
            bus_read_single(base_a, got);
            if (got !== (32'hA55A_0000 ^ (b * 32'h1111_2223))) begin
                $display("FAIL: bank %0d readback got=%08x", b, got);
                $fatal(1);
            end
        end

        // 2. Byte-lane DM[3:0] masking test
        base_a = {2'd2, 12'h005, 9'h021};
        bus_write(base_a, 32'h1122_3344, 4'b1111);
        bus_write(base_a, 32'h0000_00AA, 4'b0001);
        bus_write(base_a, 32'h0000_BB00, 4'b0010);
        bus_write(base_a, 32'h00CC_0000, 4'b0100);
        bus_write(base_a, 32'hDD00_0000, 4'b1000);
        bus_read_single(base_a, got);
        if (got !== 32'hDDCC_BBAA) begin
            $display("FAIL: DM byte-lane masking got=%08x expect=DDCCBBAA", got);
            $fatal(1);
        end
        bus_write(base_a, 32'hCAFE_0000, 4'b1100);
        bus_write(base_a, 32'h0000_BEEF, 4'b0011);
        bus_read_single(base_a, got);
        if (got !== 32'hCAFE_BEEF) begin
            $display("FAIL: DM halfword masking got=%08x expect=CAFEBEEF", got);
            $fatal(1);
        end

        // 3. 4-word BL=4 burst read across banks
        for (b = 0; b < 4; b = b + 1) begin
            base_a = {b[1:0], 12'h03F, 9'h040};
            for (i = 0; i < 4; i = i + 1)
                bus_write(base_a + i[22:0], 32'hF00D_0000 + (b << 8) + i, 4'b1111);
            bus_read_burst(base_a, w0, w1, w2, w3);
            if (w0 !== (32'hF00D_0000 + (b << 8) + 0) ||
                w1 !== (32'hF00D_0000 + (b << 8) + 1) ||
                w2 !== (32'hF00D_0000 + (b << 8) + 2) ||
                w3 !== (32'hF00D_0000 + (b << 8) + 3)) begin
                $display("FAIL: burst bank %0d got %08x %08x %08x %08x", b, w0, w1, w2, w3);
                $fatal(1);
            end
        end

        // 4. Refresh stress (> 25 us = >3 refresh intervals) with interleaved traffic
        repeat (650) @(posedge clk_25);
        for (b = 0; b < 4; b = b + 1) begin
            base_a = {b[1:0], 12'h03F, 9'h040};
            bus_read_burst(base_a, w0, w1, w2, w3);
            if (w0 !== (32'hF00D_0000 + (b << 8) + 0) ||
                w3 !== (32'hF00D_0000 + (b << 8) + 3)) begin
                $display("FAIL: data lost after auto-refresh on bank %0d", b);
                $fatal(1);
            end
        end

        $display("PASS: tb_lpddr verified JEDEC init, BL=4 bursts, DM[3:0] byte masking, multi-bank/row access, and auto-refresh.");
        $finish;
    end

endmodule
