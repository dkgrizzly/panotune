// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Hardware Top-Level (Milestone 2: Hazard3 SoC + 32 MB Mobile LPDDR)

`timescale 1ns / 1ps

module panotune_top (
    input  wire        osc_clk,
    input  wire        button,
    output wire        led_red,
    output wire        led_green,
    output wire        led_blue,

    output wire        spi_cs_n,
    output wire        spi_clk,
    output wire        spi_mosi,
    input  wire        spi_miso,

    output wire        uart_txd,
    input  wire        uart_rxd,

    // Mobile LPDDR SDRAM (MT46H8M32LFB5-6, Bank 1.8V)
    output wire        lpddr_ck_p,
    output wire        lpddr_ck_n,
    output wire        lpddr_cke,
    output wire        lpddr_ras_n,
    output wire        lpddr_cas_n,
    output wire        lpddr_we_n,
    output wire [1:0]  lpddr_ba,
    output wire [11:0] lpddr_a,
    output wire [3:0]  lpddr_dm,
    inout  wire [31:0] lpddr_dq,
    inout  wire [3:0]  lpddr_dqs
);

    wire clk_100, clk_50, clk_25;
    wire dcm_locked, rst_n;
    wire soft_reset_req;

    reg soft_rst_n = 1'b1;
    always @(posedge clk_25) begin
        soft_rst_n <= ~soft_reset_req;
    end

    wire clk_100_in;
`ifdef SIMULATION
    assign clk_100_in = osc_clk;
`else
    IBUFG u_ibufg_osc (
        .I(osc_clk),
        .O(clk_100_in)
    );
`endif

    clock_reset_gen u_clk_rst (
        .clk_100_in (clk_100_in),
        .ext_rst_n  (1'b1),
        .clk_100    (clk_100),
        .clk_50     (clk_50),
        .clk_25     (clk_25),
        .dcm_locked (dcm_locked),
        .rst_n      (rst_n)
    );

    wire        mem_init_done;
    wire        mem_req, mem_we, mem_burst;
    wire [24:2] mem_addr;
    wire [31:0] mem_wdata, mem_rdata;
    wire [3:0]  mem_wstrb;
    wire        mem_rvalid, mem_ready;
    wire [2:0]  lpddr_rd_tap;

    wire soc_rst_n = rst_n && soft_rst_n;

    lpddr_ctrl #(
        .SIM_FAST_INIT (0)
    ) u_lpddr (
        .clk_25        (clk_25),
        .rst_n         (soc_rst_n),
        .clk_100       (clk_100),
        .clk_50        (clk_50),
        .rd_tap        (lpddr_rd_tap),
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

    panotune_soc #(
        .BOOT_INIT_HEX ("build/boot.hex"),
        .CLK_MHZ       (8'd25)
    ) u_soc (
        .clk            (clk_25),
        .rst_n          (soc_rst_n),
        .dcm_locked     (dcm_locked),
        .mem_init_done  (mem_init_done),
        .mem_req        (mem_req),
        .mem_we         (mem_we),
        .mem_burst      (mem_burst),
        .mem_addr       (mem_addr),
        .mem_wdata      (mem_wdata),
        .mem_wstrb      (mem_wstrb),
        .mem_rdata      (mem_rdata),
        .mem_rvalid     (mem_rvalid),
        .mem_ready      (mem_ready),
        .spi_cs_n       (spi_cs_n),
        .spi_clk        (spi_clk),
        .spi_mosi       (spi_mosi),
        .spi_miso       (spi_miso),
        .button         (button),
        .led_red        (led_red),
        .led_green      (led_green),
        .led_blue       (led_blue),
        .usb_rst_n      (),
        .uhub_rst_n     (),
        .eth_rst_n      (),
        .uart_txd       (uart_txd),
        .uart_rxd       (uart_rxd),
        .soft_reset_req (soft_reset_req),
        .lpddr_rd_tap   (lpddr_rd_tap)
    );

endmodule
