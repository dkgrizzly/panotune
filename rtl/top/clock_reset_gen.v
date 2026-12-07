// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Clock & Reset Generator
// Converts 100 MHz osc_clk into 100 MHz PHY clock, 50 MHz controller clock, and 25 MHz SoC clock.

`timescale 1ns / 1ps

module clock_reset_gen (
    input  wire clk_100_in,
    input  wire ext_rst_n,
    output wire clk_100,
    output wire clk_50,
    output wire clk_25,
    output wire clk_24,
    output wire dcm_locked,
    output wire usb_dcm_locked,
    output reg  rst_n
);

`ifdef SIMULATION
    reg [1:0] sim_phase    = 2'd0;
    reg [3:0] sim_lock_cnt = 4'd0;
    reg       sim_c50      = 1'b0;
    reg       sim_clk_25   = 1'b0;
    reg       sim_clk_24   = 1'b0;

    always @(posedge clk_100_in) begin
        sim_phase <= sim_phase + 2'd1;
        sim_c50   <= ~sim_c50;
        if (sim_phase == 2'd3)
            sim_clk_25 <= ~sim_clk_25;
        if (sim_phase[0])
            sim_clk_24 <= ~sim_clk_24;
        if (!ext_rst_n)
            sim_lock_cnt <= 4'd0;
        else if (sim_lock_cnt != 4'hF)
            sim_lock_cnt <= sim_lock_cnt + 4'd1;
    end

    assign clk_100        = clk_100_in;
    assign clk_50         = sim_c50;
    assign clk_25         = sim_clk_25;
    assign clk_24         = sim_clk_24;
    assign dcm_locked     = (sim_lock_cnt == 4'hF);
    assign usb_dcm_locked = dcm_locked;
`else
    wire clk_100_raw;
    wire clk_50_raw;
    wire clk_25_raw;
    wire clk_24_raw;

    DCM_SP #(
        .CLKIN_DIVIDE_BY_2("TRUE"),
        .CLKIN_PERIOD(10.0),
        .CLK_FEEDBACK("1X"),
        .CLKDV_DIVIDE(2.0),
        .CLKOUT_PHASE_SHIFT("NONE"),
        .DESKEW_ADJUST("SYSTEM_SYNCHRONOUS"),
        .DLL_FREQUENCY_MODE("LOW"),
        .DUTY_CYCLE_CORRECTION("TRUE"),
        .PHASE_SHIFT(0),
        .STARTUP_WAIT("FALSE")
    ) u_dcm_sys (
        .CLKIN(clk_100_in),
        .CLKFB(clk_50),
        .RST(!ext_rst_n),
        .PSCLK(1'b0),
        .PSEN(1'b0),
        .PSINCDEC(1'b0),
        .DSSEN(1'b0),
        .CLK0(clk_50_raw),
        .CLK90(),
        .CLK180(),
        .CLK270(),
        .CLK2X(clk_100_raw),
        .CLK2X180(),
        .CLKDV(clk_25_raw),
        .CLKFX(),
        .CLKFX180(),
        .LOCKED(dcm_locked),
        .STATUS(),
        .PSDONE()
    );

    // 3 BUFGs fit easily within the Bottom DCM quadrant (4 BUFGMUX limit)
    // and let the LPDDR PHY clock every IOB from one unified clk_100 net.
    BUFG u_bufg_100 (.I(clk_100_raw), .O(clk_100));
    BUFG u_bufg_50  (.I(clk_50_raw),  .O(clk_50));
    BUFG u_bufg_25  (.I(clk_25_raw),  .O(clk_25));

    DCM_SP #(
        .CLKIN_DIVIDE_BY_2("FALSE"),
        .CLKIN_PERIOD(20.0),
        .CLK_FEEDBACK("NONE"),
        .CLKOUT_PHASE_SHIFT("NONE"),
        .DESKEW_ADJUST("SYSTEM_SYNCHRONOUS"),
        .DFS_FREQUENCY_MODE("LOW"),
        .DLL_FREQUENCY_MODE("LOW"),
        .DUTY_CYCLE_CORRECTION("TRUE"),
        .CLKFX_MULTIPLY(12),
        .CLKFX_DIVIDE(25),
        .STARTUP_WAIT("FALSE")
    ) u_dcm_usb (
        .CLKIN(clk_50),
        .CLKFB(1'b0),
        .RST(!dcm_locked),
        .PSCLK(1'b0),
        .PSEN(1'b0),
        .PSINCDEC(1'b0),
        .DSSEN(1'b0),
        .CLK0(),
        .CLK90(),
        .CLK180(),
        .CLK270(),
        .CLK2X(),
        .CLK2X180(),
        .CLKDV(),
        .CLKFX(clk_24_raw),
        .CLKFX180(),
        .LOCKED(usb_dcm_locked),
        .STATUS(),
        .PSDONE()
    );

    BUFG u_bufg_24 (.I(clk_24_raw), .O(clk_24));
`endif

    reg [5:0] por_cnt = 6'd0;
    initial rst_n = 1'b0;

    always @(posedge clk_25) begin
        if (!dcm_locked || !ext_rst_n) begin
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
