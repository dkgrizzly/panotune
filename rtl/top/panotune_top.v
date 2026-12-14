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
    inout  wire [3:0]  lpddr_dqs,

    // Ethernet PHY (Micrel KSZ8721BL 10/100 MII + MDIO)
    inout  wire        eth_mdio,
    output wire        eth_mdc,
    input  wire [3:0]  eth_rxd,
    input  wire        eth_rxdv,
    input  wire        eth_rxc,
    input  wire        eth_rxer,
    output wire        eth_txer,
    input  wire        eth_txc,
    output wire        eth_txen,
    output wire [3:0]  eth_txd,
    input  wire        eth_col,
    input  wire        eth_crs,
    input  wire        eth_int_n,
    input  wire        eth_link,
    output wire        eth_refclk,
    output wire        eth_rst_n,

    // USB Host (NXP ISP1760BE) & Hub (SMSC USB2513)
    output wire        usb_cs_n,
    output wire        usb_rd_n,
    output wire        usb_wr_n,
    input  wire        usb_irq,
    output wire        usb_reset_n,
    output wire        usb_clkin,
    output wire [17:1] usb_a,
    inout  wire [15:0] usb_d,
    output wire        uhub_clkin,
    inout  wire        uhub_sda,
    inout  wire        uhub_scl,
    output wire        uhub_reset_n,
    input  wire        uhub_hs_ind,

    // Audio Subsystem (IDT ICS307M + Wolfson WM8750BL + I2S)
    output wire        idt_sclk,
    output wire        idt_strobe,
    output wire        idt_data,
    output wire        idt_iclk,
    input  wire        idt_clk1,
    output wire        audio_mclk,
    output wire        audio_bclk,
    output wire        audio_dacdat,
    output wire        audio_daclrc,
    input  wire        audio_adcdat,
    output wire        audio_adclrc,
    inout  wire        audio_sda,
    inout  wire        audio_scl,

    // Optional Text-Only VGA Out (TI THS8135 Video DAC + DDC)
    output wire        vga_clk,
    output wire        vga_blank_n,
    output wire        vga_vsync,
    output wire        vga_hsync,
    output wire [7:0]  vga_r,
    output wire [7:0]  vga_g,
    output wire [7:0]  vga_b,
    inout  wire        vga_scl,
    inout  wire        vga_sda
);

    wire clk_100, clk_50, clk_25, clk_24;
    wire dcm_locked, usb_dcm_locked, rst_n;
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
        .clk_100_in     (clk_100_in),
        .ext_rst_n      (1'b1),
        .clk_100        (clk_100),
        .clk_50         (clk_50),
        .clk_25         (clk_25),
        .clk_24         (clk_24),
        .dcm_locked     (dcm_locked),
        .usb_dcm_locked (usb_dcm_locked),
        .rst_n          (rst_n)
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

    reg clk_12_q = 1'b0;
    always @(posedge clk_24) begin
        clk_12_q <= ~clk_12_q;
    end

    wire audio_mclk_bufg;
`ifdef SIMULATION
    assign eth_refclk      = clk_25;
    assign uhub_clkin      = clk_24;
    assign usb_clkin       = clk_12_q;
    assign idt_iclk        = clk_24;
    assign audio_mclk_bufg = idt_clk1;
    assign audio_mclk      = idt_clk1;
    assign vga_clk         = ~clk_25;
`else
    wire idt_clk1_ibuf;
    IBUF u_ibuf_idt_clk1 (
        .I (idt_clk1),
        .O (idt_clk1_ibuf)
    );
    BUFG u_bufg_audio_mclk (
        .I (idt_clk1_ibuf),
        .O (audio_mclk_bufg)
    );

    ODDR2 #(
        .DDR_ALIGNMENT ("NONE"),
        .INIT          (1'b0),
        .SRTYPE        ("SYNC")
    ) u_oddr_eth_refclk (
        .Q  (eth_refclk),
        .C0 (clk_25),
        .C1 (~clk_25),
        .CE (1'b1),
        .D0 (1'b1),
        .D1 (1'b0),
        .R  (1'b0),
        .S  (1'b0)
    );

    ODDR2 #(
        .DDR_ALIGNMENT ("NONE"),
        .INIT          (1'b0),
        .SRTYPE        ("SYNC")
    ) u_oddr_uhub_clkin (
        .Q  (uhub_clkin),
        .C0 (clk_24),
        .C1 (~clk_24),
        .CE (1'b1),
        .D0 (1'b1),
        .D1 (1'b0),
        .R  (1'b0),
        .S  (1'b0)
    );

    ODDR2 #(
        .DDR_ALIGNMENT ("NONE"),
        .INIT          (1'b0),
        .SRTYPE        ("SYNC")
    ) u_oddr_usb_clkin (
        .Q  (usb_clkin),
        .C0 (clk_24),
        .C1 (~clk_24),
        .CE (1'b1),
        .D0 (clk_12_q),
        .D1 (clk_12_q),
        .R  (1'b0),
        .S  (1'b0)
    );

    // J2 (idt_iclk) shares an IOB pair with J1 (eth_refclk, ODDR2 on clk_25);
    // drive the 24 MHz ICS307M reference clock directly from clk_24 BUFG to avoid Place:17.
    assign idt_iclk = clk_24;

    ODDR2 #(
        .DDR_ALIGNMENT ("NONE"),
        .INIT          (1'b0),
        .SRTYPE        ("SYNC")
    ) u_oddr_audio_mclk (
        .Q  (audio_mclk),
        .C0 (audio_mclk_bufg),
        .C1 (~audio_mclk_bufg),
        .CE (1'b1),
        .D0 (1'b1),
        .D1 (1'b0),
        .R  (1'b0),
        .S  (1'b0)
    );

    ODDR2 #(
        .DDR_ALIGNMENT ("NONE"),
        .INIT          (1'b0),
        .SRTYPE        ("SYNC")
    ) u_oddr_vga_clk (
        .Q  (vga_clk),
        .C0 (clk_25),
        .C1 (~clk_25),
        .CE (1'b1),
        .D0 (1'b0),
        .D1 (1'b1),
        .R  (1'b0),
        .S  (1'b0)
    );
`endif

    wire       mclk_sel_44k1_unused;
    wire       eth_gtx_clk_out_unused;
    wire [3:0] eth_txd_hi_unused;
    wire       ulpi_stp_unused, ulpi_rst_n_unused;
    wire [7:0] ulpi_data_unused;
    wire       enc_scl_unused;
    wire       enc_sda_unused;

    panotune_soc #(
        .BOOT_INIT_HEX ("build/boot.hex"),
        .CLK_MHZ       (8'd25)
    ) u_soc (
        .clk            (clk_25),
        .rst_n          (soc_rst_n),
        .dcm_locked     (dcm_locked),
        .usb_dcm_locked (usb_dcm_locked),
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
        .usb_rst_n      (usb_reset_n),
        .uhub_rst_n     (uhub_reset_n),
        .eth_rst_n      (eth_rst_n),
        .uart_txd       (uart_txd),
        .uart_rxd       (uart_rxd),
        .soft_reset_req (soft_reset_req),
        .lpddr_rd_tap   (lpddr_rd_tap),
        .eth_mdio        (eth_mdio),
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
        .usb_d           (usb_d),
        .uhub_hs_ind     (uhub_hs_ind),
        .uhub_scl        (uhub_scl),
        .uhub_sda        (uhub_sda),
        .ulpi_clk        (1'b0),
        .ulpi_dir        (1'b0),
        .ulpi_nxt        (1'b0),
        .ulpi_stp        (ulpi_stp_unused),
        .ulpi_data       (ulpi_data_unused),
        .ulpi_rst_n      (ulpi_rst_n_unused),
        .audio_mclk_in   (audio_mclk_bufg),
        .idt_sclk        (idt_sclk),
        .idt_data        (idt_data),
        .idt_strobe      (idt_strobe),
        .mclk_sel_44k1   (mclk_sel_44k1_unused),
        .audio_scl       (audio_scl),
        .audio_sda       (audio_sda),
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
        .vga_scl         (vga_scl),
        .vga_sda         (vga_sda),
        .enc_scl         (enc_scl_unused),
        .enc_sda         (enc_sda_unused)
    );

endmodule
