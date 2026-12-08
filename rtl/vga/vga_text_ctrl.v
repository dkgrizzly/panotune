// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Optional Text-Only 640x480@60Hz 4096-Color VGA Controller (TI THS8135)
// Uses 2x RAMB16 total: 1x dp_bram_512x32_cdc (ping-pong 2x80-cell row buffer)
//                     + 1x dp_bram_8x32 (writable 128x16 8x16 font ROM)
// Reads 80x30 32-bit attribute/glyph cells from 32 KB LPDDR framebuffer via burst DMA.

`timescale 1ns / 1ps

module vga_text_ctrl (
    input  wire        clk,        // 25.0 MHz SoC & pixel clock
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

    // VGA DDC (I2C EDID 0x50, Open-Drain)
    inout  wire        vga_scl,
    inout  wire        vga_sda
`ifdef VERILATOR
    ,
    input  wire        sim_vga_scl_i,
    output wire        sim_vga_scl_oe_n,
    input  wire        sim_vga_sda_i,
    output wire        sim_vga_sda_oe_n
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

    reg [24:4] cfg_fb_base      = 21'h0F_8000; // 0x00F8_0000 (LPDDR offset)
    reg [24:4] active_fb_base   = 21'h0F_8000;

    reg [6:0]  cursor_col       = 7'd0;
    reg [4:0]  cursor_row       = 5'd0;
    reg        cursor_en        = 1'b0;

    reg        ddc_scl_oe_n     = 1'b1;
    reg        ddc_sda_oe_n     = 1'b1;
    reg [1:0]  ddc_scl_sync     = 2'b11;
    reg [1:0]  ddc_sda_sync     = 2'b11;

    reg        irq_vblank       = 1'b0;
    reg        dma_overrun      = 1'b0;
    reg [7:0]  frame_cnt        = 8'd0;

    // Open-drain DDC pads
`ifdef VERILATOR
    assign sim_vga_scl_oe_n = ddc_scl_oe_n;
    assign sim_vga_sda_oe_n = ddc_sda_oe_n;
    wire scl_in_raw = sim_vga_scl_i;
    wire sda_in_raw = sim_vga_sda_i;
    wire ddc_unused = vga_scl ^ vga_sda;
`else
    assign vga_scl    = ddc_scl_oe_n ? 1'bz : 1'b0;
    assign vga_sda    = ddc_sda_oe_n ? 1'bz : 1'b0;
    wire scl_in_raw   = vga_scl;
    wire sda_in_raw   = vga_sda;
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
    // BRAM #1: 512 x 32-bit Ping-Pong Row Buffer (1x RAMB16_S36_S36)
    // Port A = DMA Write (bank = fetch_row[0]), Port B = Pixel Read (scan_v[4])
    // -------------------------------------------------------------------------
    reg         row_wr_en   = 1'b0;
    reg  [8:0]  row_wr_addr = 9'd0;
    reg  [31:0] row_wr_data = 32'd0;

    wire        pre_line   = (h_cnt >= 10'd797);
    wire [9:0]  scan_v     = pre_line ? v_next : v_cnt;
    wire        row_rd_en  = cfg_en && !cfg_blank && !cfg_test_pat && (scan_v < V_ACTIVE) &&
                             ((h_cnt == 10'd797) || (h_cnt < 10'd632 && h_cnt[2:0] == 3'd5));
    wire [6:0]  row_rd_col = (h_cnt == 10'd797) ? 7'd0 : (h_cnt[9:3] + 7'd1);
    wire [8:0]  row_rd_addr = {scan_v[4], 1'b0, row_rd_col};
    wire [31:0] row_rd_data;

    dp_bram_512x32_cdc u_row_bram (
        .wr_clk  (clk),
        .wr_en   (row_wr_en),
        .wr_addr (row_wr_addr),
        .wr_data (row_wr_data),
        .rd_clk  (clk),
        .rd_en   (row_rd_en),
        .rd_addr (row_rd_addr),
        .rd_data (row_rd_data)
    );

    // -------------------------------------------------------------------------
    // BRAM #2: 2048 x 8 / 512 x 32 Writable 8x16 Font ROM (1x RAMB16_S9_S36)
    // Port A = 8-bit Glyph Row Read, Port B = AHB 32-bit R/W
    // -------------------------------------------------------------------------
    wire        font_rd_en   = cfg_en && !cfg_blank && !cfg_test_pat && (scan_v < V_ACTIVE) &&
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
    // Row Prefetch DMA FSM (20 x 4-word bursts = 80 cells per character row)
    // -------------------------------------------------------------------------
    localparam [1:0]
        DMA_IDLE  = 2'd0,
        DMA_ADDR  = 2'd1,
        DMA_BEATS = 2'd2;

    reg [1:0]  dma_st       = DMA_IDLE;
    reg [4:0]  dma_row      = 5'd0;
    reg [4:0]  dma_burst_i  = 5'd0;
    reg [1:0]  dma_beat_cnt = 2'd0;
    reg [22:0] dma_cur_word = 23'd0;

    wire dma_busy = (dma_st != DMA_IDLE);
    assign vga_mem_we    = 1'b0;
    assign vga_mem_burst = 1'b1;
    assign vga_mem_wdata = 32'd0;
    assign vga_mem_wstrb = 4'b0000;

    wire row_trig_v0 = cfg_en && !cfg_blank && !cfg_test_pat && (v_cnt == 10'd523) && (h_cnt == 10'd0);
    wire row_trig_vn = cfg_en && !cfg_blank && !cfg_test_pat && (v_cnt < 10'd464) && (v_cnt[3:0] == 4'd0) && (h_cnt == 10'd0);
    wire row_trig    = row_trig_v0 || row_trig_vn;
    wire [4:0] next_dma_row = row_trig_v0 ? 5'd0 : (v_cnt[8:4] + 5'd1);

    // next_dma_row * 80 words = {next_dma_row, 6'd0} + {next_dma_row, 4'd0}
    wire [22:0] trig_base_word = {active_fb_base, 2'b00} + {12'd0, next_dma_row, 6'd0} + {14'd0, next_dma_row, 4'd0};

    // -------------------------------------------------------------------------
    // Pixel Shift Pipeline & Color Bar Generator
    // -------------------------------------------------------------------------
    reg [11:0] fg_pipe      = 12'd0;
    reg [11:0] bg_pipe      = 12'd0;
    reg        inv_pipe     = 1'b0;
    reg [6:0]  col_pipe     = 7'd0;
    reg [4:0]  row_pipe     = 5'd0;
    reg [2:0]  scan_pipe    = 3'd0;

    reg [7:0]  pix_sh       = 8'd0;
    reg [11:0] cur_fg       = 12'd0;
    reg [11:0] cur_bg       = 12'd0;
    reg        cur_inv      = 1'b0;
    reg        cur_hit      = 1'b0;

    // Divider-free 16-step ramp counter across 640 pixels (40 pixels per step)
    reg [5:0]  bar_sub_cnt  = 6'd0;
    reg [3:0]  bar_step     = 4'd0;

    wire pix_bit    = pix_sh[7] ^ cur_inv ^ cur_hit;
    wire [11:0] cell_rgb444 = pix_bit ? cur_fg : cur_bg;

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

    wire [11:0] out_rgb444 = cfg_test_pat ? pat_rgb444 : cell_rgb444;

    // AHB Register Read Mux
    wire in_vblank = !cfg_en || (v_cnt >= V_ACTIVE);
    always @(*) begin
        if (dph_font) begin
            hrdata = font_b_dout;
        end else begin
            case (dph_addr[4:2])
                3'h0: hrdata = {28'd0, cfg_vsync_irq_en, cfg_test_pat, cfg_blank, cfg_en};
                3'h1: hrdata = {frame_cnt, 8'd30, 8'd80, 4'd0, dma_overrun, dma_busy, in_vblank, irq_vblank};
                3'h2: hrdata = {7'd0, cfg_fb_base, 4'd0};
                3'h3: hrdata = {15'd0, cursor_en, 3'd0, cursor_row, 1'b0, cursor_col};
                3'h4: hrdata = {22'd0, ddc_sda_sync[1], ddc_scl_sync[1], 6'd0, ddc_sda_oe_n, ddc_scl_oe_n};
                3'h5: hrdata = {6'd0, v_cnt, 6'd0, h_cnt};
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
            cfg_fb_base      <= 21'h0F_8000;
            active_fb_base   <= 21'h0F_8000;
            cursor_col       <= 7'd0;
            cursor_row       <= 5'd0;
            cursor_en        <= 1'b0;
            ddc_scl_oe_n     <= 1'b1;
            ddc_sda_oe_n     <= 1'b1;
            ddc_scl_sync     <= 2'b11;
            ddc_sda_sync     <= 2'b11;
            irq_vblank       <= 1'b0;
            dma_overrun      <= 1'b0;
            frame_cnt        <= 8'd0;

            h_cnt            <= 10'd0;
            v_cnt            <= 10'd522;

            dph_act          <= 1'b0;
            dph_wr           <= 1'b0;
            dph_font         <= 1'b0;
            dph_addr         <= 11'd0;
            font_rd_valid    <= 1'b0;

            row_wr_en        <= 1'b0;
            row_wr_addr      <= 9'd0;
            row_wr_data      <= 32'd0;

            dma_st           <= DMA_IDLE;
            dma_row          <= 5'd0;
            dma_burst_i      <= 5'd0;
            dma_beat_cnt     <= 2'd0;
            dma_cur_word     <= 23'd0;
            vga_mem_req      <= 1'b0;
            vga_mem_addr     <= 23'd0;

            fg_pipe          <= 12'd0;
            bg_pipe          <= 12'd0;
            inv_pipe         <= 1'b0;
            col_pipe         <= 7'd0;
            row_pipe         <= 5'd0;
            scan_pipe        <= 3'd0;
            pix_sh           <= 8'd0;
            cur_fg           <= 12'd0;
            cur_bg           <= 12'd0;
            cur_inv          <= 1'b0;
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
            row_wr_en    <= 1'b0;

            // AHB-Lite Slave Handling
            if (dph_act && dph_font && !dph_wr && !font_rd_valid)
                font_rd_valid <= 1'b1;

            if (dph_act && !dph_font && dph_wr) begin
                case (dph_addr[4:2])
                    3'h0: begin
                        cfg_en           <= hwdata[0];
                        cfg_blank        <= hwdata[1];
                        cfg_test_pat     <= hwdata[2];
                        cfg_vsync_irq_en <= hwdata[3];
                    end
                    3'h1: begin
                        if (hwdata[0]) irq_vblank  <= 1'b0;
                        if (hwdata[3]) dma_overrun <= 1'b0;
                    end
                    3'h2: cfg_fb_base <= hwdata[24:4];
                    3'h3: begin
                        cursor_col <= hwdata[6:0];
                        cursor_row <= hwdata[12:8];
                        cursor_en  <= hwdata[16];
                    end
                    3'h4: begin
                        ddc_scl_oe_n <= hwdata[0];
                        ddc_sda_oe_n <= hwdata[1];
                    end
                    default: begin end
                endcase
            end

            if (hready_in && hreadyout) begin
                dph_act       <= hsel && htrans[1];
                dph_wr        <= hwrite;
                dph_font      <= haddr[12];
                dph_addr      <= haddr[12:2];
                font_rd_valid <= 1'b0;
            end

            // Timing, Scanline & Output Pipeline
            if (!cfg_en) begin
                h_cnt          <= 10'd0;
                v_cnt          <= 10'd522;
                active_fb_base <= cfg_fb_base;
                bar_sub_cnt    <= 6'd0;
                bar_step       <= 4'd0;
                vga_hsync      <= 1'b0;
                vga_vsync      <= 1'b0;
                vga_blank_n    <= 1'b0;
                vga_r          <= 8'd0;
                vga_g          <= 8'd0;
                vga_b          <= 8'd0;
                vga_mem_req    <= 1'b0;
                dma_st         <= DMA_IDLE;
            end else begin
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

                if (v_cnt == 10'd522 && h_cnt == 10'd0)
                    active_fb_base <= cfg_fb_base;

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
                    cur_hit <= cursor_en && frame_cnt[4] && (scan_pipe == 3'd7) &&
                               (row_pipe == cursor_row) && (col_pipe == cursor_col);
                end else if (h_cnt < H_ACTIVE) begin
                    pix_sh <= {pix_sh[6:0], 1'b0};
                end

                // Registered Video DAC Signals
                vga_hsync   <= !((h_cnt >= (H_ACTIVE + H_FP)) &&
                                 (h_cnt <  (H_ACTIVE + H_FP + H_SYNC)));
                vga_vsync   <= !((v_cnt >= (V_ACTIVE + V_FP)) &&
                                 (v_cnt <  (V_ACTIVE + V_FP + V_SYNC)));
                vga_blank_n <= (h_cnt < H_ACTIVE) && (v_cnt < V_ACTIVE);

                if (!cfg_blank && (h_cnt < H_ACTIVE) && (v_cnt < V_ACTIVE)) begin
                    vga_r <= {out_rgb444[11:8], out_rgb444[11:8]};
                    vga_g <= {out_rgb444[7:4],  out_rgb444[7:4]};
                    vga_b <= {out_rgb444[3:0],  out_rgb444[3:0]};
                end else begin
                    vga_r <= 8'd0;
                    vga_g <= 8'd0;
                    vga_b <= 8'd0;
                end

                // Row Prefetch DMA FSM
                if (row_trig && dma_busy)
                    dma_overrun <= 1'b1;

                case (dma_st)
                    DMA_IDLE: begin
                        vga_mem_req <= 1'b0;
                        if (row_trig) begin
                            dma_row      <= next_dma_row;
                            dma_burst_i  <= 5'd0;
                            dma_beat_cnt <= 2'd0;
                            dma_cur_word <= trig_base_word;
                            vga_mem_addr <= trig_base_word;
                            vga_mem_req  <= 1'b1;
                            dma_st       <= DMA_ADDR;
                        end
                    end

                    DMA_ADDR: begin
                        if (vga_mem_rvalid) begin
                            vga_mem_req  <= 1'b0;
                            row_wr_en    <= 1'b1;
                            row_wr_addr  <= {dma_row[0], 1'b0, dma_burst_i, 2'd0};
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
                            row_wr_addr <= {dma_row[0], 1'b0, dma_burst_i, dma_beat_cnt};
                            row_wr_data <= vga_mem_rdata;
                            if (dma_beat_cnt == 2'd3) begin
                                if (dma_burst_i == 5'd19) begin
                                    dma_st <= DMA_IDLE;
                                end else begin
                                    dma_burst_i  <= dma_burst_i + 5'd1;
                                    dma_beat_cnt <= 2'd0;
                                    dma_cur_word <= dma_cur_word + 23'd4;
                                    vga_mem_addr <= dma_cur_word + 23'd4;
                                    vga_mem_req  <= 1'b1;
                                    dma_st       <= DMA_ADDR;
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
