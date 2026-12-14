// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 Chrontel CH7301C 12-bit DDR DVI / Micro-HDMI Output Transmitter
// IDF=0: Rising clock (D0) carries {G[3:0], B[7:0]}; Falling clock (D1) carries {R[7:0], G[7:4]}.

`timescale 1ns / 1ps

module dvi_ch7301_tx (
    input  wire        pix_clk,     // 25.0 MHz 0 deg
    input  wire        pix_clk_90,  // 25.0 MHz 90 deg centered clock for CH7301C XCLK
    input  wire        rst_n,

    input  wire        hsync_in,
    input  wire        vsync_in,
    input  wire        de_in,
    input  wire [7:0]  r_in,
    input  wire [7:0]  g_in,
    input  wire [7:0]  b_in,

    // DVI Interface 0 (Primary DVI-I)
    output wire        dvi0_hsync,
    output wire        dvi0_vsync,
    output wire        dvi0_de,
    output wire        dvi0_clk_p,
    output wire        dvi0_clk_n,
    output wire [11:0] dvi0_data,
    output wire        dvi0_reset_n,

    // DVI Interface 1 (Secondary Micro-HDMI)
    output wire        dvi1_hsync,
    output wire        dvi1_vsync,
    output wire        dvi1_de,
    output wire        dvi1_clk_p,
    output wire [11:0] dvi1_data,
    output wire        dvi1_reset_n
);

    wire [11:0] ddr_d0 = de_in ? {g_in[3:0], b_in[7:0]} : 12'd0;
    wire [11:0] ddr_d1 = de_in ? {r_in[7:0], g_in[7:4]} : 12'd0;

    assign dvi0_reset_n = rst_n;
    assign dvi1_reset_n = rst_n;

`ifdef SIMULATION
    reg        hs_q = 1'b0, vs_q = 1'b0, de_q = 1'b0;
    reg [11:0] d0_q = 12'd0, d1_q = 12'd0;

    always @(posedge pix_clk) begin
        hs_q <= hsync_in;
        vs_q <= vsync_in;
        de_q <= de_in;
        d0_q <= ddr_d0;
        d1_q <= ddr_d1;
    end

    assign dvi0_hsync = hs_q;
    assign dvi0_vsync = vs_q;
    assign dvi0_de    = de_q;
    assign dvi1_hsync = hs_q;
    assign dvi1_vsync = vs_q;
    assign dvi1_de    = de_q;

    assign dvi0_clk_p = pix_clk_90;
    assign dvi0_clk_n = ~pix_clk_90;
    assign dvi1_clk_p = pix_clk_90;

    assign dvi0_data  = pix_clk ? d0_q : d1_q;
    assign dvi1_data  = pix_clk ? d0_q : d1_q;
`else
    (* IOB = "TRUE", keep = "true" *) reg d0_hs_q = 1'b0, d0_vs_q = 1'b0, d0_de_q = 1'b0;
    (* IOB = "TRUE", keep = "true" *) reg d1_hs_q = 1'b0, d1_vs_q = 1'b0, d1_de_q = 1'b0;

    always @(posedge pix_clk) begin
        d0_hs_q <= hsync_in; d0_vs_q <= vsync_in; d0_de_q <= de_in;
        d1_hs_q <= hsync_in; d1_vs_q <= vsync_in; d1_de_q <= de_in;
    end

    assign dvi0_hsync = d0_hs_q; assign dvi0_vsync = d0_vs_q; assign dvi0_de = d0_de_q;
    assign dvi1_hsync = d1_hs_q; assign dvi1_vsync = d1_vs_q; assign dvi1_de = d1_de_q;

    ODDR2 #(.DDR_ALIGNMENT("C0"), .INIT(1'b0), .SRTYPE("ASYNC")) u_dvi0_clkp (
        .Q(dvi0_clk_p), .C0(pix_clk_90), .C1(~pix_clk_90), .CE(1'b1), .D0(1'b1), .D1(1'b0), .R(1'b0), .S(1'b0)
    );
    ODDR2 #(.DDR_ALIGNMENT("C0"), .INIT(1'b1), .SRTYPE("ASYNC")) u_dvi0_clkn (
        .Q(dvi0_clk_n), .C0(pix_clk_90), .C1(~pix_clk_90), .CE(1'b1), .D0(1'b0), .D1(1'b1), .R(1'b0), .S(1'b0)
    );
    ODDR2 #(.DDR_ALIGNMENT("C0"), .INIT(1'b0), .SRTYPE("ASYNC")) u_dvi1_clkp (
        .Q(dvi1_clk_p), .C0(pix_clk_90), .C1(~pix_clk_90), .CE(1'b1), .D0(1'b1), .D1(1'b0), .R(1'b0), .S(1'b0)
    );

    genvar i;
    generate
        for (i = 0; i < 12; i = i + 1) begin : gen_dvi_ddr
            ODDR2 #(.DDR_ALIGNMENT("C0"), .INIT(1'b0), .SRTYPE("ASYNC")) u_dvi0_d (
                .Q(dvi0_data[i]), .C0(pix_clk), .C1(~pix_clk), .CE(1'b1),
                .D0(ddr_d0[i]), .D1(ddr_d1[i]), .R(1'b0), .S(1'b0)
            );
            ODDR2 #(.DDR_ALIGNMENT("C0"), .INIT(1'b0), .SRTYPE("ASYNC")) u_dvi1_d (
                .Q(dvi1_data[i]), .C0(pix_clk), .C1(~pix_clk), .CE(1'b1),
                .D0(ddr_d0[i]), .D1(ddr_d1[i]), .R(1'b0), .S(1'b0)
            );
        end
    endgenerate
`endif

endmodule
