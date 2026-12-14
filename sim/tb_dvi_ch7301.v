// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 Chrontel CH7301C DVI/Micro-HDMI DDR Pixel Reconstruction Testbench

`timescale 1ns / 1ps

module tb_dvi_ch7301;

    reg clk_4x  = 1'b0;
    reg [1:0] ph = 2'd0;
    reg pix_clk = 1'b0;
    reg pix_clk_90 = 1'b0;
    reg rst_n = 1'b0;

    always #5.0 clk_4x = ~clk_4x;
    always @(posedge clk_4x) begin
        ph <= ph + 2'd1;
        if (ph == 2'd0 || ph == 2'd2) pix_clk    <= ~pix_clk;
        if (ph == 2'd1 || ph == 2'd3) pix_clk_90 <= ~pix_clk_90;
    end

    reg        hs = 1'b1, vs = 1'b1, de = 1'b0;
    reg [7:0]  ri = 8'd0, gi = 8'd0, bi = 8'd0;

    wire d0_hs, d0_vs, d0_de, d0_cp, d0_cn, d0_rst;
    wire d1_hs, d1_vs, d1_de, d1_cp, d1_rst;
    wire [11:0] d0_d, d1_d;

    dvi_ch7301_tx dut (
        .pix_clk(pix_clk), .pix_clk_90(pix_clk_90), .rst_n(rst_n),
        .hsync_in(hs), .vsync_in(vs), .de_in(de), .r_in(ri), .g_in(gi), .b_in(bi),
        .dvi0_hsync(d0_hs), .dvi0_vsync(d0_vs), .dvi0_de(d0_de),
        .dvi0_clk_p(d0_cp), .dvi0_clk_n(d0_cn), .dvi0_data(d0_d), .dvi0_reset_n(d0_rst),
        .dvi1_hsync(d1_hs), .dvi1_vsync(d1_vs), .dvi1_de(d1_de),
        .dvi1_clk_p(d1_cp), .dvi1_data(d1_d), .dvi1_reset_n(d1_rst)
    );

    reg [11:0] d0_rise = 12'd0, d1_rise = 12'd0;
    always @(posedge d0_cp) d0_rise <= d0_d;
    always @(posedge d1_cp) d1_rise <= d1_d;

    reg [7:0] rec_r, rec_g, rec_b;

    initial begin
        #100;
        rst_n = 1'b1;
        @(posedge pix_clk);
        de <= 1'b1;
        ri <= 8'hA5;
        gi <= 8'h5A;
        bi <= 8'hC3;
        @(posedge pix_clk);
        @(posedge d0_cp);
        @(negedge d0_cp);
        #1;
        rec_b = d0_rise[7:0];
        rec_g = {d0_d[3:0], d0_rise[11:8]};
        rec_r = d0_d[11:4];
        if (!d0_de || !d1_de || rec_r !== 8'hA5 || rec_g !== 8'h5A || rec_b !== 8'hC3 || d1_rise !== d0_rise) begin
            $display("FAIL: CH7301C pixel mismatch got RGB=%02x,%02x,%02x de=%b/%b",
                     rec_r, rec_g, rec_b, d0_de, d1_de);
            $fatal(1);
        end
        $display("ALL G2 CH7301C DVI0+DVI1 DDR CHECKS PASSED RGB=%02x%02x%02x", rec_r, rec_g, rec_b);
        $finish;
    end

endmodule
