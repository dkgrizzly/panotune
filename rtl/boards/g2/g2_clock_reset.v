// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 Spartan-6 Clock & Reset Generator (osc_clk = 125 MHz on Y13)

`timescale 1ns / 1ps

module g2_clock_reset (
    input  wire osc_125_in,
    input  wire ext_rst_n,
    output wire clk_125,
    output wire clk_100,
    output wire clk_100_90,
    output wire clk_50,
    output wire clk_25,
    output wire clk_25_90,
    output wire clk_24,
    output wire pll_locked,
    output wire usb_pll_locked,
    output reg  rst_n
);

`ifdef SIMULATION
    reg [7:0]  sim_div     = 8'd0;
    reg [3:0]  sim_lock    = 4'd0;
    reg        r_clk100    = 1'b0;
    reg        r_clk100_90 = 1'b0;
    reg        r_clk50     = 1'b0;
    reg        r_clk25     = 1'b0;
    reg        r_clk25_90  = 1'b0;
    reg        r_clk24     = 1'b0;

    // Generate clean 125 / 100 / 50 / 25 / 24 MHz relationships for behavioral sim
    reg        clk400      = 1'b0;
    always #1.25 clk400 = ~clk400; // 400 MHz helper clock (2.5 ns period)

    reg [1:0] p100 = 2'd0;
    reg [2:0] p50  = 3'd0;
    reg [3:0] p25  = 4'd0;
    reg [3:0] p24  = 4'd0;

    always @(posedge clk400) begin
        p100 <= p100 + 2'd1;
        if (p100 == 2'd0 || p100 == 2'd2) r_clk100    <= ~r_clk100;
        if (p100 == 2'd1 || p100 == 2'd3) r_clk100_90 <= ~r_clk100_90;

        p50 <= p50 + 3'd1;
        if (p50 == 3'd0 || p50 == 3'd4)   r_clk50     <= ~r_clk50;

        p25 <= p25 + 4'd1;
        if (p25 == 4'd0 || p25 == 4'd8)   r_clk25     <= ~r_clk25;
        if (p25 == 4'd4 || p25 == 4'd12)  r_clk25_90  <= ~r_clk25_90;

        if (p24 == 4'd7) begin
            p24     <= 4'd0;
            r_clk24 <= ~r_clk24;
        end else begin
            p24 <= p24 + 4'd1;
        end
    end

    always @(posedge r_clk50) begin
        if (!ext_rst_n)
            sim_lock <= 4'd0;
        else if (sim_lock != 4'hF)
            sim_lock <= sim_lock + 4'd1;
    end

    assign clk_125        = osc_125_in;
    assign clk_100        = r_clk100;
    assign clk_100_90     = r_clk100_90;
    assign clk_50         = r_clk50;
    assign clk_25         = r_clk25;
    assign clk_25_90      = r_clk25_90;
    assign clk_24         = r_clk24;
    assign pll_locked     = (sim_lock == 4'hF);
    assign usb_pll_locked = pll_locked;
`else
    wire osc_ibuf;
    IBUFG u_ibufg_osc125 (.I(osc_125_in), .O(osc_ibuf));

    wire pll_fb, usb_fb;
    wire c100_raw, c100_90_raw, c50_raw, c25_raw, c25_90_raw, c125_raw, c24_raw;

    // VCO = 125 MHz * 8 = 1000 MHz
    PLL_BASE #(
        .BANDWIDTH          ("OPTIMIZED"),
        .CLK_FEEDBACK       ("CLKFBOUT"),
        .COMPENSATION       ("INTERNAL"),
        .DIVCLK_DIVIDE      (1),
        .CLKFBOUT_MULT      (8),
        .CLKIN_PERIOD       (8.000),
        .CLKOUT0_DIVIDE     (10),
        .CLKOUT0_PHASE      (0.000),
        .CLKOUT1_DIVIDE     (10),
        .CLKOUT1_PHASE      (90.000),
        .CLKOUT2_DIVIDE     (20),
        .CLKOUT2_PHASE      (0.000),
        .CLKOUT3_DIVIDE     (40),
        .CLKOUT3_PHASE      (0.000),
        .CLKOUT4_DIVIDE     (40),
        .CLKOUT4_PHASE      (90.000),
        .CLKOUT5_DIVIDE     (8),
        .CLKOUT5_PHASE      (0.000),
        .REF_JITTER         (0.010)
    ) u_pll_main (
        .CLKFBOUT (pll_fb),
        .CLKOUT0  (c100_raw),
        .CLKOUT1  (c100_90_raw),
        .CLKOUT2  (c50_raw),
        .CLKOUT3  (c25_raw),
        .CLKOUT4  (c25_90_raw),
        .CLKOUT5  (c125_raw),
        .LOCKED   (pll_locked),
        .RST      (!ext_rst_n),
        .CLKFBIN  (pll_fb),
        .CLKIN    (osc_ibuf)
    );

    BUFG u_bufg_125    (.I(c125_raw),    .O(clk_125));
    BUFG u_bufg_100    (.I(c100_raw),    .O(clk_100));
    BUFG u_bufg_100_90 (.I(c100_90_raw), .O(clk_100_90));
    BUFG u_bufg_50     (.I(c50_raw),     .O(clk_50));
    BUFG u_bufg_25     (.I(c25_raw),     .O(clk_25));
    BUFG u_bufg_25_90  (.I(c25_90_raw),  .O(clk_25_90));

    // VCO = (125 MHz / 5) * 24 = 600 MHz -> /25 = 24.000 MHz exact USB2514 hub clock
    PLL_BASE #(
        .BANDWIDTH          ("OPTIMIZED"),
        .CLK_FEEDBACK       ("CLKFBOUT"),
        .COMPENSATION       ("INTERNAL"),
        .DIVCLK_DIVIDE      (5),
        .CLKFBOUT_MULT      (24),
        .CLKIN_PERIOD       (8.000),
        .CLKOUT0_DIVIDE     (25),
        .CLKOUT0_PHASE      (0.000),
        .REF_JITTER         (0.010)
    ) u_pll_usb (
        .CLKFBOUT (usb_fb),
        .CLKOUT0  (c24_raw),
        .CLKOUT1  (),
        .CLKOUT2  (),
        .CLKOUT3  (),
        .CLKOUT4  (),
        .CLKOUT5  (),
        .LOCKED   (usb_pll_locked),
        .RST      (!ext_rst_n),
        .CLKFBIN  (usb_fb),
        .CLKIN    (osc_ibuf)
    );

    BUFG u_bufg_24 (.I(c24_raw), .O(clk_24));
`endif

    reg [5:0] por_cnt = 6'd0;
    initial rst_n = 1'b0;

    always @(posedge clk_50) begin
        if (!pll_locked || !ext_rst_n) begin
            por_cnt <= 6'd0;
            rst_n   <= 1'b0;
        end else if (por_cnt != 6'h3F) begin
            por_cnt <= por_cnt + 6'd1;
            rst_n   <= 1'b0;
        end else begin
            rst_n   <= 1'b1;
        end
    end

endmodule
