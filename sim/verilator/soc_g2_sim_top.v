// SPDX-License-Identifier: GPL-3.0-or-later
// Simulation Top-Level for PanoTune Panologic G2 Full-SoC (50 MHz + 128 MB DDR2 + GMII + ULPI + 16 MB M25P128)

`timescale 1ns / 1ps

module soc_g2_sim_top #(
    parameter FLASH_INIT_HEX = "build/flash_sim_g2.hex"
) (
    input  wire        clk_100,
    input  wire        clk_50,
    input  wire        rst_n,

    input  wire        button,
    output wire        led_red,
    output wire        led_green,
    output wire        led_blue,
    output wire        uart_txd,
    input  wire        uart_rxd,
    output wire        soft_reset_req,

    // Ethernet GMII (8-bit) + MII + MDIO
    output wire        eth_mdc,
    input  wire        eth_mdio_drv_en,
    input  wire        eth_mdio_drv_val,
    output wire        eth_mdio_obs,
    output wire        eth_rst_n,

    input  wire [7:0]  eth_rxd,
    input  wire        eth_rxdv,
    input  wire        eth_rxc,
    input  wire        eth_rxer,
    output wire        eth_txer,
    input  wire        eth_txc,
    output wire        eth_txen,
    output wire [7:0]  eth_txd,
    input  wire        eth_gtx_clk_in,
    output wire        eth_gtx_clk_out,
    input  wire        eth_col,
    input  wire        eth_crs,
    input  wire        eth_int_n,
    input  wire        eth_link,

    // USB3300 ULPI Host
    input  wire        ulpi_clk,
    input  wire        ulpi_dir,
    input  wire        ulpi_nxt,
    output wire        ulpi_stp,
    input  wire        ulpi_data_drv_en,
    input  wire [7:0]  ulpi_data_drv_val,
    output wire [7:0]  ulpi_data_obs,
    output wire        ulpi_rst_n,
    output wire        usb_rst_n,
    output wire        uhub_rst_n,

    // Audio
    input  wire        audio_mclk_in,
    output wire        mclk_sel_44k1,
    output wire        audio_bclk,
    output wire        audio_daclrc,
    output wire        audio_dacdat,
    output wire        audio_adclrc,
    input  wire        audio_adcdat,
    input  wire        audio_scl_drv_low,
    output wire        audio_scl_oe_n,
    input  wire        audio_sda_drv_low,
    output wire        audio_sda_oe_n,

    // VGA/DVI + CH7301C I2C
    output wire        vga_hsync,
    output wire        vga_vsync,
    output wire        vga_blank_n,
    output wire [7:0]  vga_r,
    output wire [7:0]  vga_g,
    output wire [7:0]  vga_b,
    input  wire        vga_scl_drv_low,
    output wire        vga_scl_oe_n,
    input  wire        vga_sda_drv_low,
    output wire        vga_sda_oe_n,
    input  wire        enc_scl_drv_low,
    output wire        enc_scl_oe_n,
    input  wire        enc_sda_drv_low,
    output wire        enc_sda_oe_n,
    output wire [31:0] dbg_pc,
    output wire [31:0] dbg_d_haddr,
    output wire [3:0]  dbg_bus_st
);

    assign dbg_pc      = u_soc.i_haddr;
    assign dbg_d_haddr = u_soc.d_haddr;
    assign dbg_bus_st  = {u_soc.d_hwrite, u_soc.d_hresp, u_soc.i_hresp, u_soc.d_hready};

    wire        mem_req, mem_we, mem_burst, mem_rvalid, mem_ready, mem_init_done;
    wire [26:2] mem_addr;
    wire [31:0] mem_wdata, mem_rdata;
    wire [3:0]  mem_wstrb;
    wire [2:0]  lpddr_rd_tap;

    wire spi_cs_n, spi_clk, spi_mosi, spi_miso;

    wire [3:0] eth_txd_lo, eth_txd_hi;
    assign eth_txd = {eth_txd_hi, eth_txd_lo};

    wire sim_mdio_o, sim_mdio_oe;
    wire sim_mdio_i = eth_mdio_drv_en ? eth_mdio_drv_val : (sim_mdio_oe ? sim_mdio_o : 1'b1);
    assign eth_mdio_obs = sim_mdio_oe ? sim_mdio_o : (eth_mdio_drv_en ? eth_mdio_drv_val : 1'b1);

    wire [7:0] sim_ulpi_data_o;
    wire       sim_ulpi_data_oe;
    wire [7:0] sim_ulpi_data_i = ulpi_data_drv_en ? ulpi_data_drv_val : (sim_ulpi_data_oe ? sim_ulpi_data_o : 8'h00);
    assign ulpi_data_obs = sim_ulpi_data_oe ? sim_ulpi_data_o : (ulpi_data_drv_en ? ulpi_data_drv_val : 8'h00);

    wire [15:0] sim_usb_d_o_unused;
    wire        sim_usb_d_oe_unused;
    wire        sim_uhub_scl_oe_n_unused, sim_uhub_sda_oe_n_unused;

    wire audio_scl_line = audio_scl_drv_low ? 1'b0 : audio_scl_oe_n;
    wire audio_sda_line = audio_sda_drv_low ? 1'b0 : audio_sda_oe_n;
    wire vga_scl_line   = vga_scl_drv_low   ? 1'b0 : vga_scl_oe_n;
    wire vga_sda_line   = vga_sda_drv_low   ? 1'b0 : vga_sda_oe_n;
    wire enc_scl_line   = enc_scl_drv_low   ? 1'b0 : enc_scl_oe_n;
    wire enc_sda_line   = enc_sda_drv_low   ? 1'b0 : enc_sda_oe_n;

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

    panotune_soc #(
        .BOOT_INIT_HEX     ("build/boot.hex"),
        .CLK_MHZ           (8'd50),
        .SYS_ID_VAL        (32'h5054_0002),
        .BTN_ACTIVE_LOW    (1),
        .LED_ACTIVE_LOW    (0),
        .SUPPORT_GMII      (1),
        .USB_MODE_ULPI     (1),
        .PIX_DIV           (2),
        .INTERNAL_MCLK_SEL (1),
        .MEM_ADDR_W        (27)
    ) u_soc (
        .clk             (clk_50),
        .rst_n           (rst_n),
        .dcm_locked      (1'b1),
        .usb_dcm_locked  (1'b1),
        .mem_init_done   (mem_init_done),

        .mem_req         (mem_req),
        .mem_we          (mem_we),
        .mem_burst       (mem_burst),
        .mem_addr        (mem_addr),
        .mem_wdata       (mem_wdata),
        .mem_wstrb       (mem_wstrb),
        .mem_rdata       (mem_rdata),
        .mem_rvalid      (mem_rvalid),
        .mem_ready       (mem_ready),

        .spi_cs_n        (spi_cs_n),
        .spi_clk         (spi_clk),
        .spi_mosi        (spi_mosi),
        .spi_miso        (spi_miso),

        .button          (button),
        .led_red         (led_red),
        .led_green       (led_green),
        .led_blue        (led_blue),
        .usb_rst_n       (usb_rst_n),
        .uhub_rst_n      (uhub_rst_n),
        .eth_rst_n       (eth_rst_n),

        .uart_txd        (uart_txd),
        .uart_rxd        (uart_rxd),

        .soft_reset_req  (soft_reset_req),
        .lpddr_rd_tap    (lpddr_rd_tap),

        .eth_mdc         (eth_mdc),
        .eth_rxd         (eth_rxd[3:0]),
        .eth_rxd_hi      (eth_rxd[7:4]),
        .eth_rxdv        (eth_rxdv),
        .eth_rxc         (eth_rxc),
        .eth_rxer        (eth_rxer),
        .eth_txer        (eth_txer),
        .eth_txc         (eth_txc),
        .eth_txen        (eth_txen),
        .eth_txd         (eth_txd_lo),
        .eth_txd_hi      (eth_txd_hi),
        .eth_gtx_clk_in  (eth_gtx_clk_in),
        .eth_gtx_clk_out (eth_gtx_clk_out),
        .eth_col         (eth_col),
        .eth_crs         (eth_crs),
        .eth_int_n       (eth_int_n),
        .eth_link        (eth_link),

        .usb_irq         (1'b1),
        .uhub_hs_ind     (1'b0),

        .ulpi_clk        (ulpi_clk),
        .ulpi_dir        (ulpi_dir),
        .ulpi_nxt        (ulpi_nxt),
        .ulpi_stp        (ulpi_stp),
        .ulpi_rst_n      (ulpi_rst_n),

        .audio_mclk_in   (audio_mclk_in),
        .mclk_sel_44k1   (mclk_sel_44k1),
        .audio_bclk      (audio_bclk),
        .audio_daclrc    (audio_daclrc),
        .audio_dacdat    (audio_dacdat),
        .audio_adclrc    (audio_adclrc),
        .audio_adcdat    (audio_adcdat),

        .vga_hsync       (vga_hsync),
        .vga_vsync       (vga_vsync),
        .vga_blank_n     (vga_blank_n),
        .vga_r           (vga_r),
        .vga_g           (vga_g),
        .vga_b           (vga_b),

        .sim_mdio_i         (sim_mdio_i),
        .sim_mdio_o         (sim_mdio_o),
        .sim_mdio_oe        (sim_mdio_oe),
        .sim_usb_d_i        (16'd0),
        .sim_usb_d_o        (sim_usb_d_o_unused),
        .sim_usb_d_oe       (sim_usb_d_oe_unused),
        .sim_ulpi_data_i    (sim_ulpi_data_i),
        .sim_ulpi_data_o    (sim_ulpi_data_o),
        .sim_ulpi_data_oe   (sim_ulpi_data_oe),
        .sim_uhub_scl_i     (1'b1),
        .sim_uhub_scl_oe_n  (sim_uhub_scl_oe_n_unused),
        .sim_uhub_sda_i     (1'b1),
        .sim_uhub_sda_oe_n  (sim_uhub_sda_oe_n_unused),
        .sim_audio_scl_i    (audio_scl_line),
        .sim_audio_scl_oe_n (audio_scl_oe_n),
        .sim_audio_sda_i    (audio_sda_line),
        .sim_audio_sda_oe_n (audio_sda_oe_n),
        .sim_vga_scl_i      (vga_scl_line),
        .sim_vga_scl_oe_n   (vga_scl_oe_n),
        .sim_vga_sda_i      (vga_sda_line),
        .sim_vga_sda_oe_n   (vga_sda_oe_n),
        .sim_enc_scl_i      (enc_scl_line),
        .sim_enc_scl_oe_n   (enc_scl_oe_n),
        .sim_enc_sda_i      (enc_sda_line),
        .sim_enc_sda_oe_n   (enc_sda_oe_n)
    );

    ddr2_ctrl #(
        .SIM_FAST_INIT (1),
        .MEM_ADDR_W    (27)
    ) u_ddr2 (
        .clk_50        (clk_50),
        .clk_100       (clk_100),
        .rst_n         (rst_n),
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

        .ddr2a_ck_p    (ddr2a_ck_p),
        .ddr2a_ck_n    (ddr2a_ck_n),
        .ddr2a_cke     (ddr2a_cke),
        .ddr2a_odt     (ddr2a_odt),
        .ddr2a_ras_n   (ddr2a_ras_n),
        .ddr2a_cas_n   (ddr2a_cas_n),
        .ddr2a_we_n    (ddr2a_we_n),
        .ddr2a_ba      (ddr2a_ba),
        .ddr2a_a       (ddr2a_a),
        .ddr2a_dm      (ddr2a_dm),
        .ddr2a_dq      (ddr2a_dq),
        .ddr2a_dqs_p   (ddr2a_dqs_p),
        .ddr2a_dqs_n   (ddr2a_dqs_n),

        .ddr2b_ck_p    (ddr2b_ck_p),
        .ddr2b_ck_n    (ddr2b_ck_n),
        .ddr2b_cke     (ddr2b_cke),
        .ddr2b_odt     (ddr2b_odt),
        .ddr2b_ras_n   (ddr2b_ras_n),
        .ddr2b_cas_n   (ddr2b_cas_n),
        .ddr2b_we_n    (ddr2b_we_n),
        .ddr2b_ba      (ddr2b_ba),
        .ddr2b_a       (ddr2b_a),
        .ddr2b_dm      (ddr2b_dm),
        .ddr2b_dq      (ddr2b_dq),
        .ddr2b_dqs_p   (ddr2b_dqs_p),
        .ddr2b_dqs_n   (ddr2b_dqs_n)
    );

    ddr2_model #(
        .ROW_BITS_SIM (13),
        .CHECK_TREFI  (0)
    ) u_dram_a (
        .ck_p  (ddr2a_ck_p),
        .ck_n  (ddr2a_ck_n),
        .cke   (ddr2a_cke),
        .odt   (ddr2a_odt),
        .ras_n (ddr2a_ras_n),
        .cas_n (ddr2a_cas_n),
        .we_n  (ddr2a_we_n),
        .ba    (ddr2a_ba),
        .a     (ddr2a_a),
        .dm    (ddr2a_dm),
        .dq    (ddr2a_dq),
        .dqs_p (ddr2a_dqs_p),
        .dqs_n (ddr2a_dqs_n)
    );

    ddr2_model #(
        .ROW_BITS_SIM (13),
        .CHECK_TREFI  (0)
    ) u_dram_b (
        .ck_p  (ddr2b_ck_p),
        .ck_n  (ddr2b_ck_n),
        .cke   (ddr2b_cke),
        .odt   (ddr2b_odt),
        .ras_n (ddr2b_ras_n),
        .cas_n (ddr2b_cas_n),
        .we_n  (ddr2b_we_n),
        .ba    (ddr2b_ba),
        .a     (ddr2b_a),
        .dm    (ddr2b_dm),
        .dq    (ddr2b_dq),
        .dqs_p (ddr2b_dqs_p),
        .dqs_n (ddr2b_dqs_n)
    );

    m25p80_model #(
        .INIT_HEX     (FLASH_INIT_HEX),
        .FLASH_BYTES  (16777216),
        .SECTOR_BYTES (262144),
        .JEDEC_ID     (24'h202018)
    ) u_flash (
        .spi_cs_n (spi_cs_n),
        .spi_clk  (spi_clk),
        .spi_mosi (spi_mosi),
        .spi_miso (spi_miso)
    );

endmodule
