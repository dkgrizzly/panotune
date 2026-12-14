// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 Dual-Bank Lockstep DDR2 Controller Icarus Testbench

`timescale 1ns / 1ps

module tb_ddr2_ctrl;

    reg clk_100 = 1'b0;
    reg clk_50  = 1'b0;
    reg rst_n   = 1'b0;

    always #5.0 clk_100 = ~clk_100;
    always @(posedge clk_100) clk_50 <= ~clk_50;

    reg        mem_req   = 1'b0;
    reg        mem_we    = 1'b0;
    reg        mem_burst = 1'b0;
    reg [26:2] mem_addr  = 25'd0;
    reg [31:0] mem_wdata = 32'd0;
    reg [3:0]  mem_wstrb = 4'b0000;
    wire [31:0] mem_rdata;
    wire       mem_rvalid;
    wire       mem_ready;
    wire       mem_init_done;

    wire        ddr2a_ck_p, ddr2a_ck_n, ddr2a_cke, ddr2a_odt;
    wire        ddr2a_ras_n, ddr2a_cas_n, ddr2a_we_n;
    wire [2:0]  ddr2a_ba;
    wire [12:0] ddr2a_a;
    wire [1:0]  ddr2a_dm;
    wire [15:0] ddr2a_dq;
    wire [1:0]  ddr2a_dqs_p, ddr2a_dqs_n;

    wire        ddr2b_ck_p, ddr2b_ck_n, ddr2b_cke, ddr2b_odt;
    wire        ddr2b_ras_n, ddr2b_cas_n, ddr2b_we_n;
    wire [2:0]  ddr2b_ba;
    wire [12:0] ddr2b_a;
    wire [1:0]  ddr2b_dm;
    wire [15:0] ddr2b_dq;
    wire [1:0]  ddr2b_dqs_p, ddr2b_dqs_n;

    ddr2_ctrl #(
        .SIM_FAST_INIT (1),
        .MEM_ADDR_W    (27)
    ) dut (
        .clk_50        (clk_50),
        .clk_100       (clk_100),
        .rst_n         (rst_n),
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
        .ddr2a_ck_p    (ddr2a_ck_p),  .ddr2a_ck_n  (ddr2a_ck_n),
        .ddr2a_cke     (ddr2a_cke),   .ddr2a_odt   (ddr2a_odt),
        .ddr2a_ras_n   (ddr2a_ras_n), .ddr2a_cas_n (ddr2a_cas_n),
        .ddr2a_we_n    (ddr2a_we_n),  .ddr2a_ba    (ddr2a_ba),
        .ddr2a_a       (ddr2a_a),     .ddr2a_dm    (ddr2a_dm),
        .ddr2a_dq      (ddr2a_dq),    .ddr2a_dqs_p (ddr2a_dqs_p), .ddr2a_dqs_n (ddr2a_dqs_n),
        .ddr2b_ck_p    (ddr2b_ck_p),  .ddr2b_ck_n  (ddr2b_ck_n),
        .ddr2b_cke     (ddr2b_cke),   .ddr2b_odt   (ddr2b_odt),
        .ddr2b_ras_n   (ddr2b_ras_n), .ddr2b_cas_n (ddr2b_cas_n),
        .ddr2b_we_n    (ddr2b_we_n),  .ddr2b_ba    (ddr2b_ba),
        .ddr2b_a       (ddr2b_a),     .ddr2b_dm    (ddr2b_dm),
        .ddr2b_dq      (ddr2b_dq),    .ddr2b_dqs_p (ddr2b_dqs_p), .ddr2b_dqs_n (ddr2b_dqs_n)
    );

    ddr2_model u_ddr2a (
        .ck_p(ddr2a_ck_p), .ck_n(ddr2a_ck_n), .cke(ddr2a_cke), .odt(ddr2a_odt),
        .ras_n(ddr2a_ras_n), .cas_n(ddr2a_cas_n), .we_n(ddr2a_we_n),
        .ba(ddr2a_ba), .a(ddr2a_a), .dm(ddr2a_dm),
        .dq(ddr2a_dq), .dqs_p(ddr2a_dqs_p), .dqs_n(ddr2a_dqs_n)
    );

    ddr2_model u_ddr2b (
        .ck_p(ddr2b_ck_p), .ck_n(ddr2b_ck_n), .cke(ddr2b_cke), .odt(ddr2b_odt),
        .ras_n(ddr2b_ras_n), .cas_n(ddr2b_cas_n), .we_n(ddr2b_we_n),
        .ba(ddr2b_ba), .a(ddr2b_a), .dm(ddr2b_dm),
        .dq(ddr2b_dq), .dqs_p(ddr2b_dqs_p), .dqs_n(ddr2b_dqs_n)
    );

    task do_write;
        input [26:2] addr;
        input [31:0] data;
        input [3:0]  strb;
        begin
            @(posedge clk_50);
            while (!mem_ready) @(posedge clk_50);
            mem_req   <= 1'b1;
            mem_we    <= 1'b1;
            mem_burst <= 1'b0;
            mem_addr  <= addr;
            mem_wdata <= data;
            mem_wstrb <= strb;
            @(posedge clk_50);
            mem_req   <= 1'b0;
            while (!mem_ready) @(posedge clk_50);
        end
    endtask

    task do_read;
        input  [26:2] addr;
        output [31:0] data;
        begin
            @(posedge clk_50);
            while (!mem_ready) @(posedge clk_50);
            mem_req   <= 1'b1;
            mem_we    <= 1'b0;
            mem_burst <= 1'b0;
            mem_addr  <= addr;
            @(posedge clk_50);
            mem_req   <= 1'b0;
            while (!mem_rvalid) @(posedge clk_50);
            data = mem_rdata;
        end
    endtask

    task do_burst_read;
        input  [26:2] addr;
        output [31:0] w0, w1, w2, w3;
        begin
            @(posedge clk_50);
            while (!mem_ready) @(posedge clk_50);
            mem_req   <= 1'b1;
            mem_we    <= 1'b0;
            mem_burst <= 1'b1;
            mem_addr  <= addr;
            @(posedge clk_50);
            mem_req   <= 1'b0;
            while (!mem_rvalid) @(posedge clk_50);
            w0 = mem_rdata;
            @(posedge clk_50); w1 = mem_rdata;
            @(posedge clk_50); w2 = mem_rdata;
            @(posedge clk_50); w3 = mem_rdata;
        end
    endtask

    reg [31:0] rd_v;
    reg [31:0] b0, b1, b2, b3;
    integer errs = 0;

    initial begin
        #100;
        rst_n = 1'b1;
        while (!mem_init_done) @(posedge clk_50);

        if (!u_ddr2a.init_mr || !u_ddr2a.init_emr1 || u_ddr2a.init_refs != 2'd2 ||
            !u_ddr2b.init_mr || !u_ddr2b.init_emr1 || u_ddr2b.init_refs != 2'd2) begin
            $display("FAIL: JEDEC DDR2 init incomplete");
            $fatal(1);
        end

        // Test lower 32 MB + upper 96 MB + byte strobes + 4-word bursts
        do_write(25'h000_0040, 32'hCAFE_BABE, 4'b1111);
        do_write(25'h000_0041, 32'hDEAD_BEEF, 4'b1111);
        do_write(25'h000_0042, 32'h1234_5678, 4'b1111);
        do_write(25'h000_0043, 32'h9ABC_DEF0, 4'b1111);
        do_write(25'h180_0100, 32'h55AA_33CC, 4'b1111); // Bank 3 (upper 96 MB @ 96MB+1KB)
        do_write(25'h180_0100, 32'h00FF_0011, 4'b0101); // Partial byte write: expect 55FF_3311

        do_read(25'h180_0100, rd_v);
        if (rd_v !== 32'h55FF_3311) begin
            $display("FAIL: upper bank byte-masked read got %08x expected 55ff3311", rd_v);
            errs = errs + 1;
        end

        do_burst_read(25'h000_0040, b0, b1, b2, b3);
        if (b0 !== 32'hCAFE_BABE || b1 !== 32'hDEAD_BEEF ||
            b2 !== 32'h1234_5678 || b3 !== 32'h9ABC_DEF0) begin
            $display("FAIL: burst read got %08x %08x %08x %08x", b0, b1, b2, b3);
            errs = errs + 1;
        end

        // Wait past refresh interval (>8 us) and re-verify
        #9000;
        do_read(25'h180_0100, rd_v);
        if (rd_v !== 32'h55FF_3311) begin
            $display("FAIL: post-refresh read got %08x", rd_v);
            errs = errs + 1;
        end

        if (errs == 0)
            $display("ALL G2 DUAL-BANK 128MB DDR2 CONTROLLER CHECKS PASSED");
        else
            $fatal(1);
        $finish;
    end

endmodule
