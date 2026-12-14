// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune SoC Top-Level Integration (Hazard3 RV32IMC + Caches + Peripherals + Memory Bus)

`timescale 1ns / 1ps

module panotune_soc #(
    parameter        BOOT_INIT_HEX     = "build/boot.hex",
    parameter [7:0]  CLK_MHZ           = 8'd25,
    parameter [31:0] SYS_ID_VAL        = 32'h5054_0001,
    parameter integer BTN_ACTIVE_LOW   = 0,
    parameter integer LED_ACTIVE_LOW   = 1,
    parameter integer SUPPORT_GMII     = 0,
    parameter integer USB_MODE_ULPI    = 0,
    parameter integer PIX_DIV          = 1,
    parameter integer INTERNAL_MCLK_SEL= 0,
    parameter integer MEM_ADDR_W       = 25
) (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        dcm_locked,
    input  wire        usb_dcm_locked,
    input  wire        mem_init_done,

    // PanoTune External Memory Bus (LPDDR / DDR2 / sim_ram)
    output wire                  mem_req,
    output wire                  mem_we,
    output wire                  mem_burst,
    output wire [MEM_ADDR_W-1:2] mem_addr,
    output wire [31:0]           mem_wdata,
    output wire [3:0]            mem_wstrb,
    input  wire [31:0]           mem_rdata,
    input  wire                  mem_rvalid,
    input  wire                  mem_ready,

    // SPI Flash
    output wire        spi_cs_n,
    output wire        spi_clk,
    output wire        spi_mosi,
    input  wire        spi_miso,

    // GPIO / LEDs / Button / Resets
    input  wire        button,
    output wire        led_red,
    output wire        led_green,
    output wire        led_blue,
    output wire        usb_rst_n,
    output wire        uhub_rst_n,
    output wire        eth_rst_n,

    // Debug UART
    output wire        uart_txd,
    input  wire        uart_rxd,

    // Soft reset output pulse & LPDDR read capture tap calibration
    output wire        soft_reset_req,
    output wire [2:0]  lpddr_rd_tap,

    // Ethernet PHY (10/100 MII + Optional 1000M GMII + MDIO)
    inout  wire        eth_mdio,
    output wire        eth_mdc,
    input  wire [3:0]  eth_rxd,
    input  wire [3:0]  eth_rxd_hi,
    input  wire        eth_rxdv,
    input  wire        eth_rxc,
    input  wire        eth_rxer,
    output wire        eth_txer,
    input  wire        eth_txc,
    output wire        eth_txen,
    output wire [3:0]  eth_txd,
    output wire [3:0]  eth_txd_hi,
    input  wire        eth_gtx_clk_in,
    output wire        eth_gtx_clk_out,
    input  wire        eth_col,
    input  wire        eth_crs,
    input  wire        eth_int_n,
    input  wire        eth_link,

    // USB Host (G1 ISP1760 + USB2513 OR G2 USB3300 ULPI)
    output wire        usb_cs_n,
    output wire        usb_rd_n,
    output wire        usb_wr_n,
    input  wire        usb_irq,
    output wire [17:1] usb_a,
    inout  wire [15:0] usb_d,
    input  wire        uhub_hs_ind,
    inout  wire        uhub_scl,
    inout  wire        uhub_sda,

    input  wire        ulpi_clk,
    input  wire        ulpi_dir,
    input  wire        ulpi_nxt,
    output wire        ulpi_stp,
    inout  wire [7:0]  ulpi_data,
    output wire        ulpi_rst_n,

    // Audio Subsystem (IDT ICS307M or Internal G2 MCLK + WM8750 + I2S TX)
    input  wire        audio_mclk_in,
    output wire        idt_sclk,
    output wire        idt_data,
    output wire        idt_strobe,
    output wire        mclk_sel_44k1,
    inout  wire        audio_scl,
    inout  wire        audio_sda,
    output wire        audio_bclk,
    output wire        audio_daclrc,
    output wire        audio_dacdat,
    output wire        audio_adclrc,
    input  wire        audio_adcdat,

    // Display Output (THS8135 VGA + DDC OR G2 CH7301C DVI + Enc I2C)
    output wire        vga_hsync,
    output wire        vga_vsync,
    output wire        vga_blank_n,
    output wire [7:0]  vga_r,
    output wire [7:0]  vga_g,
    output wire [7:0]  vga_b,
    inout  wire        vga_scl,
    inout  wire        vga_sda,
    inout  wire        enc_scl,
    inout  wire        enc_sda
`ifdef VERILATOR
    ,
    input  wire        sim_mdio_i,
    output wire        sim_mdio_o,
    output wire        sim_mdio_oe,
    input  wire [15:0] sim_usb_d_i,
    output wire [15:0] sim_usb_d_o,
    output wire        sim_usb_d_oe,
    input  wire [7:0]  sim_ulpi_data_i,
    output wire [7:0]  sim_ulpi_data_o,
    output wire        sim_ulpi_data_oe,
    input  wire        sim_uhub_scl_i,
    output wire        sim_uhub_scl_oe_n,
    input  wire        sim_uhub_sda_i,
    output wire        sim_uhub_sda_oe_n,
    input  wire        sim_audio_scl_i,
    output wire        sim_audio_scl_oe_n,
    input  wire        sim_audio_sda_i,
    output wire        sim_audio_sda_oe_n,
    input  wire        sim_vga_scl_i,
    output wire        sim_vga_scl_oe_n,
    input  wire        sim_vga_sda_i,
    output wire        sim_vga_sda_oe_n,
    input  wire        sim_enc_scl_i,
    output wire        sim_enc_scl_oe_n,
    input  wire        sim_enc_sda_i,
    output wire        sim_enc_sda_oe_n
`endif
);

    // Hazard3 AHB-Lite Master Signals
    wire [31:0] i_haddr, d_haddr, d_hwdata, i_hrdata, d_hrdata;
    wire [1:0]  i_htrans, d_htrans;
    wire [2:0]  i_hsize, d_hsize, i_hburst, d_hburst;
    wire [3:0]  i_hprot, d_hprot;
    wire [7:0]  i_hmaster, d_hmaster;
    wire        i_hwrite, d_hwrite, i_hmastlock, d_hmastlock, d_hexcl;
    wire        i_hready, i_hresp, d_hready, d_hresp;
    wire [31:0] i_hwdata_unused;
    wire        fence_i_vld, fence_d_vld;

    // Slave selects & responses
    wire        ia_boot_hsel, ia_boot_hreadyout, ia_boot_hresp;
    wire [31:0] ia_boot_hrdata;
    wire        db_boot_hsel, db_boot_hreadyout, db_boot_hresp;
    wire [31:0] db_boot_hrdata;

    wire        ic_hsel, ic_hreadyout, ic_hresp;
    wire [31:0] ic_hrdata;
    wire        dc_hsel, dc_hreadyout, dc_hresp;
    wire [31:0] dc_hrdata;

    wire        tim_hsel, tim_hreadyout, tim_hresp;
    wire [31:0] tim_hrdata;
    wire        gpio_hsel, gpio_hreadyout, gpio_hresp;
    wire [31:0] gpio_hrdata;
    wire        spi_hsel, spi_hreadyout, spi_hresp;
    wire [31:0] spi_hrdata;
    wire        aud_ctrl_hsel, aud_ctrl_hreadyout, aud_ctrl_hresp;
    wire [31:0] aud_ctrl_hrdata;
    wire        aud_i2s_hsel, aud_i2s_hreadyout, aud_i2s_hresp, aud_irq;
    wire [31:0] aud_i2s_hrdata;
    wire        eth_hsel, eth_hreadyout, eth_hresp, eth_irq;
    wire [31:0] eth_hrdata;
    wire        usb_hsel, usb_hreadyout, usb_hresp, usb_irq_out;
    wire [31:0] usb_hrdata;
    wire        scratch_hsel, scratch_hreadyout, scratch_hresp;
    wire [31:0] scratch_hrdata;
    wire        vga_hsel, vga_hreadyout, vga_hresp, vga_irq;
    wire [31:0] vga_hrdata;
    wire        crypto_hsel, crypto_hreadyout, crypto_hresp;
    wire [31:0] crypto_hrdata;

    // DMA / Cache <-> Arbiter Memory Bus
    wire        aud_mem_req, aud_mem_we, aud_mem_burst, aud_mem_rvalid, aud_mem_ready;
    wire [24:2] aud_mem_addr;
    wire [31:0] aud_mem_wdata, aud_mem_rdata;
    wire [3:0]  aud_mem_wstrb;

    wire        vga_mem_req, vga_mem_we, vga_mem_burst, vga_mem_rvalid, vga_mem_ready;
    wire [24:2] vga_mem_addr;
    wire [31:0] vga_mem_wdata, vga_mem_rdata;
    wire [3:0]  vga_mem_wstrb;

    wire        ic_mem_req, ic_mem_we, ic_mem_burst, ic_mem_rvalid, ic_mem_ready;
    wire [MEM_ADDR_W-1:2] ic_mem_addr;
    wire [31:0] ic_mem_wdata, ic_mem_rdata;
    wire [3:0]  ic_mem_wstrb;

    wire        dc_mem_req, dc_mem_we, dc_mem_burst, dc_mem_rvalid, dc_mem_ready;
    wire [MEM_ADDR_W-1:2] dc_mem_addr;
    wire [31:0] dc_mem_wdata, dc_mem_rdata;
    wire [3:0]  dc_mem_wstrb;

    // Control & Interrupts
    wire        flush_i_reg, flush_d_reg;
    wire        gpio_btn_irq;
    wire [15:0] irq_to_cpu;
    wire        timer_irq_to_cpu;

    // Register fence.i / fence requests so cache flush does not form a
    // combinational loop from Hazard3 decode through icache.hreadyout.
    reg fence_i_q = 1'b0;
    reg fence_d_q = 1'b0;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            fence_i_q <= 1'b0;
            fence_d_q <= 1'b0;
        end else begin
            fence_i_q <= fence_i_vld && !fence_i_q;
            fence_d_q <= fence_d_vld && !fence_d_q;
        end
    end

    hazard3_cpu_2port #(
        .RESET_VECTOR      (32'h0000_0000),
        .MTVEC_INIT        (32'h0000_0000),
        .EXTENSION_A       (0),
        .EXTENSION_C       (1),
        .EXTENSION_M       (1),
        .EXTENSION_ZIFENCEI(1),
        .CSR_M_MANDATORY   (1),
        .CSR_M_TRAP        (1),
        .CSR_COUNTER       (1),
        .DEBUG_SUPPORT     (0),
        .NUM_IRQS          (16),
        .REDUCED_BYPASS    (0),
        .MUL_FAST          (1),
        .MUL_FASTER        (1),
        .MULH_FAST         (1),
        .FAST_BRANCHCMP    (1),
        .BRANCH_PREDICTOR  (1),
        .RESET_REGFILE     (0)
    ) u_cpu (
        .clk                        (clk),
        .clk_always_on              (clk),
        .rst_n                      (rst_n),

        .pwrup_req                  (),
        .pwrup_ack                  (1'b1),
        .clk_en                     (),
        .unblock_out                (),
        .unblock_in                 (1'b1),

        .i_haddr                    (i_haddr),
        .i_hwrite                   (i_hwrite),
        .i_htrans                   (i_htrans),
        .i_hsize                    (i_hsize),
        .i_hburst                   (i_hburst),
        .i_hprot                    (i_hprot),
        .i_hmastlock                (i_hmastlock),
        .i_hmaster                  (i_hmaster),
        .i_hready                   (i_hready),
        .i_hresp                    (i_hresp),
        .i_hwdata                   (i_hwdata_unused),
        .i_hrdata                   (i_hrdata),

        .d_haddr                    (d_haddr),
        .d_hwrite                   (d_hwrite),
        .d_htrans                   (d_htrans),
        .d_hsize                    (d_hsize),
        .d_hburst                   (d_hburst),
        .d_hprot                    (d_hprot),
        .d_hmastlock                (d_hmastlock),
        .d_hmaster                  (d_hmaster),
        .d_hexcl                    (d_hexcl),
        .d_hready                   (d_hready),
        .d_hresp                    (d_hresp),
        .d_hexokay                  (1'b1),
        .d_hwdata                   (d_hwdata),
        .d_hrdata                   (d_hrdata),

        .fence_i_vld                (fence_i_vld),
        .fence_d_vld                (fence_d_vld),
        .fence_rdy                  (fence_i_q || fence_d_q),

        .dbg_req_halt               (1'b0),
        .dbg_req_halt_on_reset      (1'b0),
        .dbg_req_resume             (1'b0),
        .dbg_halted                 (),
        .dbg_running                (),
        .dbg_data0_rdata            (32'd0),
        .dbg_data0_wdata            (),
        .dbg_data0_wen              (),
        .dbg_instr_data             (32'd0),
        .dbg_instr_data_vld         (1'b0),
        .dbg_instr_data_rdy         (),
        .dbg_instr_caught_exception (),
        .dbg_instr_caught_ebreak    (),
        .dbg_sbus_addr              (32'd0),
        .dbg_sbus_write             (1'b0),
        .dbg_sbus_size              (2'd0),
        .dbg_sbus_vld               (1'b0),
        .dbg_sbus_rdy               (),
        .dbg_sbus_err               (),
        .dbg_sbus_wdata             (32'd0),
        .dbg_sbus_rdata             (),

        .mhartid_val                (32'd0),
        .eco_version                (4'd0),

        .irq                        (irq_to_cpu),
        .soft_irq                   (1'b0),
        .timer_irq                  (timer_irq_to_cpu)
    );

    ahb_interconnect #(
        .MEM_ADDR_W (MEM_ADDR_W)
    ) u_ahb (
        .clk               (clk),
        .rst_n             (rst_n),
        .i_haddr           (i_haddr),
        .i_htrans          (i_htrans),
        .i_hready          (i_hready),
        .i_hresp           (i_hresp),
        .i_hrdata          (i_hrdata),
        .d_haddr           (d_haddr),
        .d_hwrite          (d_hwrite),
        .d_htrans          (d_htrans),
        .d_hsize           (d_hsize),
        .d_hwdata          (d_hwdata),
        .d_hready          (d_hready),
        .d_hresp           (d_hresp),
        .d_hrdata          (d_hrdata),

        .ia_boot_hsel      (ia_boot_hsel),
        .ia_boot_hrdata    (ia_boot_hrdata),
        .ia_boot_hreadyout (ia_boot_hreadyout),
        .ia_boot_hresp     (ia_boot_hresp),

        .db_boot_hsel      (db_boot_hsel),
        .db_boot_hrdata    (db_boot_hrdata),
        .db_boot_hreadyout (db_boot_hreadyout),
        .db_boot_hresp     (db_boot_hresp),

        .ic_hsel           (ic_hsel),
        .ic_hrdata         (ic_hrdata),
        .ic_hreadyout      (ic_hreadyout),
        .ic_hresp          (ic_hresp),

        .dc_hsel           (dc_hsel),
        .dc_hrdata         (dc_hrdata),
        .dc_hreadyout      (dc_hreadyout),
        .dc_hresp          (dc_hresp),

        .tim_hsel          (tim_hsel),
        .tim_hrdata        (tim_hrdata),
        .tim_hreadyout     (tim_hreadyout),
        .tim_hresp         (tim_hresp),

        .gpio_hsel         (gpio_hsel),
        .gpio_hrdata       (gpio_hrdata),
        .gpio_hreadyout    (gpio_hreadyout),
        .gpio_hresp        (gpio_hresp),

        .spi_hsel          (spi_hsel),
        .spi_hrdata        (spi_hrdata),
        .spi_hreadyout     (spi_hreadyout),
        .spi_hresp         (spi_hresp),

        .aud_ctrl_hsel      (aud_ctrl_hsel),
        .aud_ctrl_hrdata    (aud_ctrl_hrdata),
        .aud_ctrl_hreadyout (aud_ctrl_hreadyout),
        .aud_ctrl_hresp     (aud_ctrl_hresp),

        .aud_i2s_hsel      (aud_i2s_hsel),
        .aud_i2s_hrdata    (aud_i2s_hrdata),
        .aud_i2s_hreadyout (aud_i2s_hreadyout),
        .aud_i2s_hresp     (aud_i2s_hresp),

        .eth_hsel          (eth_hsel),
        .eth_hrdata        (eth_hrdata),
        .eth_hreadyout     (eth_hreadyout),
        .eth_hresp         (eth_hresp),

        .usb_hsel          (usb_hsel),
        .usb_hrdata        (usb_hrdata),
        .usb_hreadyout     (usb_hreadyout),
        .usb_hresp         (usb_hresp),

        .scratch_hsel      (scratch_hsel),
        .scratch_hrdata    (scratch_hrdata),
        .scratch_hreadyout (scratch_hreadyout),
        .scratch_hresp     (scratch_hresp),

        .vga_hsel          (vga_hsel),
        .vga_hrdata        (vga_hrdata),
        .vga_hreadyout     (vga_hreadyout),
        .vga_hresp         (vga_hresp),

        .crypto_hsel       (crypto_hsel),
        .crypto_hrdata     (crypto_hrdata),
        .crypto_hreadyout  (crypto_hreadyout),
        .crypto_hresp      (crypto_hresp),

        .aud_mem_req       (aud_mem_req),
        .aud_mem_we        (aud_mem_we),
        .aud_mem_burst     (aud_mem_burst),
        .aud_mem_addr      (aud_mem_addr),
        .aud_mem_wdata     (aud_mem_wdata),
        .aud_mem_wstrb     (aud_mem_wstrb),
        .aud_mem_rdata     (aud_mem_rdata),
        .aud_mem_rvalid    (aud_mem_rvalid),
        .aud_mem_ready     (aud_mem_ready),

        .vga_mem_req       (vga_mem_req),
        .vga_mem_we        (vga_mem_we),
        .vga_mem_burst     (vga_mem_burst),
        .vga_mem_addr      (vga_mem_addr),
        .vga_mem_wdata     (vga_mem_wdata),
        .vga_mem_wstrb     (vga_mem_wstrb),
        .vga_mem_rdata     (vga_mem_rdata),
        .vga_mem_rvalid    (vga_mem_rvalid),
        .vga_mem_ready     (vga_mem_ready),

        .ic_mem_req        (ic_mem_req),
        .ic_mem_we         (ic_mem_we),
        .ic_mem_burst      (ic_mem_burst),
        .ic_mem_addr       (ic_mem_addr),
        .ic_mem_wdata      (ic_mem_wdata),
        .ic_mem_wstrb      (ic_mem_wstrb),
        .ic_mem_rdata      (ic_mem_rdata),
        .ic_mem_rvalid     (ic_mem_rvalid),
        .ic_mem_ready      (ic_mem_ready),

        .dc_mem_req        (dc_mem_req),
        .dc_mem_we         (dc_mem_we),
        .dc_mem_burst      (dc_mem_burst),
        .dc_mem_addr       (dc_mem_addr),
        .dc_mem_wdata      (dc_mem_wdata),
        .dc_mem_wstrb      (dc_mem_wstrb),
        .dc_mem_rdata      (dc_mem_rdata),
        .dc_mem_rvalid     (dc_mem_rvalid),
        .dc_mem_ready      (dc_mem_ready),

        .mem_req           (mem_req),
        .mem_we            (mem_we),
        .mem_burst         (mem_burst),
        .mem_addr          (mem_addr),
        .mem_wdata         (mem_wdata),
        .mem_wstrb         (mem_wstrb),
        .mem_rdata         (mem_rdata),
        .mem_rvalid        (mem_rvalid),
        .mem_ready         (mem_ready)
    );

    boot_sram #(
        .INIT_HEX        (BOOT_INIT_HEX),
        .PORTB_SHARED_RW (1)
    ) u_boot_sram (
        .clk          (clk),
        .rst_n        (rst_n),
        .ia_hsel      (ia_boot_hsel),
        .ia_htrans    (i_htrans),
        .ia_haddr     (i_haddr),
        .ia_hready_in (i_hready),
        .ia_hrdata    (ia_boot_hrdata),
        .ia_hreadyout (ia_boot_hreadyout),
        .ia_hresp     (ia_boot_hresp),

        .db_hsel      (db_boot_hsel),
        .db_htrans    (d_htrans),
        .db_hwrite    (d_hwrite),
        .db_hsize     (d_hsize),
        .db_haddr     (d_haddr),
        .db_hwdata    (d_hwdata),
        .db_hready_in (d_hready),
        .db_hrdata    (db_boot_hrdata),
        .db_hreadyout (db_boot_hreadyout),
        .db_hresp     (db_boot_hresp)
    );

    boot_sram #(
        .INIT_HEX        (""),
        .ADDR_BITS       (12),
        .PORTB_SHARED_RW (0)
    ) u_scratch_sram (
        .clk          (clk),
        .rst_n        (rst_n),
        .ia_hsel      (1'b0),
        .ia_htrans    (2'b00),
        .ia_haddr     (32'd0),
        .ia_hready_in (1'b1),
        .ia_hrdata    (),
        .ia_hreadyout (),
        .ia_hresp     (),

        .db_hsel      (scratch_hsel),
        .db_htrans    (d_htrans),
        .db_hwrite    (d_hwrite),
        .db_hsize     (d_hsize),
        .db_haddr     (d_haddr),
        .db_hwdata    (d_hwdata),
        .db_hready_in (d_hready),
        .db_hrdata    (scratch_hrdata),
        .db_hreadyout (scratch_hreadyout),
        .db_hresp     (scratch_hresp)
    );

    icache #(
        .MEM_ADDR_W (MEM_ADDR_W)
    ) u_icache (
        .clk        (clk),
        .rst_n      (rst_n),
        .hsel       (ic_hsel),
        .htrans     (i_htrans),
        .haddr      (i_haddr),
        .hready_in  (i_hready),
        .hrdata     (ic_hrdata),
        .hreadyout  (ic_hreadyout),
        .hresp      (ic_hresp),
        .flush      (flush_i_reg || fence_i_q),
        .mem_req    (ic_mem_req),
        .mem_we     (ic_mem_we),
        .mem_burst  (ic_mem_burst),
        .mem_addr   (ic_mem_addr),
        .mem_wdata  (ic_mem_wdata),
        .mem_wstrb  (ic_mem_wstrb),
        .mem_rdata  (ic_mem_rdata),
        .mem_rvalid (ic_mem_rvalid),
        .mem_ready  (ic_mem_ready)
    );

    dcache #(
        .MEM_ADDR_W (MEM_ADDR_W)
    ) u_dcache (
        .clk        (clk),
        .rst_n      (rst_n),
        .hsel       (dc_hsel),
        .htrans     (d_htrans),
        .hwrite     (d_hwrite),
        .hsize      (d_hsize),
        .haddr      (d_haddr),
        .hwdata     (d_hwdata),
        .hready_in  (d_hready),
        .hrdata     (dc_hrdata),
        .hreadyout  (dc_hreadyout),
        .hresp      (dc_hresp),
        .flush      (flush_d_reg || fence_d_q),
        .mem_req    (dc_mem_req),
        .mem_we     (dc_mem_we),
        .mem_burst  (dc_mem_burst),
        .mem_addr   (dc_mem_addr),
        .mem_wdata  (dc_mem_wdata),
        .mem_wstrb  (dc_mem_wstrb),
        .mem_rdata  (dc_mem_rdata),
        .mem_rvalid (dc_mem_rvalid),
        .mem_ready  (dc_mem_ready)
    );

    timer_irq #(
        .SYS_ID_VAL (SYS_ID_VAL),
        .CLK_MHZ    (CLK_MHZ)
    ) u_timer_irq (
        .clk            (clk),
        .rst_n          (rst_n),
        .hsel           (tim_hsel),
        .htrans         (d_htrans),
        .hwrite         (d_hwrite),
        .haddr          (d_haddr),
        .hwdata         (d_hwdata),
        .hready_in      (d_hready),
        .hrdata         (tim_hrdata),
        .hreadyout      (tim_hreadyout),
        .hresp          (tim_hresp),
        .dcm_locked     (dcm_locked),
        .mem_init_done  (mem_init_done),
        .flush_i        (flush_i_reg),
        .flush_d        (flush_d_reg),
        .soft_reset_req (soft_reset_req),
        .lpddr_rd_tap   (lpddr_rd_tap),
        .irq_in         ({11'd0, vga_irq, aud_irq, usb_irq_out, eth_irq, gpio_btn_irq}),
        .irq_out        (irq_to_cpu),
        .timer_irq_out  (timer_irq_to_cpu)
    );

    gpio_ctrl #(
        .CLK_MHZ        (CLK_MHZ),
        .BTN_ACTIVE_LOW (BTN_ACTIVE_LOW),
        .LED_ACTIVE_LOW (LED_ACTIVE_LOW)
    ) u_gpio_ctrl (
        .clk          (clk),
        .rst_n        (rst_n),
        .hsel         (gpio_hsel),
        .htrans       (d_htrans),
        .hwrite       (d_hwrite),
        .haddr        (d_haddr),
        .hwdata       (d_hwdata),
        .hready_in    (d_hready),
        .hrdata       (gpio_hrdata),
        .hreadyout    (gpio_hreadyout),
        .hresp        (gpio_hresp),
        .button       (button),
        .led_red      (led_red),
        .led_green    (led_green),
        .led_blue     (led_blue),
        .usb_rst_n    (usb_rst_n),
        .uhub_rst_n   (uhub_rst_n),
        .eth_rst_n    (eth_rst_n),
        .gpio_btn_irq (gpio_btn_irq),
        .uart_txd     (uart_txd),
        .uart_rxd     (uart_rxd)
    );

    spi_master u_spi_master (
        .clk       (clk),
        .rst_n     (rst_n),
        .hsel      (spi_hsel),
        .htrans    (d_htrans),
        .hwrite    (d_hwrite),
        .haddr     (d_haddr),
        .hwdata    (d_hwdata),
        .hready_in (d_hready),
        .hrdata    (spi_hrdata),
        .hreadyout (spi_hreadyout),
        .hresp     (spi_hresp),
        .spi_cs_n  (spi_cs_n),
        .spi_clk   (spi_clk),
        .spi_mosi  (spi_mosi),
        .spi_miso  (spi_miso)
    );

    eth_mac #(
        .CLK_MHZ      (CLK_MHZ),
        .SUPPORT_GMII (SUPPORT_GMII)
    ) u_eth_mac (
        .clk             (clk),
        .rst_n           (rst_n),
        .hsel            (eth_hsel),
        .htrans          (d_htrans),
        .hwrite          (d_hwrite),
        .haddr           (d_haddr),
        .hwdata          (d_hwdata),
        .hready_in       (d_hready),
        .hrdata          (eth_hrdata),
        .hreadyout       (eth_hreadyout),
        .hresp           (eth_hresp),
        .eth_irq         (eth_irq),
        .eth_mdio        (eth_mdio),
        .eth_mdc         (eth_mdc),
        .eth_rxd         (eth_rxd),
        .eth_rxd_hi      (eth_rxd_hi),
        .eth_rxdv        (eth_rxdv),
        .eth_rxc         (eth_rxc),
        .eth_rxer        (eth_rxer),
        .eth_txer        (eth_txer),
        .eth_txc         (eth_txc),
        .eth_txen        (eth_txen),
        .eth_txd         (eth_txd),
        .eth_txd_hi      (eth_txd_hi),
        .eth_gtx_clk_in  (eth_gtx_clk_in),
        .eth_gtx_clk_out (eth_gtx_clk_out),
        .eth_col         (eth_col),
        .eth_crs         (eth_crs),
        .eth_int_n       (eth_int_n),
        .eth_link        (eth_link)
`ifdef VERILATOR
        ,
        .sim_mdio_i  (sim_mdio_i),
        .sim_mdio_o  (sim_mdio_o),
        .sim_mdio_oe (sim_mdio_oe)
`endif
    );

    generate
        if (USB_MODE_ULPI != 0) begin : gen_usb_ulpi
            assign usb_cs_n    = 1'b1;
            assign usb_rd_n    = 1'b1;
            assign usb_wr_n    = 1'b1;
            assign usb_a       = 17'd0;
`ifdef VERILATOR
            assign sim_usb_d_o       = 16'd0;
            assign sim_usb_d_oe      = 1'b0;
            assign sim_uhub_scl_oe_n = 1'b1;
            assign sim_uhub_sda_oe_n = 1'b1;
`endif
            ulpi_usb_host u_usb (
                .clk       (clk),
                .rst_n     (rst_n),
                .hsel      (usb_hsel),
                .htrans    (d_htrans),
                .hwrite    (d_hwrite),
                .haddr     (d_haddr),
                .hwdata    (d_hwdata),
                .hready_in (d_hready),
                .hrdata    (usb_hrdata),
                .hreadyout (usb_hreadyout),
                .hresp     (usb_hresp),
                .usb_irq   (usb_irq_out),
                .ulpi_clk  (ulpi_clk),
                .ulpi_dir  (ulpi_dir),
                .ulpi_nxt  (ulpi_nxt),
                .ulpi_stp  (ulpi_stp),
                .ulpi_data (ulpi_data),
                .usb_rst_n (ulpi_rst_n)
`ifdef VERILATOR
                ,
                .sim_ulpi_data_i  (sim_ulpi_data_i),
                .sim_ulpi_data_o  (sim_ulpi_data_o),
                .sim_ulpi_data_oe (sim_ulpi_data_oe)
`endif
            );
        end else begin : gen_usb_isp1760
            assign ulpi_stp   = 1'b0;
            assign ulpi_rst_n = 1'b0;
`ifdef VERILATOR
            assign sim_ulpi_data_o  = 8'd0;
            assign sim_ulpi_data_oe = 1'b0;
`endif
            isp1760_bridge u_usb (
                .clk            (clk),
                .rst_n          (rst_n),
                .usb_dcm_locked (usb_dcm_locked),
                .hsel           (usb_hsel),
                .htrans         (d_htrans),
                .hwrite         (d_hwrite),
                .hsize          (d_hsize),
                .haddr          (d_haddr),
                .hwdata         (d_hwdata),
                .hready_in      (d_hready),
                .hrdata         (usb_hrdata),
                .hreadyout      (usb_hreadyout),
                .hresp          (usb_hresp),
                .usb_irq_out    (usb_irq_out),
                .usb_cs_n       (usb_cs_n),
                .usb_rd_n       (usb_rd_n),
                .usb_wr_n       (usb_wr_n),
                .usb_irq        (usb_irq),
                .usb_a          (usb_a),
                .usb_d          (usb_d),
                .uhub_hs_ind    (uhub_hs_ind),
                .uhub_scl       (uhub_scl),
                .uhub_sda       (uhub_sda)
`ifdef VERILATOR
                ,
                .sim_usb_d_i       (sim_usb_d_i),
                .sim_usb_d_o       (sim_usb_d_o),
                .sim_usb_d_oe      (sim_usb_d_oe),
                .sim_uhub_scl_i    (sim_uhub_scl_i),
                .sim_uhub_scl_oe_n (sim_uhub_scl_oe_n),
                .sim_uhub_sda_i    (sim_uhub_sda_i),
                .sim_uhub_sda_oe_n (sim_uhub_sda_oe_n)
`endif
            );
        end
    endgenerate

    idt_i2c_ctrl #(
        .CLK_MHZ           (CLK_MHZ),
        .INTERNAL_MCLK_SEL (INTERNAL_MCLK_SEL)
    ) u_idt_i2c (
        .clk           (clk),
        .rst_n         (rst_n),
        .hsel          (aud_ctrl_hsel),
        .htrans        (d_htrans),
        .hwrite        (d_hwrite),
        .haddr         (d_haddr),
        .hwdata        (d_hwdata),
        .hready_in     (d_hready),
        .hrdata        (aud_ctrl_hrdata),
        .hreadyout     (aud_ctrl_hreadyout),
        .hresp         (aud_ctrl_hresp),
        .audio_mclk_in (audio_mclk_in),
        .idt_sclk      (idt_sclk),
        .idt_data      (idt_data),
        .idt_strobe    (idt_strobe),
        .mclk_sel_44k1 (mclk_sel_44k1),
        .audio_scl     (audio_scl),
        .audio_sda     (audio_sda)
`ifdef VERILATOR
        ,
        .sim_audio_scl_i    (sim_audio_scl_i),
        .sim_audio_scl_oe_n (sim_audio_scl_oe_n),
        .sim_audio_sda_i    (sim_audio_sda_i),
        .sim_audio_sda_oe_n (sim_audio_sda_oe_n)
`endif
    );

    audio_i2s_dma u_audio_i2s (
        .clk            (clk),
        .rst_n          (rst_n),
        .hsel           (aud_i2s_hsel),
        .htrans         (d_htrans),
        .hwrite         (d_hwrite),
        .haddr          (d_haddr),
        .hwdata         (d_hwdata),
        .hready_in      (d_hready),
        .hrdata         (aud_i2s_hrdata),
        .hreadyout      (aud_i2s_hreadyout),
        .hresp          (aud_i2s_hresp),
        .aud_mem_req    (aud_mem_req),
        .aud_mem_we     (aud_mem_we),
        .aud_mem_burst  (aud_mem_burst),
        .aud_mem_addr   (aud_mem_addr),
        .aud_mem_wdata  (aud_mem_wdata),
        .aud_mem_wstrb  (aud_mem_wstrb),
        .aud_mem_rdata  (aud_mem_rdata),
        .aud_mem_rvalid (aud_mem_rvalid),
        .aud_mem_ready  (aud_mem_ready),
        .aud_irq        (aud_irq),
        .audio_mclk     (audio_mclk_in),
        .audio_bclk     (audio_bclk),
        .audio_daclrc   (audio_daclrc),
        .audio_dacdat   (audio_dacdat),
        .audio_adclrc   (audio_adclrc),
        .audio_adcdat   (audio_adcdat)
    );

    vga_text_ctrl #(
        .PIX_DIV (PIX_DIV)
    ) u_vga (
        .clk            (clk),
        .rst_n          (rst_n),
        .hsel           (vga_hsel),
        .htrans         (d_htrans),
        .hwrite         (d_hwrite),
        .haddr          (d_haddr),
        .hwdata         (d_hwdata),
        .hready_in      (d_hready),
        .hrdata         (vga_hrdata),
        .hreadyout      (vga_hreadyout),
        .hresp          (vga_hresp),
        .vga_mem_req    (vga_mem_req),
        .vga_mem_we     (vga_mem_we),
        .vga_mem_burst  (vga_mem_burst),
        .vga_mem_addr   (vga_mem_addr),
        .vga_mem_wdata  (vga_mem_wdata),
        .vga_mem_wstrb  (vga_mem_wstrb),
        .vga_mem_rdata  (vga_mem_rdata),
        .vga_mem_rvalid (vga_mem_rvalid),
        .vga_mem_ready  (vga_mem_ready),
        .vga_irq        (vga_irq),
        .vga_hsync      (vga_hsync),
        .vga_vsync      (vga_vsync),
        .vga_blank_n    (vga_blank_n),
        .vga_r          (vga_r),
        .vga_g          (vga_g),
        .vga_b          (vga_b),
        .vga_scl        (vga_scl),
        .vga_sda        (vga_sda),
        .enc_scl        (enc_scl),
        .enc_sda        (enc_sda)
`ifdef VERILATOR
        ,
        .sim_vga_scl_i    (sim_vga_scl_i),
        .sim_vga_scl_oe_n (sim_vga_scl_oe_n),
        .sim_vga_sda_i    (sim_vga_sda_i),
        .sim_vga_sda_oe_n (sim_vga_sda_oe_n),
        .sim_enc_scl_i    (sim_enc_scl_i),
        .sim_enc_scl_oe_n (sim_enc_scl_oe_n),
        .sim_enc_sda_i    (sim_enc_sda_i),
        .sim_enc_sda_oe_n (sim_enc_sda_oe_n)
`endif
    );

    crypto_accel u_crypto (
        .clk       (clk),
        .rst_n     (rst_n),
        .hsel      (crypto_hsel),
        .htrans    (d_htrans),
        .hwrite    (d_hwrite),
        .haddr     (d_haddr),
        .hwdata    (d_hwdata),
        .hready_in (d_hready),
        .hrdata    (crypto_hrdata),
        .hreadyout (crypto_hreadyout),
        .hresp     (crypto_hresp)
    );

endmodule
