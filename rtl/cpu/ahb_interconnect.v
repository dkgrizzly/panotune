// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune AHB-Lite Interconnect & Memory Bus Arbiter

`timescale 1ns / 1ps

module ahb_interconnect #(
    parameter integer MEM_ADDR_W = 25
) (
    input  wire        clk,
    input  wire        rst_n,

    // Hazard3 Instruction Port (Master)
    input  wire [31:0] i_haddr,
    input  wire [1:0]  i_htrans,
    output wire        i_hready,
    output wire        i_hresp,
    output reg  [31:0] i_hrdata,

    // Hazard3 Data Port (Master)
    input  wire [31:0] d_haddr,
    input  wire        d_hwrite,
    input  wire [1:0]  d_htrans,
    input  wire [2:0]  d_hsize,
    input  wire [31:0] d_hwdata,
    output wire        d_hready,
    output wire        d_hresp,
    output reg  [31:0] d_hrdata,

    // Boot SRAM Port A (Instruction)
    output wire        ia_boot_hsel,
    input  wire [31:0] ia_boot_hrdata,
    input  wire        ia_boot_hreadyout,
    input  wire        ia_boot_hresp,

    // Boot SRAM Port B (Data)
    output wire        db_boot_hsel,
    input  wire [31:0] db_boot_hrdata,
    input  wire        db_boot_hreadyout,
    input  wire        db_boot_hresp,

    // I-Cache Slave
    output wire        ic_hsel,
    input  wire [31:0] ic_hrdata,
    input  wire        ic_hreadyout,
    input  wire        ic_hresp,

    // D-Cache Slave
    output wire        dc_hsel,
    input  wire [31:0] dc_hrdata,
    input  wire        dc_hreadyout,
    input  wire        dc_hresp,

    // Timer / IRQ Slave (0x1000_0000)
    output wire        tim_hsel,
    input  wire [31:0] tim_hrdata,
    input  wire        tim_hreadyout,
    input  wire        tim_hresp,

    // GPIO / UART Slave (0x1000_1000)
    output wire        gpio_hsel,
    input  wire [31:0] gpio_hrdata,
    input  wire        gpio_hreadyout,
    input  wire        gpio_hresp,

    // SPI Flash Master Slave (0x1000_2000)
    output wire        spi_hsel,
    input  wire [31:0] spi_hrdata,
    input  wire        spi_hreadyout,
    input  wire        spi_hresp,

    // Audio IDT + I2C Slave (0x1000_3000)
    output wire        aud_ctrl_hsel,
    input  wire [31:0] aud_ctrl_hrdata,
    input  wire        aud_ctrl_hreadyout,
    input  wire        aud_ctrl_hresp,

    // Audio I2S + DMA Slave (0x1000_4000)
    output wire        aud_i2s_hsel,
    input  wire [31:0] aud_i2s_hrdata,
    input  wire        aud_i2s_hreadyout,
    input  wire        aud_i2s_hresp,

    // Ethernet 10/100 MII MAC Slave (0x1000_5000)
    output wire        eth_hsel,
    input  wire [31:0] eth_hrdata,
    input  wire        eth_hreadyout,
    input  wire        eth_hresp,

    // USB Host Bridge Slave (0x2000_0000, 512 KB)
    output wire        usb_hsel,
    input  wire [31:0] usb_hrdata,
    input  wire        usb_hreadyout,
    input  wire        usb_hresp,

    // Zero-Wait-State Scratchpad SRAM Slave (0x3000_0000, 16 KB)
    output wire        scratch_hsel,
    input  wire [31:0] scratch_hrdata,
    input  wire        scratch_hreadyout,
    input  wire        scratch_hresp,

    // Optional VGA Text Controller Slave (0x1000_6000, 8 KB)
    output wire        vga_hsel,
    input  wire [31:0] vga_hrdata,
    input  wire        vga_hreadyout,
    input  wire        vga_hresp,

    // Hardware Crypto Accelerator Slave (0x1000_8000, 4 KB)
    output wire        crypto_hsel,
    input  wire [31:0] crypto_hrdata,
    input  wire        crypto_hreadyout,
    input  wire        crypto_hresp,

    // Audio DMA + VGA DMA + Cache -> Memory Bus Arbitration
    input  wire        aud_mem_req,
    input  wire        aud_mem_we,
    input  wire        aud_mem_burst,
    input  wire [24:2] aud_mem_addr,
    input  wire [31:0] aud_mem_wdata,
    input  wire [3:0]  aud_mem_wstrb,
    output wire [31:0] aud_mem_rdata,
    output wire        aud_mem_rvalid,
    output wire        aud_mem_ready,

    input  wire        vga_mem_req,
    input  wire        vga_mem_we,
    input  wire        vga_mem_burst,
    input  wire [24:2] vga_mem_addr,
    input  wire [31:0] vga_mem_wdata,
    input  wire [3:0]  vga_mem_wstrb,
    output wire [31:0] vga_mem_rdata,
    output wire        vga_mem_rvalid,
    output wire        vga_mem_ready,

    input  wire        ic_mem_req,
    input  wire        ic_mem_we,
    input  wire        ic_mem_burst,
    input  wire [MEM_ADDR_W-1:2] ic_mem_addr,
    input  wire [31:0] ic_mem_wdata,
    input  wire [3:0]  ic_mem_wstrb,
    output wire [31:0] ic_mem_rdata,
    output wire        ic_mem_rvalid,
    output wire        ic_mem_ready,

    input  wire        dc_mem_req,
    input  wire        dc_mem_we,
    input  wire        dc_mem_burst,
    input  wire [MEM_ADDR_W-1:2] dc_mem_addr,
    input  wire [31:0] dc_mem_wdata,
    input  wire [3:0]  dc_mem_wstrb,
    output wire [31:0] dc_mem_rdata,
    output wire        dc_mem_rvalid,
    output wire        dc_mem_ready,

    // Arbitrated Memory Bus (to LPDDR / DDR2 / sim_ram)
    output wire        mem_req,
    output wire        mem_we,
    output wire        mem_burst,
    output wire [MEM_ADDR_W-1:2] mem_addr,
    output wire [31:0] mem_wdata,
    output wire [3:0]  mem_wstrb,
    input  wire [31:0] mem_rdata,
    input  wire        mem_rvalid,
    input  wire        mem_ready
);

    // -------------------------------------------------------------------------
    // Instruction Bus Decode (0x0000_0000 = Boot SRAM, 0x4000_0000 = I-Cache)
    // -------------------------------------------------------------------------
    localparam [1:0]
        ISEL_NONE = 2'd0,
        ISEL_BOOT = 2'd1,
        ISEL_IC   = 2'd2,
        ISEL_ERR  = 2'd3;

    wire i_addr_boot = (i_haddr[31:13] == 19'd0); // 8 KB @ 0x0000_0000
    wire i_addr_ic   = (i_haddr[31:29] == 3'b010) && (i_haddr[28:MEM_ADDR_W] == {(29-MEM_ADDR_W){1'b0}});

    assign ia_boot_hsel = i_htrans[1] && i_addr_boot;
    assign ic_hsel      = i_htrans[1] && i_addr_ic;

    reg [1:0] i_dph_sel = ISEL_NONE;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            i_dph_sel <= ISEL_NONE;
        end else if (i_hready) begin
            if (!i_htrans[1])
                i_dph_sel <= ISEL_NONE;
            else if (i_addr_boot)
                i_dph_sel <= ISEL_BOOT;
            else if (i_addr_ic)
                i_dph_sel <= ISEL_IC;
            else
                i_dph_sel <= ISEL_ERR;
        end
    end

    reg i_hready_mux;
    reg i_hresp_mux;
    always @(*) begin
        case (i_dph_sel)
            ISEL_BOOT: begin
                i_hrdata     = ia_boot_hrdata;
                i_hready_mux = ia_boot_hreadyout;
                i_hresp_mux  = ia_boot_hresp;
            end
            ISEL_IC: begin
                i_hrdata     = ic_hrdata;
                i_hready_mux = ic_hreadyout;
                i_hresp_mux  = ic_hresp;
            end
            ISEL_ERR: begin
                i_hrdata     = 32'd0;
                i_hready_mux = 1'b1;
                i_hresp_mux  = 1'b1;
            end
            default: begin
                i_hrdata     = 32'd0;
                i_hready_mux = 1'b1;
                i_hresp_mux  = 1'b0;
            end
        endcase
    end
    assign i_hready = i_hready_mux;
    assign i_hresp  = i_hresp_mux;

    // -------------------------------------------------------------------------
    // Data Bus Decode
    // -------------------------------------------------------------------------
    localparam [3:0]
        DSEL_NONE     = 4'd0,
        DSEL_BOOT     = 4'd1,
        DSEL_TIM      = 4'd2,
        DSEL_GPIO     = 4'd3,
        DSEL_SPI      = 4'd4,
        DSEL_DC       = 4'd5,
        DSEL_ETH      = 4'd6,
        DSEL_USB      = 4'd7,
        DSEL_ERR      = 4'd8,
        DSEL_AUD_CTRL = 4'd9,
        DSEL_AUD_I2S  = 4'd10,
        DSEL_SCRATCH  = 4'd11,
        DSEL_VGA      = 4'd12,
        DSEL_CRYPTO   = 4'd13;

    wire d_addr_boot     = (d_haddr[31:13] == 19'd0);               // 0x0000_0000 (8 KB)
    wire d_addr_tim      = (d_haddr[31:12] == 20'h1000_0);          // 0x1000_0000 (4 KB)
    wire d_addr_gpio     = (d_haddr[31:12] == 20'h1000_1);          // 0x1000_1000 (4 KB)
    wire d_addr_spi      = (d_haddr[31:12] == 20'h1000_2);          // 0x1000_2000 (4 KB)
    wire d_addr_aud_ctrl = (d_haddr[31:12] == 20'h1000_3);          // 0x1000_3000 (4 KB)
    wire d_addr_aud_i2s  = (d_haddr[31:12] == 20'h1000_4);          // 0x1000_4000 (4 KB)
    wire d_addr_eth      = (d_haddr[31:12] == 20'h1000_5);          // 0x1000_5000 (4 KB)
    wire d_addr_vga      = (d_haddr[31:13] == 19'h0800_3);          // 0x1000_6000 (8 KB)
    wire d_addr_crypto   = (d_haddr[31:12] == 20'h1000_8);          // 0x1000_8000 (4 KB)
    wire d_addr_usb      = (d_haddr[31:19] == 13'h0400);            // 0x2000_0000 (512 KB)
    wire d_addr_scratch  = (d_haddr[31:14] == 18'h0C000);           // 0x3000_0000 (16 KB)
    // 0x4000_0000 (cached) and 0x6000_0000 (uncached)
    wire d_addr_dc   = (d_haddr[31:30] == 2'b01) && (d_haddr[28:MEM_ADDR_W] == {(29-MEM_ADDR_W){1'b0}});

    assign db_boot_hsel  = d_htrans[1] && d_addr_boot;
    assign tim_hsel      = d_htrans[1] && d_addr_tim;
    assign gpio_hsel     = d_htrans[1] && d_addr_gpio;
    assign spi_hsel      = d_htrans[1] && d_addr_spi;
    assign aud_ctrl_hsel = d_htrans[1] && d_addr_aud_ctrl;
    assign aud_i2s_hsel  = d_htrans[1] && d_addr_aud_i2s;
    assign eth_hsel      = d_htrans[1] && d_addr_eth;
    assign vga_hsel      = d_htrans[1] && d_addr_vga;
    assign crypto_hsel   = d_htrans[1] && d_addr_crypto;
    assign usb_hsel      = d_htrans[1] && d_addr_usb;
    assign scratch_hsel  = d_htrans[1] && d_addr_scratch;
    assign dc_hsel       = d_htrans[1] && d_addr_dc;

    reg [3:0] d_dph_sel = DSEL_NONE;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            d_dph_sel <= DSEL_NONE;
        end else if (d_hready) begin
            if (!d_htrans[1])
                d_dph_sel <= DSEL_NONE;
            else if (d_addr_boot)
                d_dph_sel <= DSEL_BOOT;
            else if (d_addr_tim)
                d_dph_sel <= DSEL_TIM;
            else if (d_addr_gpio)
                d_dph_sel <= DSEL_GPIO;
            else if (d_addr_spi)
                d_dph_sel <= DSEL_SPI;
            else if (d_addr_aud_ctrl)
                d_dph_sel <= DSEL_AUD_CTRL;
            else if (d_addr_aud_i2s)
                d_dph_sel <= DSEL_AUD_I2S;
            else if (d_addr_eth)
                d_dph_sel <= DSEL_ETH;
            else if (d_addr_vga)
                d_dph_sel <= DSEL_VGA;
            else if (d_addr_crypto)
                d_dph_sel <= DSEL_CRYPTO;
            else if (d_addr_usb)
                d_dph_sel <= DSEL_USB;
            else if (d_addr_scratch)
                d_dph_sel <= DSEL_SCRATCH;
            else if (d_addr_dc)
                d_dph_sel <= DSEL_DC;
            else
                d_dph_sel <= DSEL_ERR;
        end
    end

    reg d_hready_mux;
    reg d_hresp_mux;
    always @(*) begin
        case (d_dph_sel)
            DSEL_BOOT: begin
                d_hrdata     = db_boot_hrdata;
                d_hready_mux = db_boot_hreadyout;
                d_hresp_mux  = db_boot_hresp;
            end
            DSEL_TIM: begin
                d_hrdata     = tim_hrdata;
                d_hready_mux = tim_hreadyout;
                d_hresp_mux  = tim_hresp;
            end
            DSEL_GPIO: begin
                d_hrdata     = gpio_hrdata;
                d_hready_mux = gpio_hreadyout;
                d_hresp_mux  = gpio_hresp;
            end
            DSEL_SPI: begin
                d_hrdata     = spi_hrdata;
                d_hready_mux = spi_hreadyout;
                d_hresp_mux  = spi_hresp;
            end
            DSEL_AUD_CTRL: begin
                d_hrdata     = aud_ctrl_hrdata;
                d_hready_mux = aud_ctrl_hreadyout;
                d_hresp_mux  = aud_ctrl_hresp;
            end
            DSEL_AUD_I2S: begin
                d_hrdata     = aud_i2s_hrdata;
                d_hready_mux = aud_i2s_hreadyout;
                d_hresp_mux  = aud_i2s_hresp;
            end
            DSEL_ETH: begin
                d_hrdata     = eth_hrdata;
                d_hready_mux = eth_hreadyout;
                d_hresp_mux  = eth_hresp;
            end
            DSEL_VGA: begin
                d_hrdata     = vga_hrdata;
                d_hready_mux = vga_hreadyout;
                d_hresp_mux  = vga_hresp;
            end
            DSEL_CRYPTO: begin
                d_hrdata     = crypto_hrdata;
                d_hready_mux = crypto_hreadyout;
                d_hresp_mux  = crypto_hresp;
            end
            DSEL_USB: begin
                d_hrdata     = usb_hrdata;
                d_hready_mux = usb_hreadyout;
                d_hresp_mux  = usb_hresp;
            end
            DSEL_SCRATCH: begin
                d_hrdata     = scratch_hrdata;
                d_hready_mux = scratch_hreadyout;
                d_hresp_mux  = scratch_hresp;
            end
            DSEL_DC: begin
                d_hrdata     = dc_hrdata;
                d_hready_mux = dc_hreadyout;
                d_hresp_mux  = dc_hresp;
            end
            DSEL_ERR: begin
                d_hrdata     = 32'd0;
                d_hready_mux = 1'b1;
                d_hresp_mux  = 1'b1;
            end
            default: begin
                d_hrdata     = 32'd0;
                d_hready_mux = 1'b1;
                d_hresp_mux  = 1'b0;
            end
        endcase
    end
    assign d_hready = d_hready_mux;
    assign d_hresp  = d_hresp_mux;

    // -------------------------------------------------------------------------
    // Memory Bus Arbiter (Audio DMA > VGA DMA > D-Cache > I-Cache; locks full txn)
    // -------------------------------------------------------------------------
    localparam [2:0]
        ARB_IDLE = 3'd0,
        ARB_DC   = 3'd1,
        ARB_IC   = 3'd2,
        ARB_AUD  = 3'd3,
        ARB_VGA  = 3'd4;

    reg [2:0] arb_state = ARB_IDLE;
    reg       arb_wait_ack = 1'b0;
    reg [1:0] arb_beats_rem = 2'd0;
    reg       arb_is_write = 1'b0;

    wire aud_grant = (arb_state == ARB_AUD) || (arb_state == ARB_IDLE && aud_mem_req);
    wire vga_grant = (arb_state == ARB_VGA) || (arb_state == ARB_IDLE && !aud_mem_req && vga_mem_req);
    wire dc_grant  = (arb_state == ARB_DC)  || (arb_state == ARB_IDLE && !aud_mem_req && !vga_mem_req && dc_mem_req);
    wire ic_grant  = (arb_state == ARB_IC)  || (arb_state == ARB_IDLE && !aud_mem_req && !vga_mem_req && !dc_mem_req && ic_mem_req);

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            arb_state     <= ARB_IDLE;
            arb_wait_ack  <= 1'b0;
            arb_beats_rem <= 2'd0;
            arb_is_write  <= 1'b0;
        end else begin
            case (arb_state)
                ARB_IDLE: begin
                    if (aud_mem_req) begin
                        arb_state     <= ARB_AUD;
                        arb_is_write  <= aud_mem_we;
                        arb_wait_ack  <= !mem_ready;
                        arb_beats_rem <= aud_mem_burst ? 2'd3 : 2'd0;
                        if (aud_mem_we && mem_ready)
                            arb_state <= ARB_IDLE;
                        else if (!aud_mem_we && mem_rvalid && !aud_mem_burst)
                            arb_state <= ARB_IDLE;
                        else if (!aud_mem_we && mem_rvalid && aud_mem_burst)
                            arb_beats_rem <= 2'd2;
                    end else if (vga_mem_req) begin
                        arb_state     <= ARB_VGA;
                        arb_is_write  <= vga_mem_we;
                        arb_wait_ack  <= !mem_ready;
                        arb_beats_rem <= vga_mem_burst ? 2'd3 : 2'd0;
                        if (vga_mem_we && mem_ready)
                            arb_state <= ARB_IDLE;
                        else if (!vga_mem_we && mem_rvalid && !vga_mem_burst)
                            arb_state <= ARB_IDLE;
                        else if (!vga_mem_we && mem_rvalid && vga_mem_burst)
                            arb_beats_rem <= 2'd2;
                    end else if (dc_mem_req) begin
                        if (dc_mem_we && mem_ready) begin
                            arb_state <= ARB_IDLE;
                        end else if (dc_mem_we) begin
                            arb_state     <= ARB_DC;
                            arb_is_write  <= 1'b1;
                            arb_wait_ack  <= 1'b1;
                            arb_beats_rem <= 2'd0;
                        end else begin
                            arb_state     <= ARB_DC;
                            arb_is_write  <= 1'b0;
                            arb_wait_ack  <= !mem_ready;
                            arb_beats_rem <= dc_mem_burst ? 2'd3 : 2'd0;
                            if (mem_rvalid && !dc_mem_burst)
                                arb_state <= ARB_IDLE;
                            else if (mem_rvalid && dc_mem_burst)
                                arb_beats_rem <= 2'd2;
                        end
                    end else if (ic_mem_req) begin
                        arb_state     <= ARB_IC;
                        arb_is_write  <= 1'b0;
                        arb_wait_ack  <= !mem_ready;
                        arb_beats_rem <= ic_mem_burst ? 2'd3 : 2'd0;
                        if (mem_rvalid && ic_mem_burst)
                            arb_beats_rem <= 2'd2;
                    end
                end

                ARB_AUD, ARB_VGA, ARB_DC, ARB_IC: begin
                    if (arb_wait_ack && mem_ready)
                        arb_wait_ack <= 1'b0;
                    if (arb_is_write) begin
                        if (mem_ready)
                            arb_state <= ARB_IDLE;
                    end else if (mem_rvalid) begin
                        if (arb_beats_rem == 2'd0)
                            arb_state <= ARB_IDLE;
                        else
                            arb_beats_rem <= arb_beats_rem - 2'd1;
                    end
                end

                default: arb_state <= ARB_IDLE;
            endcase
        end
    end

    localparam integer PAD_W = (MEM_ADDR_W > 25) ? (MEM_ADDR_W - 25) : 0;
    wire [MEM_ADDR_W-1:2] aud_addr_ext = (MEM_ADDR_W > 25) ? {{(MEM_ADDR_W-25){1'b0}}, aud_mem_addr} : aud_mem_addr[MEM_ADDR_W-1:2];
    wire [MEM_ADDR_W-1:2] vga_addr_ext = (MEM_ADDR_W > 25) ? {{(MEM_ADDR_W-25){1'b0}}, vga_mem_addr} : vga_mem_addr[MEM_ADDR_W-1:2];

    assign mem_req   = aud_grant ? aud_mem_req   : (vga_grant ? vga_mem_req   : (dc_grant ? dc_mem_req   : (ic_grant ? ic_mem_req   : 1'b0)));
    assign mem_we    = aud_grant ? aud_mem_we    : (vga_grant ? vga_mem_we    : (dc_grant ? dc_mem_we    : 1'b0));
    assign mem_burst = aud_grant ? aud_mem_burst : (vga_grant ? vga_mem_burst : (dc_grant ? dc_mem_burst : (ic_grant ? ic_mem_burst : 1'b0)));
    assign mem_addr  = aud_grant ? aud_addr_ext  : (vga_grant ? vga_addr_ext  : (dc_grant ? dc_mem_addr  : ic_mem_addr));
    assign mem_wdata = aud_grant ? aud_mem_wdata : (vga_grant ? vga_mem_wdata : (dc_grant ? dc_mem_wdata : 32'd0));
    assign mem_wstrb = aud_grant ? aud_mem_wstrb : (vga_grant ? vga_mem_wstrb : (dc_grant ? dc_mem_wstrb : 4'b0000));

    assign aud_mem_rdata  = mem_rdata;
    assign aud_mem_rvalid = (arb_state == ARB_AUD || (arb_state == ARB_IDLE && aud_grant)) && mem_rvalid;
    assign aud_mem_ready  = aud_grant && mem_ready;

    assign vga_mem_rdata  = mem_rdata;
    assign vga_mem_rvalid = (arb_state == ARB_VGA || (arb_state == ARB_IDLE && vga_grant)) && mem_rvalid;
    assign vga_mem_ready  = vga_grant && mem_ready;

    assign dc_mem_rdata  = mem_rdata;
    assign dc_mem_rvalid = (arb_state == ARB_DC || (arb_state == ARB_IDLE && dc_grant)) && mem_rvalid;
    assign dc_mem_ready  = dc_grant && mem_ready;

    assign ic_mem_rdata  = mem_rdata;
    assign ic_mem_rvalid = (arb_state == ARB_IC || (arb_state == ARB_IDLE && ic_grant)) && mem_rvalid;
    assign ic_mem_ready  = ic_grant && mem_ready;

endmodule
