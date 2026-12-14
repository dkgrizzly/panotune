// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Optional 640x480@60Hz 4096/256xRGB888-Color Text + 256x256 RGB565 Sprite VGA Controller (TI THS8135)
// Uses 2x RAMB16 total: 1x dp_bram_512x32_cdc (ping-pong 80-cell text row + 128-word sprite line)
//                     + 1x dp_bram_8x32 (writable 128x16 8x16 font ROM)
//                     + distributed LUT-RAM 256x24 RGB888 text palette (0 extra RAMB16)
// Reads 80x30 32-bit text cells and optional 256x256 RGB565 sprite from LPDDR via burst DMA.

`timescale 1ns / 1ps

module vga_text_ctrl #(
    parameter integer PIX_DIV = 1
) (
    input  wire        clk,        // 25.0 MHz (G1) or 50.0 MHz (G2, PIX_DIV=2) SoC clock
    input  wire        rst_n,

    // AHB-Lite Slave (0x1000_6000 - 0x1000_7FFF: [12]=0 Regs, [12]=1 2KB Font)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    // Master DMA Read Interface (to AHB Interconnect ARB_VGA -> LPDDR)
    output reg         vga_mem_req,
    output wire        vga_mem_we,
    output wire        vga_mem_burst,
    output reg  [24:2] vga_mem_addr,
    output wire [31:0] vga_mem_wdata,
    output wire [3:0]  vga_mem_wstrb,
    input  wire [31:0] vga_mem_rdata,
    input  wire        vga_mem_rvalid,
    input  wire        vga_mem_ready,

    output wire        vga_irq,

    // TI THS8135 Video DAC Outputs (vga_clk is driven inverted by ODDR2 at top)
    output reg         vga_hsync,
    output reg         vga_vsync,
    output reg         vga_blank_n,
    output reg  [7:0]  vga_r,
    output reg  [7:0]  vga_g,
    output reg  [7:0]  vga_b,

    // VGA DDC (I2C EDID 0x50, Open-Drain) & Optional G2 CH7301C Encoder I2C (0x75/0x76)
    inout  wire        vga_scl,
    inout  wire        vga_sda,
    inout  wire        enc_scl,
    inout  wire        enc_sda
`ifdef VERILATOR
    ,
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

    // 640x480@59.52Hz @ 25.000 MHz (800 x 525 total)
    localparam [9:0] H_ACTIVE = 10'd640;
    localparam [9:0] H_FP     = 10'd16;
    localparam [9:0] H_SYNC   = 10'd96;
    localparam [9:0] H_TOTAL  = 10'd800;

    localparam [9:0] V_ACTIVE = 10'd480;
    localparam [9:0] V_FP     = 10'd10;
    localparam [9:0] V_SYNC   = 10'd2;
    localparam [9:0] V_TOTAL  = 10'd525;

    // -------------------------------------------------------------------------
    // Configuration & Status Registers
    // -------------------------------------------------------------------------
    reg        cfg_en           = 1'b0;
    reg        cfg_blank        = 1'b0;
    reg        cfg_test_pat     = 1'b0;
    reg        cfg_vsync_irq_en = 1'b0;
    reg        cfg_pal_en       = 1'b0;
    reg        active_pal_en    = 1'b0;
    reg [1:0]  cfg_vu_style     = 2'd0;
    reg [1:0]  active_vu_style  = 2'd0;

    reg [24:4] cfg_fb_base      = 21'h0F_8000; // 0x00F8_0000 (LPDDR offset)
    reg [24:4] active_fb_base   = 21'h0F_8000;

    reg        cfg_spr_en       = 1'b0;
    reg        cfg_spr_2x       = 1'b0;
    reg [9:0]  cfg_spr_x        = 10'd24;
    reg [9:0]  cfg_spr_y        = 10'd80;
    reg [24:4] cfg_spr_base     = 21'h0F_A000; // 0x00FA_0000 (LPDDR offset)

    reg        active_spr_en    = 1'b0;
    reg        active_spr_2x    = 1'b0;
    reg [9:0]  active_spr_x     = 10'd24;
    reg [9:0]  active_spr_y     = 10'd80;
    reg [24:4] active_spr_base  = 21'h0F_A000;

    reg [6:0]  cursor_col       = 7'd0;
    reg [4:0]  cursor_row       = 5'd0;
    reg        cursor_en        = 1'b0;

    reg        ddc_scl_oe_n     = 1'b1;
    reg        ddc_sda_oe_n     = 1'b1;
    reg [1:0]  ddc_scl_sync     = 2'b11;
    reg [1:0]  ddc_sda_sync     = 2'b11;
    reg        enc_scl_oe_n     = 1'b1;
    reg        enc_sda_oe_n     = 1'b1;
    reg [1:0]  enc_scl_sync     = 2'b11;
    reg [1:0]  enc_sda_sync     = 2'b11;

    reg        irq_vblank       = 1'b0;
    reg        dma_overrun      = 1'b0;
    reg [7:0]  frame_cnt        = 8'd0;

    // Open-drain DDC & CH7301C Encoder I2C pads
`ifdef VERILATOR
    assign sim_vga_scl_oe_n = ddc_scl_oe_n;
    assign sim_vga_sda_oe_n = ddc_sda_oe_n;
    assign sim_enc_scl_oe_n = enc_scl_oe_n;
    assign sim_enc_sda_oe_n = enc_sda_oe_n;
    wire scl_in_raw     = sim_vga_scl_i;
    wire sda_in_raw     = sim_vga_sda_i;
    wire enc_scl_in_raw = sim_enc_scl_i;
    wire enc_sda_in_raw = sim_enc_sda_i;
    wire ddc_unused     = vga_scl ^ vga_sda ^ enc_scl ^ enc_sda;
`else
    assign vga_scl      = ddc_scl_oe_n ? 1'bz : 1'b0;
    assign vga_sda      = ddc_sda_oe_n ? 1'bz : 1'b0;
    assign enc_scl      = enc_scl_oe_n ? 1'bz : 1'b0;
    assign enc_sda      = enc_sda_oe_n ? 1'bz : 1'b0;
    wire scl_in_raw     = vga_scl;
    wire sda_in_raw     = vga_sda;
    wire enc_scl_in_raw = enc_scl;
    wire enc_sda_in_raw = enc_sda;
`endif

    // -------------------------------------------------------------------------
    // Video Timing Counters (held at (0, 522) in headless sleep mode)
    // -------------------------------------------------------------------------
    reg [9:0] h_cnt = 10'd0;
    reg [9:0] v_cnt = 10'd522;

    wire [9:0] v_next = (v_cnt == (V_TOTAL - 10'd1)) ? 10'd0 : (v_cnt + 10'd1);

    // -------------------------------------------------------------------------
    // AHB-Lite Slave Data Phase
    // -------------------------------------------------------------------------
    reg        dph_act       = 1'b0;
    reg        dph_wr        = 1'b0;
    reg        dph_font      = 1'b0;
    reg        dph_pal       = 1'b0;
    reg [12:2] dph_addr      = 11'd0;
    reg        font_rd_valid = 1'b0;

    wire font_rd_pend = dph_act && dph_font && !dph_wr && !font_rd_valid;
    assign hreadyout  = !font_rd_pend;
    assign hresp      = 1'b0;
    assign vga_irq    = cfg_vsync_irq_en && irq_vblank;

    wire       font_b_en   = dph_act && dph_font && (dph_wr || !font_rd_valid);
    wire       font_b_we   = dph_act && dph_font && dph_wr;
    wire [31:0] font_b_dout;

    // -------------------------------------------------------------------------
    // BRAM #1: 512 x 32-bit Shared Ping-Pong Row & Sprite Line Buffer (1x RAMB16_S36_S36)
    // Port A = DMA Write: addr[7]=0 text row (bank=row[0], 0..79), addr[7]=1 sprite line (0..127)
    // Port B = Time-Multiplexed Read: odd h_cnt -> text cell, even h_cnt -> sprite RGB565 pair
    // -------------------------------------------------------------------------
    reg         row_wr_en   = 1'b0;
    reg  [8:0]  row_wr_addr = 9'd0;
    reg  [31:0] row_wr_data = 32'd0;

    reg       pix_phase = 1'b0;
    wire      pix_ce    = (PIX_DIV == 1) || !pix_phase;

    wire        pre_line   = (h_cnt >= 10'd797);
    wire [9:0]  scan_v     = pre_line ? v_next : v_cnt;
    wire        row_rd_en  = pix_ce && cfg_en && !cfg_blank && !cfg_test_pat && (scan_v < V_ACTIVE) &&
                             ((h_cnt == 10'd797) || (h_cnt < 10'd632 && h_cnt[2:0] == 3'd5));
    wire [6:0]  row_rd_col = (h_cnt == 10'd797) ? 7'd0 : (h_cnt[9:3] + 7'd1);
    wire [8:0]  row_rd_addr = {scan_v[4], 1'b0, row_rd_col};

    wire [9:0]  spr_h_pre  = (h_cnt == 10'd798) ? 10'd0 : (h_cnt + 10'd2);
    wire        spr_v_pre  = active_spr_en && !cfg_blank && !cfg_test_pat &&
                             (scan_v < V_ACTIVE) &&
                             (scan_v >= active_spr_y) && (scan_v < (active_spr_y + 10'd256));
    wire        spr_rd_en  = pix_ce && cfg_en && !h_cnt[0] && spr_v_pre &&
                             ((h_cnt < 10'd638) || (h_cnt == 10'd798)) &&
                             (spr_h_pre >= active_spr_x) && (spr_h_pre < (active_spr_x + 10'd256));
    wire [9:0]  spr_rd_dy_w = scan_v - active_spr_y;
    wire [9:0]  spr_rd_dx_w = spr_h_pre - active_spr_x;
    wire        spr_rd_bank = active_spr_2x ? spr_rd_dy_w[1] : spr_rd_dy_w[0];
    wire [6:0]  spr_rd_widx = active_spr_2x ? {1'b0, spr_rd_dx_w[7:2]} : spr_rd_dx_w[7:1];
    wire [8:0]  spr_rd_addr = {spr_rd_bank, 1'b1, spr_rd_widx};

    wire        bram_b_en   = row_rd_en || spr_rd_en;
    wire [8:0]  bram_b_addr = spr_rd_en ? spr_rd_addr : row_rd_addr;
    wire [31:0] row_rd_data;

    dp_bram_512x32_cdc u_row_bram (
        .wr_clk  (clk),
        .wr_en   (row_wr_en),
        .wr_addr (row_wr_addr),
        .wr_data (row_wr_data),
        .rd_clk  (clk),
        .rd_en   (bram_b_en),
        .rd_addr (bram_b_addr),
        .rd_data (row_rd_data)
    );

    // -------------------------------------------------------------------------
    // BRAM #2: 2048 x 8 / 512 x 32 Writable 8x16 Font ROM (1x RAMB16_S9_S36)
    // Port A = 8-bit Glyph Row Read, Port B = AHB 32-bit R/W
    // -------------------------------------------------------------------------
    wire        font_rd_en   = pix_ce && cfg_en && !cfg_blank && !cfg_test_pat && (scan_v < V_ACTIVE) &&
                               ((h_cnt == 10'd798) || (h_cnt < 10'd632 && h_cnt[2:0] == 3'd6));
    wire [10:0] font_rd_addr = {row_rd_data[6:0], scan_v[3:0]};
    wire [7:0]  font_rd_data;

    dp_bram_8x32 u_font_bram (
        .clk_a  (clk),
        .en_a   (font_rd_en),
        .we_a   (1'b0),
        .addr_a (font_rd_addr),
        .din_a  (8'd0),
        .dout_a (font_rd_data),
        .clk_b  (clk),
        .en_b   (font_b_en),
        .we_b   (font_b_we),
        .addr_b (dph_addr[10:2]),
        .din_b  (hwdata),
        .dout_b (font_b_dout)
    );

    // -------------------------------------------------------------------------
    // Unified Text Row + 256x256 RGB565 Sprite Line Prefetch DMA FSM
    // -------------------------------------------------------------------------
    localparam [1:0]
        DMA_IDLE  = 2'd0,
        DMA_ADDR  = 2'd1,
        DMA_BEATS = 2'd2;

    reg [1:0]  dma_st         = DMA_IDLE;
    reg        dma_is_spr     = 1'b0;
    reg [1:0]  dma_beat_cnt   = 2'd0;

    reg        row_pend       = 1'b0;
    reg [4:0]  row_dma_row    = 5'd0;
    reg [4:0]  row_burst_i    = 5'd0;
    reg [22:0] row_cur_word   = 23'd0;

    reg        spr_pend       = 1'b0;
    reg        spr_dma_bank   = 1'b0;
    reg [4:0]  spr_burst_i    = 5'd0;
    reg [4:0]  spr_burst_last = 5'd31;
    reg [22:0] spr_cur_word   = 23'd0;

    wire dma_busy = (dma_st != DMA_IDLE) || row_pend || spr_pend;
    assign vga_mem_we    = 1'b0;
    assign vga_mem_burst = 1'b1;
    assign vga_mem_wdata = 32'd0;
    assign vga_mem_wstrb = 4'b0000;

    wire row_trig_v0 = cfg_en && !cfg_blank && !cfg_test_pat && (v_cnt == 10'd523) && (h_cnt == 10'd0);
    wire row_trig_vn = cfg_en && !cfg_blank && !cfg_test_pat && (v_cnt < 10'd464) && (v_cnt[3:0] == 4'd0) && (h_cnt == 10'd0);
    wire row_trig    = row_trig_v0 || row_trig_vn;
    wire [4:0] next_dma_row = row_trig_v0 ? 5'd0 : (v_cnt[8:4] + 5'd1);

    // next_dma_row * 80 words = {next_dma_row, 6'd0} + {next_dma_row, 4'd0}
    wire [22:0] trig_row_word = {active_fb_base, 2'b00} + {12'd0, next_dma_row, 6'd0} + {14'd0, next_dma_row, 4'd0};

    wire        spr_in_vnext   = (v_next >= active_spr_y) && (v_next < (active_spr_y + 10'd256));
    wire [9:0]  spr_pre_line_w = v_next - active_spr_y;
    wire        spr_trig       = cfg_en && active_spr_en && !cfg_blank && !cfg_test_pat &&
                                 (h_cnt == 10'd0) && spr_in_vnext && (!active_spr_2x || !spr_pre_line_w[0]);
    wire [22:0] trig_spr_word  = active_spr_2x
                                 ? ({active_spr_base, 2'b00} + {10'd0, spr_pre_line_w[7:1], 6'd0})
                                 : ({active_spr_base, 2'b00} + {8'd0,  spr_pre_line_w[7:0], 7'd0});
    wire        trig_spr_bank  = active_spr_2x ? spr_pre_line_w[1] : spr_pre_line_w[0];

    // -------------------------------------------------------------------------
    // Pixel Shift Pipeline, Sprite Overlay & Color Bar Generator
    // -------------------------------------------------------------------------
    reg [11:0] fg_pipe      = 12'd0;
    reg [11:0] bg_pipe      = 12'd0;
    reg        inv_pipe     = 1'b0;
    reg        vu_pipe      = 1'b0;
    reg [6:0]  col_pipe     = 7'd0;
    reg [4:0]  row_pipe     = 5'd0;
    reg [2:0]  scan_pipe    = 3'd0;

    reg        spr_rd_d1    = 1'b0;
    reg [31:0] spr_word     = 32'd0;

    reg [7:0]  pix_sh       = 8'd0;
    reg [11:0] cur_fg       = 12'd0;
    reg [11:0] cur_bg       = 12'd0;
    reg        cur_inv      = 1'b0;
    reg        cur_vu       = 1'b0;
    reg        cur_hit      = 1'b0;

    // Divider-free 16-step ramp counter across 640 pixels (40 pixels per step)
    reg [5:0]  bar_sub_cnt  = 6'd0;
    reg [3:0]  bar_step     = 4'd0;

    wire pix_bit    = pix_sh[7] ^ cur_inv ^ cur_hit;
    wire vu_col_mask = (h_cnt[2:0] == 3'd0) || (h_cnt[2:0] == 3'd3) ||
                       (h_cnt[2:0] == 3'd4) || (h_cnt[2:0] == 3'd7);
    wire vu_row_m2   = (v_cnt[2:0] == 3'd0) || (v_cnt[2:0] == 3'd3) ||
                       (v_cnt[2:0] == 3'd4) || (v_cnt[2:0] == 3'd7);
    wire vu_row_m3   = (v_cnt[2:0] == 3'd0) || (v_cnt[2:0] == 3'd1) ||
                       (v_cnt[2:0] == 3'd6) || (v_cnt[2:0] == 3'd7);
    wire vu_force_c0 = cur_vu && (
        ((active_vu_style == 2'd1) && vu_col_mask) ||
        ((active_vu_style == 2'd2) && (vu_col_mask || vu_row_m2)) ||
        ((active_vu_style == 2'd3) && vu_row_m3)
    );
    wire [11:0] cell_rgb444 = vu_force_c0 ? cur_bg : (pix_bit ? cur_fg : cur_bg);

    (* ram_style = "distributed" *) reg [23:0] pal_ram [0:255];
    always @(posedge clk) begin
        if (dph_act && dph_pal && dph_wr)
            pal_ram[dph_addr[9:2]] <= hwdata[23:0];
    end
    wire [23:0] pal_ahb_rdata = pal_ram[dph_addr[9:2]];
    wire [7:0]  cell_pal_idx  = vu_force_c0 ? 8'd0 : (pix_bit ? cur_fg[7:0] : cur_bg[7:0]);
    wire [23:0] cell_pal_rgb  = pal_ram[cell_pal_idx];
    wire [23:0] cell_rgb888   = active_pal_en
                                ? cell_pal_rgb
                                : {cell_rgb444[11:8], cell_rgb444[11:8],
                                   cell_rgb444[7:4],  cell_rgb444[7:4],
                                   cell_rgb444[3:0],  cell_rgb444[3:0]};

    wire        spr_h_act   = active_spr_en && !cfg_blank && !cfg_test_pat &&
                              (v_cnt < V_ACTIVE) && (h_cnt < H_ACTIVE) &&
                              (v_cnt >= active_spr_y) && (v_cnt < (active_spr_y + 10'd256)) &&
                              (h_cnt >= active_spr_x) && (h_cnt < (active_spr_x + 10'd256));
    wire [9:0]  spr_dx_w    = h_cnt - active_spr_x;
    wire        spr_hi_half = active_spr_2x ? spr_dx_w[1] : spr_dx_w[0];
    wire [15:0] spr_rgb565  = spr_hi_half ? spr_word[31:16] : spr_word[15:0];
    wire [7:0]  spr_r8      = {spr_rgb565[15:11], spr_rgb565[15:13]};
    wire [7:0]  spr_g8      = {spr_rgb565[10:5],  spr_rgb565[10:9]};
    wire [7:0]  spr_b8      = {spr_rgb565[4:0],   spr_rgb565[4:2]};

    reg [11:0] pat_rgb444;
    always @(*) begin
        if (v_cnt < 10'd360) begin
            if      (h_cnt < 10'd80)  pat_rgb444 = 12'hFFF; // White
            else if (h_cnt < 10'd160) pat_rgb444 = 12'hFF0; // Yellow
            else if (h_cnt < 10'd240) pat_rgb444 = 12'h0FF; // Cyan
            else if (h_cnt < 10'd320) pat_rgb444 = 12'h0F0; // Green
            else if (h_cnt < 10'd400) pat_rgb444 = 12'hF0F; // Magenta
            else if (h_cnt < 10'd480) pat_rgb444 = 12'hF00; // Red
            else if (h_cnt < 10'd560) pat_rgb444 = 12'h00F; // Blue
            else                      pat_rgb444 = 12'h000; // Black
        end else if (v_cnt < 10'd400) begin
            pat_rgb444 = {bar_step, 4'h0, 4'h0}; // Red 16-step ramp
        end else if (v_cnt < 10'd440) begin
            pat_rgb444 = {4'h0, bar_step, 4'h0}; // Green 16-step ramp
        end else begin
            pat_rgb444 = {4'h0, 4'h0, bar_step}; // Blue 16-step ramp (checks vga_b[2:1])
        end
    end

    wire [23:0] pat_rgb888 = {pat_rgb444[11:8], pat_rgb444[11:8],
                              pat_rgb444[7:4],  pat_rgb444[7:4],
                              pat_rgb444[3:0],  pat_rgb444[3:0]};
    wire [23:0] out_rgb888 = cfg_test_pat ? pat_rgb888 : cell_rgb888;

    // AHB Register Read Mux
    wire in_vblank = !cfg_en || (v_cnt >= V_ACTIVE);
    always @(*) begin
        if (dph_font) begin
            hrdata = font_b_dout;
        end else if (dph_pal) begin
            hrdata = {8'd0, pal_ahb_rdata};
        end else begin
            case (dph_addr[5:2])
                4'h0: hrdata = {27'd0, cfg_pal_en, cfg_vsync_irq_en, cfg_test_pat, cfg_blank, cfg_en};
                4'h1: hrdata = {frame_cnt, 8'd30, 8'd80, 4'd0, dma_overrun, dma_busy, in_vblank, irq_vblank};
                4'h2: hrdata = {7'd0, cfg_fb_base, 4'd0};
                4'h3: hrdata = {15'd0, cursor_en, 3'd0, cursor_row, 1'b0, cursor_col};
                4'h4: hrdata = {20'd0, enc_sda_sync[1], enc_scl_sync[1], ddc_sda_sync[1], ddc_scl_sync[1],
                                4'd0, enc_sda_oe_n, enc_scl_oe_n, ddc_sda_oe_n, ddc_scl_oe_n};
                4'h5: hrdata = {6'd0, v_cnt, 6'd0, h_cnt};
                4'h6: hrdata = {30'd0, cfg_spr_2x, cfg_spr_en};
                4'h7: hrdata = {6'd0, cfg_spr_y, 6'd0, cfg_spr_x};
                4'h8: hrdata = {7'd0, cfg_spr_base, 4'd0};
                4'h9: hrdata = {30'd0, cfg_vu_style};
                default: hrdata = 32'd0;
            endcase
        end
    end

    // -------------------------------------------------------------------------
    // Main Synchronous Logic
    // -------------------------------------------------------------------------
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            cfg_en           <= 1'b0;
            cfg_blank        <= 1'b0;
            cfg_test_pat     <= 1'b0;
            cfg_vsync_irq_en <= 1'b0;
            cfg_pal_en       <= 1'b0;
            active_pal_en    <= 1'b0;
            cfg_vu_style     <= 2'd0;
            active_vu_style  <= 2'd0;
            cfg_fb_base      <= 21'h0F_8000;
            active_fb_base   <= 21'h0F_8000;
            cfg_spr_en       <= 1'b0;
            cfg_spr_2x       <= 1'b0;
            cfg_spr_x        <= 10'd24;
            cfg_spr_y        <= 10'd80;
            cfg_spr_base     <= 21'h0F_A000;
            active_spr_en    <= 1'b0;
            active_spr_2x    <= 1'b0;
            active_spr_x     <= 10'd24;
            active_spr_y     <= 10'd80;
            active_spr_base  <= 21'h0F_A000;
            cursor_col       <= 7'd0;
            cursor_row       <= 5'd0;
            cursor_en        <= 1'b0;
            ddc_scl_oe_n     <= 1'b1;
            ddc_sda_oe_n     <= 1'b1;
            ddc_scl_sync     <= 2'b11;
            ddc_sda_sync     <= 2'b11;
            enc_scl_oe_n     <= 1'b1;
            enc_sda_oe_n     <= 1'b1;
            enc_scl_sync     <= 2'b11;
            enc_sda_sync     <= 2'b11;
            pix_phase        <= 1'b0;
            irq_vblank       <= 1'b0;
            dma_overrun      <= 1'b0;
            frame_cnt        <= 8'd0;

            h_cnt            <= 10'd0;
            v_cnt            <= 10'd522;

            dph_act          <= 1'b0;
            dph_wr           <= 1'b0;
            dph_font         <= 1'b0;
            dph_pal          <= 1'b0;
            dph_addr         <= 11'd0;
            font_rd_valid    <= 1'b0;

            row_wr_en        <= 1'b0;
            row_wr_addr      <= 9'd0;
            row_wr_data      <= 32'd0;

            dma_st           <= DMA_IDLE;
            dma_is_spr       <= 1'b0;
            dma_beat_cnt     <= 2'd0;
            row_pend         <= 1'b0;
            row_dma_row      <= 5'd0;
            row_burst_i      <= 5'd0;
            row_cur_word     <= 23'd0;
            spr_pend         <= 1'b0;
            spr_dma_bank     <= 1'b0;
            spr_burst_i      <= 5'd0;
            spr_burst_last   <= 5'd31;
            spr_cur_word     <= 23'd0;
            vga_mem_req      <= 1'b0;
            vga_mem_addr     <= 23'd0;

            fg_pipe          <= 12'd0;
            bg_pipe          <= 12'd0;
            inv_pipe         <= 1'b0;
            vu_pipe          <= 1'b0;
            col_pipe         <= 7'd0;
            row_pipe         <= 5'd0;
            scan_pipe        <= 3'd0;
            spr_rd_d1        <= 1'b0;
            spr_word         <= 32'd0;
            pix_sh           <= 8'd0;
            cur_fg           <= 12'd0;
            cur_bg           <= 12'd0;
            cur_inv          <= 1'b0;
            cur_vu           <= 1'b0;
            cur_hit          <= 1'b0;
            bar_sub_cnt      <= 6'd0;
            bar_step         <= 4'd0;

            vga_hsync        <= 1'b0;
            vga_vsync        <= 1'b0;
            vga_blank_n      <= 1'b0;
            vga_r            <= 8'd0;
            vga_g            <= 8'd0;
            vga_b            <= 8'd0;
        end else begin
            ddc_scl_sync <= {ddc_scl_sync[0], scl_in_raw};
            ddc_sda_sync <= {ddc_sda_sync[0], sda_in_raw};
            enc_scl_sync <= {enc_scl_sync[0], enc_scl_in_raw};
            enc_sda_sync <= {enc_sda_sync[0], enc_sda_in_raw};
            row_wr_en    <= 1'b0;

            // AHB-Lite Slave Handling
            if (dph_act && dph_font && !dph_wr && !font_rd_valid)
                font_rd_valid <= 1'b1;

            if (dph_act && !dph_font && !dph_pal && dph_wr) begin
                case (dph_addr[5:2])
                    4'h0: begin
                        cfg_en           <= hwdata[0];
                        cfg_blank        <= hwdata[1];
                        cfg_test_pat     <= hwdata[2];
                        cfg_vsync_irq_en <= hwdata[3];
                        cfg_pal_en       <= hwdata[4];
                    end
                    4'h1: begin
                        if (hwdata[0]) irq_vblank  <= 1'b0;
                        if (hwdata[3]) dma_overrun <= 1'b0;
                    end
                    4'h2: cfg_fb_base <= hwdata[24:4];
                    4'h3: begin
                        cursor_col <= hwdata[6:0];
                        cursor_row <= hwdata[12:8];
                        cursor_en  <= hwdata[16];
                    end
                    4'h4: begin
                        ddc_scl_oe_n <= hwdata[0];
                        ddc_sda_oe_n <= hwdata[1];
                        enc_scl_oe_n <= hwdata[2];
                        enc_sda_oe_n <= hwdata[3];
                    end
                    4'h6: begin
                        cfg_spr_en <= hwdata[0];
                        cfg_spr_2x <= hwdata[1];
                    end
                    4'h7: begin
                        cfg_spr_x <= {hwdata[9:1], 1'b0};
                        cfg_spr_y <= hwdata[25:16];
                    end
                    4'h8: cfg_spr_base <= hwdata[24:4];
                    4'h9: cfg_vu_style <= hwdata[1:0];
                    default: begin end
                endcase
            end

            if (hready_in && hreadyout) begin
                dph_act       <= hsel && htrans[1];
                dph_wr        <= hwrite;
                dph_font      <= haddr[12];
                dph_pal       <= !haddr[12] && (haddr[11:10] == 2'b01);
                dph_addr      <= haddr[12:2];
                font_rd_valid <= 1'b0;
            end

            // Timing, Scanline & Output Pipeline
            if (!cfg_en) begin
                pix_phase       <= 1'b0;
                h_cnt           <= 10'd0;
                v_cnt           <= 10'd522;
                active_fb_base  <= cfg_fb_base;
                active_spr_en   <= cfg_spr_en;
                active_spr_2x   <= cfg_spr_2x;
                active_spr_x    <= cfg_spr_x;
                active_spr_y    <= cfg_spr_y;
                active_spr_base <= cfg_spr_base;
                active_pal_en   <= cfg_pal_en;
                active_vu_style <= cfg_vu_style;
                bar_sub_cnt     <= 6'd0;
                bar_step        <= 4'd0;
                spr_rd_d1       <= 1'b0;
                vga_hsync       <= 1'b0;
                vga_vsync       <= 1'b0;
                vga_blank_n     <= 1'b0;
                vga_r           <= 8'd0;
                vga_g           <= 8'd0;
                vga_b           <= 8'd0;
                vga_mem_req     <= 1'b0;
                dma_st          <= DMA_IDLE;
                dma_is_spr      <= 1'b0;
                row_pend        <= 1'b0;
                spr_pend        <= 1'b0;
            end else begin
                pix_phase <= (PIX_DIV == 1) ? 1'b0 : ~pix_phase;

                if (pix_ce) begin
                if (h_cnt == (H_TOTAL - 10'd1)) begin
                    h_cnt <= 10'd0;
                    if (v_cnt == (V_TOTAL - 10'd1)) begin
                        v_cnt <= 10'd0;
                    end else begin
                        v_cnt <= v_cnt + 10'd1;
                        if (v_cnt == (V_ACTIVE - 10'd1)) begin
                            irq_vblank <= 1'b1;
                            frame_cnt  <= frame_cnt + 8'd1;
                        end
                    end
                end else begin
                    h_cnt <= h_cnt + 10'd1;
                end

                if (v_cnt == 10'd522 && h_cnt == 10'd0) begin
                    active_fb_base  <= cfg_fb_base;
                    active_spr_en   <= cfg_spr_en;
                    active_spr_2x   <= cfg_spr_2x;
                    active_spr_x    <= cfg_spr_x;
                    active_spr_y    <= cfg_spr_y;
                    active_spr_base <= cfg_spr_base;
                    active_pal_en   <= cfg_pal_en;
                    active_vu_style <= cfg_vu_style;
                end

                // Ramp counter for color bar mode (40 pixels per step = 16 steps)
                if (h_cnt >= H_ACTIVE) begin
                    bar_sub_cnt <= 6'd0;
                    bar_step    <= 4'd0;
                end else if (bar_sub_cnt == 6'd39) begin
                    bar_sub_cnt <= 6'd0;
                    bar_step    <= bar_step + 4'd1;
                end else begin
                    bar_sub_cnt <= bar_sub_cnt + 6'd1;
                end

                // Pipeline Stage 1 -> Stage 2 (font BRAM read launched alongside)
                if ((h_cnt == 10'd798) || (h_cnt < 10'd632 && h_cnt[2:0] == 3'd6)) begin
                    fg_pipe   <= row_rd_data[19:8];
                    bg_pipe   <= row_rd_data[31:20];
                    inv_pipe  <= row_rd_data[7];
                    vu_pipe   <= ((row_rd_data[6:0] >= 7'h01) && (row_rd_data[6:0] <= 7'h08)) ||
                                 ((row_rd_data[6:0] >= 7'h0D) && (row_rd_data[6:0] <= 7'h0F)) ||
                                 ((row_rd_data[6:0] >= 7'h1A) && (row_rd_data[6:0] <= 7'h1D));
                    col_pipe  <= (h_cnt == 10'd798) ? 7'd0 : (h_cnt[9:3] + 7'd1);
                    row_pipe  <= scan_v[8:4];
                    scan_pipe <= scan_v[3:1];
                end

                // Pipeline Stage 2 -> Shift Register Load / Shift
                if ((h_cnt == 10'd799) || (h_cnt < 10'd632 && h_cnt[2:0] == 3'd7)) begin
                    pix_sh  <= font_rd_data;
                    cur_fg  <= fg_pipe;
                    cur_bg  <= bg_pipe;
                    cur_inv <= inv_pipe;
                    cur_vu  <= vu_pipe;
                    cur_hit <= cursor_en && frame_cnt[4] && (scan_pipe == 3'd7) &&
                               (row_pipe == cursor_row) && (col_pipe == cursor_col);
                end else if (h_cnt < H_ACTIVE) begin
                    pix_sh <= {pix_sh[6:0], 1'b0};
                end

                // Sprite Port-B read capture (even h_cnt read -> odd h_cnt latch)
                spr_rd_d1 <= spr_rd_en;
                if (spr_rd_d1)
                    spr_word <= row_rd_data;

                // Registered Video DAC Signals
                vga_hsync   <= !((h_cnt >= (H_ACTIVE + H_FP)) &&
                                 (h_cnt <  (H_ACTIVE + H_FP + H_SYNC)));
                vga_vsync   <= !((v_cnt >= (V_ACTIVE + V_FP)) &&
                                 (v_cnt <  (V_ACTIVE + V_FP + V_SYNC)));
                vga_blank_n <= (h_cnt < H_ACTIVE) && (v_cnt < V_ACTIVE);

                if (!cfg_blank && (h_cnt < H_ACTIVE) && (v_cnt < V_ACTIVE)) begin
                    if (spr_h_act) begin
                        vga_r <= spr_r8;
                        vga_g <= spr_g8;
                        vga_b <= spr_b8;
                    end else begin
                        vga_r <= out_rgb888[23:16];
                        vga_g <= out_rgb888[15:8];
                        vga_b <= out_rgb888[7:0];
                    end
                end else begin
                    vga_r <= 8'd0;
                    vga_g <= 8'd0;
                    vga_b <= 8'd0;
                end

                // Unified Text Row + Sprite Line Prefetch DMA FSM (triggers on pixel-clock tick)
                if ((row_trig && row_pend) || (spr_trig && spr_pend))
                    dma_overrun <= 1'b1;

                if (row_trig) begin
                    row_pend     <= 1'b1;
                    row_dma_row  <= next_dma_row;
                    row_burst_i  <= 5'd0;
                    row_cur_word <= trig_row_word;
                end
                if (spr_trig) begin
                    spr_pend       <= 1'b1;
                    spr_dma_bank   <= trig_spr_bank;
                    spr_burst_i    <= 5'd0;
                    spr_burst_last <= active_spr_2x ? 5'd15 : 5'd31;
                    spr_cur_word   <= trig_spr_word;
                end
                end // if (pix_ce)

                case (dma_st)
                    DMA_IDLE: begin
                        vga_mem_req <= 1'b0;
                        if (spr_pend) begin
                            dma_is_spr   <= 1'b1;
                            dma_beat_cnt <= 2'd0;
                            vga_mem_addr <= spr_cur_word;
                            vga_mem_req  <= 1'b1;
                            dma_st       <= DMA_ADDR;
                        end else if (row_pend) begin
                            dma_is_spr   <= 1'b0;
                            dma_beat_cnt <= 2'd0;
                            vga_mem_addr <= row_cur_word;
                            vga_mem_req  <= 1'b1;
                            dma_st       <= DMA_ADDR;
                        end
                    end

                    DMA_ADDR: begin
                        if (vga_mem_rvalid) begin
                            vga_mem_req  <= 1'b0;
                            row_wr_en    <= 1'b1;
                            row_wr_addr  <= dma_is_spr
                                            ? {spr_dma_bank, 1'b1, spr_burst_i, 2'd0}
                                            : {row_dma_row[0], 1'b0, row_burst_i, 2'd0};
                            row_wr_data  <= vga_mem_rdata;
                            dma_beat_cnt <= 2'd1;
                            dma_st       <= DMA_BEATS;
                        end else if (vga_mem_ready) begin
                            vga_mem_req <= 1'b0;
                            dma_st      <= DMA_BEATS;
                        end
                    end

                    DMA_BEATS: begin
                        if (vga_mem_rvalid) begin
                            row_wr_en   <= 1'b1;
                            row_wr_addr <= dma_is_spr
                                           ? {spr_dma_bank, 1'b1, spr_burst_i, dma_beat_cnt}
                                           : {row_dma_row[0], 1'b0, row_burst_i, dma_beat_cnt};
                            row_wr_data <= vga_mem_rdata;
                            if (dma_beat_cnt == 2'd3) begin
                                if (dma_is_spr) begin
                                    if (spr_burst_i == spr_burst_last) begin
                                        spr_pend <= 1'b0;
                                        dma_st   <= DMA_IDLE;
                                    end else begin
                                        spr_burst_i  <= spr_burst_i + 5'd1;
                                        spr_cur_word <= spr_cur_word + 23'd4;
                                        if (h_cnt >= 10'd420) begin
                                            dma_beat_cnt <= 2'd0;
                                            vga_mem_addr <= spr_cur_word + 23'd4;
                                            vga_mem_req  <= 1'b1;
                                            dma_st       <= DMA_ADDR;
                                        end else begin
                                            dma_st <= DMA_IDLE;
                                        end
                                    end
                                end else begin
                                    if (row_burst_i == 5'd19)
                                        row_pend <= 1'b0;
                                    else begin
                                        row_burst_i  <= row_burst_i + 5'd1;
                                        row_cur_word <= row_cur_word + 23'd4;
                                    end
                                    dma_st <= DMA_IDLE;
                                end
                            end else begin
                                dma_beat_cnt <= dma_beat_cnt + 2'd1;
                            end
                        end
                    end

                    default: dma_st <= DMA_IDLE;
                endcase
            end
        end
    end

endmodule
