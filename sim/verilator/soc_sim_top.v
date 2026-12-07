// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Simulation Wrapper (panotune_soc + lpddr_ctrl + lpddr_model + m25p80_model)

`timescale 1ns / 1ps

module soc_sim_top #(
    parameter BOOT_INIT_HEX  = "build/boot.hex",
    parameter FLASH_INIT_HEX = "build/flash_sim.hex"
) (
    input  wire clk_25,
    input  wire clk_100,
    input  wire clk_50,
    input  wire rst_n,
    input  wire button,
    output wire led_red,
    output wire led_green,
    output wire led_blue,
    output wire uart_txd,

    // Virtual MII + MDIO interface
    input  wire       eth_mdio_drv_en,
    input  wire       eth_mdio_drv_val,
    output wire       eth_mdio_obs,
    output wire       eth_mdc,
    input  wire [3:0] eth_rxd,
    input  wire       eth_rxdv,
    input  wire       eth_rxc,
    input  wire       eth_rxer,
    output wire       eth_txer,
    input  wire       eth_txc,
    output wire       eth_txen,
    output wire [3:0] eth_txd,
    input  wire       eth_col,
    input  wire       eth_crs,
    input  wire       eth_int_n,
    input  wire       eth_link,
    output wire       eth_rst_n
);

    wire        mem_init_done;
    wire        mem_req, mem_we, mem_burst, mem_rvalid, mem_ready;
    wire [24:2] mem_addr;
    wire [31:0] mem_wdata, mem_rdata;
    wire [3:0]  mem_wstrb;

    wire spi_cs_n, spi_clk, spi_mosi, spi_miso;
    wire soft_reset_req;
    wire [2:0] lpddr_rd_tap;

    wire        lpddr_ck_p, lpddr_ck_n, lpddr_cke;
    wire        lpddr_ras_n, lpddr_cas_n, lpddr_we_n;
    wire [1:0]  lpddr_ba;
    wire [11:0] lpddr_a;
    wire [3:0]  lpddr_dm;
    wire [31:0] lpddr_dq;
    wire [3:0]  lpddr_dqs;

    wire eth_mdio_w = 1'b0;
    wire sim_mdio_o, sim_mdio_oe;
    wire sim_mdio_i = eth_mdio_drv_en ? eth_mdio_drv_val : 1'b1;
    assign eth_mdio_obs = sim_mdio_oe ? sim_mdio_o : sim_mdio_i;

    panotune_soc #(
        .BOOT_INIT_HEX (BOOT_INIT_HEX),
        .CLK_MHZ       (8'd25)
    ) u_soc (
        .clk            (clk_25),
        .rst_n          (rst_n),
        .dcm_locked     (1'b1),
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
        .eth_rst_n      (eth_rst_n),
        .uart_txd       (uart_txd),
        .uart_rxd       (1'b1),
        .soft_reset_req (soft_reset_req),
        .lpddr_rd_tap   (lpddr_rd_tap),
        .eth_mdio       (eth_mdio_w),
        .eth_mdc        (eth_mdc),
        .eth_rxd        (eth_rxd),
        .eth_rxdv       (eth_rxdv),
        .eth_rxc        (eth_rxc),
        .eth_rxer       (eth_rxer),
        .eth_txer       (eth_txer),
        .eth_txc        (eth_txc),
        .eth_txen       (eth_txen),
        .eth_txd        (eth_txd),
        .eth_col        (eth_col),
        .eth_crs        (eth_crs),
        .eth_int_n      (eth_int_n),
        .eth_link       (eth_link),
        .sim_mdio_i     (sim_mdio_i),
        .sim_mdio_o     (sim_mdio_o),
        .sim_mdio_oe    (sim_mdio_oe)
    );

    lpddr_ctrl #(
        .SIM_FAST_INIT (1)
    ) u_lpddr (
        .clk_25        (clk_25),
        .rst_n         (rst_n),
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

    m25p80_model #(
        .INIT_HEX (FLASH_INIT_HEX)
    ) u_flash (
        .spi_cs_n (spi_cs_n),
        .spi_clk  (spi_clk),
        .spi_mosi (spi_mosi),
        .spi_miso (spi_miso)
    );

endmodule
