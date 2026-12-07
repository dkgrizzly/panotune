// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Simulation Wrapper (panotune_soc + sim_ram + m25p80_model)

`timescale 1ns / 1ps

module soc_sim_top #(
    parameter BOOT_INIT_HEX  = "build/boot.hex",
    parameter FLASH_INIT_HEX = "build/flash_sim.hex"
) (
    input  wire clk,
    input  wire rst_n,
    input  wire button,
    output wire led_red,
    output wire led_green,
    output wire led_blue,
    output wire uart_txd
);

    wire        mem_req, mem_we, mem_burst, mem_rvalid, mem_ready;
    wire [24:2] mem_addr;
    wire [31:0] mem_wdata, mem_rdata;
    wire [3:0]  mem_wstrb;

    wire spi_cs_n, spi_clk, spi_mosi, spi_miso;
    wire soft_reset_req;

    panotune_soc #(
        .BOOT_INIT_HEX (BOOT_INIT_HEX),
        .CLK_MHZ       (8'd25)
    ) u_soc (
        .clk            (clk),
        .rst_n          (rst_n),
        .dcm_locked     (1'b1),
        .mem_init_done  (1'b1),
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
        .uart_rxd       (1'b1),
        .soft_reset_req (soft_reset_req)
    );

    sim_ram #(
        .ADDR_BITS (16), // 256 KB
        .LATENCY   (4)
    ) u_ram (
        .clk        (clk),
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

    m25p80_model #(
        .INIT_HEX (FLASH_INIT_HEX)
    ) u_flash (
        .spi_cs_n (spi_cs_n),
        .spi_clk  (spi_clk),
        .spi_mosi (spi_mosi),
        .spi_miso (spi_miso)
    );

endmodule
