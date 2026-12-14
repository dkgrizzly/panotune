// SPDX-License-Identifier: GPL-3.0-or-later
// Full-SoC Verilator Simulation Wrapper (panotune_soc + lpddr_ctrl + lpddr_model + m25p80_model)

`timescale 1ns / 1ps

module soc_sim_top #(
    parameter        BOOT_INIT_HEX  = "build/boot.hex",
    parameter        FLASH_INIT_HEX = "build/flash_sim.hex",
    parameter integer FLASH_BYTES   = 1048576,
    parameter [23:0] FLASH_JEDEC_ID = 24'h202014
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
    output wire       eth_rst_n,

    // Virtual ISP1761 + USB2513 interface
    output wire        usb_cs_n,
    output wire        usb_rd_n,
    output wire        usb_wr_n,
    input  wire        usb_irq,
    output wire [17:1] usb_a,
    output wire        usb_rst_n,
    output wire        uhub_rst_n,
    input  wire        uhub_hs_ind,
    input  wire        usb_d_drv_en,
    input  wire [15:0] usb_d_drv_val,
    output wire [15:0] usb_d_obs,
    input  wire        uhub_scl_drv_low,
    input  wire        uhub_sda_drv_low,
    output wire        uhub_scl_obs,
    output wire        uhub_sda_obs,

    // Virtual Audio Subsystem Interface
    input  wire        audio_mclk_in,
    output wire        idt_sclk,
    output wire        idt_data,
    output wire        idt_strobe,
    input  wire        audio_scl_drv_low,
    input  wire        audio_sda_drv_low,
    output wire        audio_scl_obs,
    output wire        audio_sda_obs,
    output wire        audio_bclk,
    output wire        audio_daclrc,
    output wire        audio_dacdat,

    // Virtual Text-Only VGA Out + DDC interface
    output wire        vga_hsync,
    output wire        vga_vsync,
    output wire        vga_blank_n,
    output wire [7:0]  vga_r,
    output wire [7:0]  vga_g,
    output wire [7:0]  vga_b,
    input  wire        vga_scl_drv_low,
    input  wire        vga_sda_drv_low,
    output wire        vga_scl_obs,
    output wire        vga_sda_obs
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

    wire [15:0] sim_usb_d_w   = 16'd0;
    wire        sim_uhub_scl_w = 1'b0;
    wire        sim_uhub_sda_w = 1'b0;
    wire        sim_audio_scl_w = 1'b0;
    wire        sim_audio_sda_w = 1'b0;
    wire        sim_vga_scl_w   = 1'b0;
    wire        sim_vga_sda_w   = 1'b0;

    wire [15:0] sim_usb_d_o;
    wire        sim_usb_d_oe;
    wire        sim_uhub_scl_oe_n;
    wire        sim_uhub_sda_oe_n;
    wire        sim_audio_scl_oe_n;
    wire        sim_audio_sda_oe_n;
    wire        sim_vga_scl_oe_n;
    wire        sim_vga_sda_oe_n;
    wire [15:0] sim_usb_d_i   = usb_d_drv_en ? usb_d_drv_val : 16'hFFFF;
    wire        sim_uhub_scl_i = (!sim_uhub_scl_oe_n || uhub_scl_drv_low) ? 1'b0 : 1'b1;
    wire        sim_uhub_sda_i = (!sim_uhub_sda_oe_n || uhub_sda_drv_low) ? 1'b0 : 1'b1;
    wire        sim_audio_scl_i = (!sim_audio_scl_oe_n || audio_scl_drv_low) ? 1'b0 : 1'b1;
    wire        sim_audio_sda_i = (!sim_audio_sda_oe_n || audio_sda_drv_low) ? 1'b0 : 1'b1;
    wire        sim_vga_scl_i   = (!sim_vga_scl_oe_n || vga_scl_drv_low) ? 1'b0 : 1'b1;
    wire        sim_vga_sda_i   = (!sim_vga_sda_oe_n || vga_sda_drv_low) ? 1'b0 : 1'b1;

    assign usb_d_obs    = sim_usb_d_oe ? sim_usb_d_o : sim_usb_d_i;
    assign uhub_scl_obs = sim_uhub_scl_i;
    assign uhub_sda_obs = sim_uhub_sda_i;
    assign audio_scl_obs = sim_audio_scl_i;
    assign audio_sda_obs = sim_audio_sda_i;
    assign vga_scl_obs   = sim_vga_scl_i;
    assign vga_sda_obs   = sim_vga_sda_i;

    wire [7:0] sim_ulpi_data_w = 8'd0;
    wire       sim_enc_scl_w   = 1'b0;
    wire       sim_enc_sda_w   = 1'b0;
    wire [7:0] sim_ulpi_data_o_unused;
    wire       sim_ulpi_data_oe_unused;
    wire       sim_enc_scl_oe_n_unused;
    wire       sim_enc_sda_oe_n_unused;
    wire [3:0] eth_txd_hi_unused;
    wire       eth_gtx_clk_out_unused;
    wire       ulpi_stp_unused, ulpi_rst_n_unused, mclk_sel_44k1_unused;

    panotune_soc #(
        .BOOT_INIT_HEX (BOOT_INIT_HEX),
        .CLK_MHZ       (8'd25)
    ) u_soc (
        .clk            (clk_25),
        .rst_n          (rst_n),
        .dcm_locked     (1'b1),
        .usb_dcm_locked (1'b1),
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
        .usb_rst_n      (usb_rst_n),
        .uhub_rst_n     (uhub_rst_n),
        .eth_rst_n      (eth_rst_n),
        .uart_txd       (uart_txd),
        .uart_rxd       (1'b1),
        .soft_reset_req (soft_reset_req),
        .lpddr_rd_tap   (lpddr_rd_tap),
        .eth_mdio        (eth_mdio_w),
        .eth_mdc         (eth_mdc),
        .eth_rxd         (eth_rxd),
        .eth_rxd_hi      (4'd0),
        .eth_rxdv        (eth_rxdv),
        .eth_rxc         (eth_rxc),
        .eth_rxer        (eth_rxer),
        .eth_txer        (eth_txer),
        .eth_txc         (eth_txc),
        .eth_txen        (eth_txen),
        .eth_txd         (eth_txd),
        .eth_txd_hi      (eth_txd_hi_unused),
        .eth_gtx_clk_in  (1'b0),
        .eth_gtx_clk_out (eth_gtx_clk_out_unused),
        .eth_col         (eth_col),
        .eth_crs         (eth_crs),
        .eth_int_n       (eth_int_n),
        .eth_link        (eth_link),
        .usb_cs_n        (usb_cs_n),
        .usb_rd_n        (usb_rd_n),
        .usb_wr_n        (usb_wr_n),
        .usb_irq         (usb_irq),
        .usb_a           (usb_a),
        .usb_d           (sim_usb_d_w),
        .uhub_hs_ind     (uhub_hs_ind),
        .uhub_scl        (sim_uhub_scl_w),
        .uhub_sda        (sim_uhub_sda_w),
        .ulpi_clk        (1'b0),
        .ulpi_dir        (1'b0),
        .ulpi_nxt        (1'b0),
        .ulpi_stp        (ulpi_stp_unused),
        .ulpi_data       (sim_ulpi_data_w),
        .ulpi_rst_n      (ulpi_rst_n_unused),
        .audio_mclk_in   (audio_mclk_in),
        .idt_sclk        (idt_sclk),
        .idt_data        (idt_data),
        .idt_strobe      (idt_strobe),
        .mclk_sel_44k1   (mclk_sel_44k1_unused),
        .audio_scl       (sim_audio_scl_w),
        .audio_sda       (sim_audio_sda_w),
        .audio_bclk      (audio_bclk),
        .audio_daclrc    (audio_daclrc),
        .audio_dacdat    (audio_dacdat),
        .audio_adclrc    (),
        .audio_adcdat    (1'b0),
        .vga_hsync       (vga_hsync),
        .vga_vsync       (vga_vsync),
        .vga_blank_n     (vga_blank_n),
        .vga_r           (vga_r),
        .vga_g           (vga_g),
        .vga_b           (vga_b),
        .vga_scl         (sim_vga_scl_w),
        .vga_sda         (sim_vga_sda_w),
        .enc_scl         (sim_enc_scl_w),
        .enc_sda         (sim_enc_sda_w),
        .sim_mdio_i      (sim_mdio_i),
        .sim_mdio_o      (sim_mdio_o),
        .sim_mdio_oe     (sim_mdio_oe),
        .sim_usb_d_i       (sim_usb_d_i),
        .sim_usb_d_o       (sim_usb_d_o),
        .sim_usb_d_oe      (sim_usb_d_oe),
        .sim_ulpi_data_i   (8'd0),
        .sim_ulpi_data_o   (sim_ulpi_data_o_unused),
        .sim_ulpi_data_oe  (sim_ulpi_data_oe_unused),
        .sim_uhub_scl_i    (sim_uhub_scl_i),
        .sim_uhub_scl_oe_n (sim_uhub_scl_oe_n),
        .sim_uhub_sda_i    (sim_uhub_sda_i),
        .sim_uhub_sda_oe_n (sim_uhub_sda_oe_n),
        .sim_audio_scl_i    (sim_audio_scl_i),
        .sim_audio_scl_oe_n (sim_audio_scl_oe_n),
        .sim_audio_sda_i    (sim_audio_sda_i),
        .sim_audio_sda_oe_n (sim_audio_sda_oe_n),
        .sim_vga_scl_i      (sim_vga_scl_i),
        .sim_vga_scl_oe_n   (sim_vga_scl_oe_n),
        .sim_vga_sda_i      (sim_vga_sda_i),
        .sim_vga_sda_oe_n   (sim_vga_sda_oe_n),
        .sim_enc_scl_i      (1'b1),
        .sim_enc_scl_oe_n   (sim_enc_scl_oe_n_unused),
        .sim_enc_sda_i      (1'b1),
        .sim_enc_sda_oe_n   (sim_enc_sda_oe_n_unused)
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

    lpddr_model #(
        .ROW_BITS_SIM (12)
    ) u_dram (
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
        .INIT_HEX    (FLASH_INIT_HEX),
        .FLASH_BYTES (FLASH_BYTES),
        .JEDEC_ID    (FLASH_JEDEC_ID)
    ) u_flash (
        .spi_cs_n (spi_cs_n),
        .spi_clk  (spi_clk),
        .spi_mosi (spi_mosi),
        .spi_miso (spi_miso)
    );

endmodule
