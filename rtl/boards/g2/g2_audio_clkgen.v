// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 On-Chip Spartan-6 Audio MCLK Synthesizer (WM8750BG 48 kHz / 44.1 kHz)
// 25 MHz * 29 / 59 = 12.288136 MHz (+11.0 ppm for 48/96 kHz family)
// 25 MHz * 14 / 31 = 11.290323 MHz (+64.0 ppm for 44.1/88.2 kHz family)

`timescale 1ns / 1ps

module g2_audio_clkgen (
    input  wire clk_25,
    input  wire rst_n,
    input  wire mclk_sel_44k1,
    output wire audio_mclk_bufg,
    output wire locked
);

`ifdef SIMULATION
    reg sim_clk_48   = 1'b0;
    reg sim_clk_44k1 = 1'b0;
    // Exact half-periods: 12.288 MHz -> 40.69 ns, 11.2896 MHz -> 44.29 ns
    always #40.69 sim_clk_48   = ~sim_clk_48;
    always #44.29 sim_clk_44k1 = ~sim_clk_44k1;

    assign audio_mclk_bufg = mclk_sel_44k1 ? sim_clk_44k1 : sim_clk_48;
    assign locked          = rst_n;
`else
    wire mclk_48_raw;
    wire mclk_44_raw;
    wire lock_48;
    wire lock_44;

    DCM_CLKGEN #(
        .CLKFXDV_DIVIDE (2),
        .CLKFX_DIVIDE   (59),
        .CLKFX_MD_MAX   (0.5),
        .CLKFX_MULTIPLY (29),
        .CLKIN_PERIOD   (40.000),
        .SPREAD_SPECTRUM("NONE"),
        .STARTUP_WAIT   ("FALSE")
    ) u_dcm_48k (
        .CLKIN     (clk_25),
        .FREEZEDCM (1'b0),
        .PROGCLK   (1'b0),
        .PROGDATA  (1'b0),
        .PROGEN    (1'b0),
        .RST       (!rst_n),
        .CLKFX     (mclk_48_raw),
        .CLKFX180  (),
        .CLKFXDV   (),
        .LOCKED    (lock_48),
        .PROGDONE  (),
        .STATUS    ()
    );

    DCM_CLKGEN #(
        .CLKFXDV_DIVIDE (2),
        .CLKFX_DIVIDE   (31),
        .CLKFX_MD_MAX   (0.5),
        .CLKFX_MULTIPLY (14),
        .CLKIN_PERIOD   (40.000),
        .SPREAD_SPECTRUM("NONE"),
        .STARTUP_WAIT   ("FALSE")
    ) u_dcm_44k1 (
        .CLKIN     (clk_25),
        .FREEZEDCM (1'b0),
        .PROGCLK   (1'b0),
        .PROGDATA  (1'b0),
        .PROGEN    (1'b0),
        .RST       (!rst_n),
        .CLKFX     (mclk_44_raw),
        .CLKFX180  (),
        .CLKFXDV   (),
        .LOCKED    (lock_44),
        .PROGDONE  (),
        .STATUS    ()
    );

    BUFGMUX #(
        .CLK_SEL_TYPE ("ASYNC")
    ) u_mclk_mux (
        .I0 (mclk_48_raw),
        .I1 (mclk_44_raw),
        .S  (mclk_sel_44k1),
        .O  (audio_mclk_bufg)
    );

    assign locked = lock_48 && lock_44;
`endif

endmodule
