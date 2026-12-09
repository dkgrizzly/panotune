// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Philips I2S TX + LPDDR Burst DMA + CDC BRAM FIFO + Peak VU + Micro-Slip (0x1000_4000)

`timescale 1ns / 1ps

module audio_i2s_dma (
    input  wire        clk,             // 25 MHz SoC bus clock
    input  wire        rst_n,

    // AHB-Lite Slave (4 KB @ 0x1000_4000)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    // Read-Only 4-Word Burst DMA Master on PanoTune Memory Bus
    output reg         aud_mem_req,
    output wire        aud_mem_we,
    output wire        aud_mem_burst,
    output wire [24:2] aud_mem_addr,
    output wire [31:0] aud_mem_wdata,
    output wire [3:0]  aud_mem_wstrb,
    input  wire [31:0] aud_mem_rdata,
    input  wire        aud_mem_rvalid,
    input  wire        aud_mem_ready,

    output wire        aud_irq,

    // Audio I2S TX / RX Interface (audio_mclk clock domain)
    input  wire        audio_mclk,
    output reg         audio_bclk,
    output reg         audio_daclrc,
    output reg         audio_dacdat,
    output wire        audio_adclrc,
    input  wire        audio_adcdat
);

    // -------------------------------------------------------------------------
    // Control, DMA & Status Registers (clk domain)
    // -------------------------------------------------------------------------
    reg        dph_act   = 1'b0;
    reg        dph_wr    = 1'b0;
    reg [5:2]  dph_addr  = 4'd0;

    reg        cfg_tx_en         = 1'b0;
    reg        cfg_dma_en        = 1'b0;
    reg        cfg_fmt_24b       = 1'b0;
    reg        cfg_rate_2x       = 1'b0;
    reg        cfg_mute          = 1'b0;
    reg        cfg_irq_half_en   = 1'b0;
    reg        cfg_irq_wrap_en   = 1'b0;
    reg        cfg_irq_und_en    = 1'b0;
    reg        cfg_mono_en       = 1'b0;
    reg        cfg_adc_en        = 1'b0;

    assign audio_adclrc = audio_daclrc;

    reg [24:4] dma_base          = 21'd0;
    reg [24:4] dma_len           = 21'd0;
    reg [24:4] dma_rd_off        = 21'd0;

    reg        irq_half          = 1'b0;
    reg        irq_wrap          = 1'b0;
    reg        irq_underrun      = 1'b0;

    assign aud_irq = (cfg_irq_half_en && irq_half) ||
                     (cfg_irq_wrap_en && irq_wrap) ||
                     (cfg_irq_und_en  && irq_underrun);

    reg [31:0] frames_played     = 32'd0;
    reg [31:0] underrun_cnt      = 32'd0;
    reg [15:0] peak_l            = 16'd0;
    reg [15:0] peak_r            = 16'd0;
    reg [15:0] peak_bass_l       = 16'd0;
    reg [15:0] peak_bass_r       = 16'd0;
    reg [15:0] peak_treb_l       = 16'd0;
    reg [15:0] peak_treb_r       = 16'd0;
    reg [15:0] slip_drop_cnt     = 16'd0;
    reg [15:0] slip_dup_cnt      = 16'd0;

    // -------------------------------------------------------------------------
    // Async 1024 x 32-bit (4 KB, 2 x RAMB16_S18_S18) CDC BRAM FIFO + Pointer Sync
    // -------------------------------------------------------------------------
    reg  [10:0] wr_ptr     = 11'd0;
    reg  [10:0] wr_gray_q  = 11'd0;
    reg  [10:0] rd_ptr     = 11'd0;
    reg  [10:0] rd_gray_q  = 11'd0;

    (* ASYNC_REG = "TRUE" *) reg [10:0] rd_gray_s0 = 11'd0;
    (* ASYNC_REG = "TRUE" *) reg [10:0] rd_gray_s1 = 11'd0;
    (* ASYNC_REG = "TRUE" *) reg [10:0] wr_gray_s0 = 11'd0;
    (* ASYNC_REG = "TRUE" *) reg [10:0] wr_gray_s1 = 11'd0;

    function [10:0] gray2bin11;
        input [10:0] g;
        integer idx;
        begin
            gray2bin11[10] = g[10];
            for (idx = 9; idx >= 0; idx = idx - 1)
                gray2bin11[idx] = gray2bin11[idx + 1] ^ g[idx];
        end
    endfunction

    wire [10:0] rd_ptr_sync = gray2bin11(rd_gray_s1);
    wire [10:0] wr_ptr_sync = gray2bin11(wr_gray_s1);

    reg         clr_tgl     = 1'b0;
    reg         clr_pending = 1'b0;
    reg [5:0]   clr_tmo     = 6'd0;
    reg         clr_ack_q   = 1'b0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] clr_tgl_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] clr_ack_sync = 2'b00;

    wire [10:0] fifo_level_raw = wr_ptr - rd_ptr_sync;
    wire [10:0] fifo_level     = clr_pending ? 11'd0 : fifo_level_raw;
    wire        fifo_empty     = clr_pending || (fifo_level_raw == 11'd0);
    wire        fifo_full      = !clr_pending && (fifo_level_raw >= 11'd1024);
    wire        fifo_has_room8 = !clr_pending && (fifo_level_raw <= 11'd1016);

    wire        fifo_wr_dma  = (dma_st == DMA_ADDR || dma_st == DMA_BEATS) && aud_mem_rvalid && !clr_pending;
    wire        fifo_wr_cpu  = dph_act && dph_wr && (dph_addr == 4'hD) && !cfg_dma_en && !clr_pending && !fifo_full;
    wire        fifo_wr_en   = fifo_wr_dma || fifo_wr_cpu;
    wire [31:0] fifo_wr_data = fifo_wr_dma ? aud_mem_rdata : hwdata;
    reg         fifo_rd_en_m = 1'b0;
    wire [31:0] fifo_rd_data_m;

    dp_bram_1024x32_cdc u_fifo_bram (
        .wr_clk  (clk),
        .wr_en   (fifo_wr_en),
        .wr_addr (wr_ptr[9:0]),
        .wr_data (fifo_wr_data),

        .rd_clk  (audio_mclk),
        .rd_en   (fifo_rd_en_m),
        .rd_addr (rd_ptr[9:0]),
        .rd_data (fifo_rd_data_m)
    );

    // -------------------------------------------------------------------------
    // DMA Burst Engine (clk domain: 4-word aligned burst reads from LPDDR)
    // -------------------------------------------------------------------------
    localparam [1:0]
        DMA_IDLE  = 2'd0,
        DMA_ADDR  = 2'd1,
        DMA_BEATS = 2'd2;

    reg [1:0]  dma_st       = DMA_IDLE;
    reg [1:0]  dma_beat_cnt = 2'd0;
    reg [24:4] dma_cur_blk  = 21'd0;

    assign aud_mem_we    = 1'b0;
    assign aud_mem_burst = 1'b1;
    assign aud_mem_addr  = {dma_cur_blk, 2'b00};
    assign aud_mem_wdata = 32'd0;
    assign aud_mem_wstrb = 4'b0000;

    wire dma_busy = (dma_st != DMA_IDLE);

    // -------------------------------------------------------------------------
    // Slip & Control Sync (clk -> audio_mclk)
    // -------------------------------------------------------------------------
    (* ASYNC_REG = "TRUE" *) reg [1:0] tx_en_sync   = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] dma_en_sync  = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] fmt_24b_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] rate_2x_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] mute_sync    = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] mono_en_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] adc_en_sync  = 2'b00;

    reg        slip_req_tgl = 1'b0;
    reg        slip_dir_q   = 1'b0;
    reg        slip_ack_q   = 1'b0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] slip_req_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] slip_ack_sync = 2'b00;
    wire       slip_busy = (slip_req_tgl != slip_ack_sync[1]);

    // -------------------------------------------------------------------------
    // Frame Telemetry Snapshot (audio_mclk -> clk)
    // -------------------------------------------------------------------------
    reg [23:0] cur_l_m       = 24'd0;
    reg [23:0] cur_r_m       = 24'd0;
    reg        cur_und_m     = 1'b0;
    reg        cur_slip_up_m = 1'b0;
    reg        cur_slip_dn_m = 1'b0;
    reg        frame_tgl_m   = 1'b0;

    (* ASYNC_REG = "TRUE" *) reg [1:0] frame_tgl_sync = 2'b00;
    reg        frame_tgl_prev = 1'b0;

    reg [15:0] adc_l_sh       = 16'd0;
    reg [15:0] adc_r_sh       = 16'd0;
    reg [15:0] adc_l_m        = 16'd0;
    reg [15:0] adc_r_m        = 16'd0;
    reg        adc_tgl_m      = 1'b0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] adc_tgl_sync = 2'b00;
    reg        adc_tgl_prev   = 1'b0;
    reg [15:0] adc_l          = 16'd0;
    reg [15:0] adc_r          = 16'd0;
    reg [31:0] adc_frames     = 32'd0;

    wire [15:0] cur_l16 = cur_l_m[23:8];
    wire [15:0] cur_r16 = cur_r_m[23:8];
    wire [15:0] abs_l16 = cur_l16[15] ? (~cur_l16 + 16'd1) : cur_l16;
    wire [15:0] abs_r16 = cur_r16[15] ? (~cur_r16 + 16'd1) : cur_r16;

    // -------------------------------------------------------------------------
    // Stereo Bass (~300 Hz LP) / Treble (~3 kHz HP) VU DSP (clk domain, 2x MULT18X18SIO)
    // -------------------------------------------------------------------------
    localparam [2:0]
        DSP_IDLE    = 3'd0,
        DSP_LP_MUL  = 3'd1,
        DSP_LP_UPD  = 3'd2,
        DSP_HP1_MUL = 3'd3,
        DSP_HP1_UPD = 3'd4,
        DSP_HP2_MUL = 3'd5,
        DSP_HP2_UPD = 3'd6;

    reg [2:0]          dsp_st    = DSP_IDLE;
    reg signed [15:0]  dsp_x_l   = 16'sd0;
    reg signed [15:0]  dsp_x_r   = 16'sd0;
    reg signed [15:0]  prev_x_l  = 16'sd0;
    reg signed [15:0]  prev_x_r  = 16'sd0;
    reg signed [23:0]  lp_l_q8   = 24'sd0;
    reg signed [23:0]  lp_r_q8   = 24'sd0;
    reg signed [24:0]  hp_l_q8   = 25'sd0;
    reg signed [24:0]  hp_r_q8   = 25'sd0;
    reg signed [24:0]  hp_acc_l  = 25'sd0;
    reg signed [24:0]  hp_acc_r  = 25'sd0;

    reg signed [17:0]  mul_a_l   = 18'sd0;
    reg signed [17:0]  mul_b_l   = 18'sd0;
    reg signed [35:0]  mul_p_l   = 36'sd0;
    reg signed [17:0]  mul_a_r   = 18'sd0;
    reg signed [17:0]  mul_b_r   = 18'sd0;
    reg signed [35:0]  mul_p_r   = 36'sd0;

    wire signed [17:0] coef_lp_alpha = cfg_rate_2x ? 18'sd637   : 18'sd1262;
    wire signed [17:0] coef_hp_a1    = cfg_rate_2x ? 18'sd26892 : 18'sd21895;
    wire signed [17:0] coef_hp_g     = cfg_rate_2x ? 18'sd29830 : 18'sd27331;

    function [15:0] sat_abs17;
        input signed [16:0] val;
        reg [16:0] mag;
        begin
            mag = val[16] ? (~val + 17'd1) : val;
            sat_abs17 = (mag > 17'd32767) ? 16'h7FFF : mag[15:0];
        end
    endfunction

    wire signed [25:0] lp_diff_l_w = $signed({{2{cur_l16[15]}}, cur_l16, 8'd0}) - $signed({{2{lp_l_q8[23]}}, lp_l_q8});
    wire signed [25:0] lp_diff_r_w = $signed({{2{cur_r16[15]}}, cur_r16, 8'd0}) - $signed({{2{lp_r_q8[23]}}, lp_r_q8});
    wire signed [23:0] lp_next_l_w = lp_l_q8 + $signed(mul_p_l[30:7]);
    wire signed [23:0] lp_next_r_w = lp_r_q8 + $signed(mul_p_r[30:7]);
    wire signed [16:0] dx_hp_l_w   = $signed({dsp_x_l[15], dsp_x_l}) - $signed({prev_x_l[15], prev_x_l});
    wire signed [16:0] dx_hp_r_w   = $signed({dsp_x_r[15], dsp_x_r}) - $signed({prev_x_r[15], prev_x_r});
    wire signed [24:0] hp_next_l_w = hp_acc_l + $signed(mul_p_l[31:7]);
    wire signed [24:0] hp_next_r_w = hp_acc_r + $signed(mul_p_r[31:7]);
    wire [15:0]        abs_bass_l_w = sat_abs17({lp_next_l_w[23], lp_next_l_w[23:8]});
    wire [15:0]        abs_bass_r_w = sat_abs17({lp_next_r_w[23], lp_next_r_w[23:8]});
    wire [15:0]        abs_treb_l_w = sat_abs17(hp_next_l_w[24:8]);
    wire [15:0]        abs_treb_r_w = sat_abs17(hp_next_r_w[24:8]);

    assign hreadyout = 1'b1;
    assign hresp     = 1'b0;

    initial begin
        aud_mem_req  = 1'b0;
        audio_bclk   = 1'b0;
        audio_daclrc = 1'b0;
        audio_dacdat = 1'b0;
    end

    always @(*) begin
        case (dph_addr)
            4'h0: hrdata = {21'd0, cfg_adc_en, cfg_mono_en, cfg_irq_und_en, cfg_irq_wrap_en, cfg_irq_half_en,
                            1'b0, cfg_mute, cfg_rate_2x, cfg_fmt_24b, cfg_dma_en, cfg_tx_en};
            4'h1: hrdata = {17'd0, irq_underrun, dma_busy, fifo_full, fifo_empty, fifo_level};
            4'h2: hrdata = {7'd0, dma_base, 4'd0};
            4'h3: hrdata = {7'd0, dma_len, 4'd0};
            4'h4: hrdata = {7'd0, dma_rd_off, 4'd0};
            4'h5: hrdata = {29'd0, irq_underrun, irq_wrap, irq_half};
            4'h6: hrdata = frames_played;
            4'h7: hrdata = underrun_cnt;
            4'h8: hrdata = {peak_r, peak_l};
            4'h9: hrdata = {30'd0, slip_dir_q, slip_busy};
            4'hA: hrdata = {slip_dup_cnt, slip_drop_cnt};
            4'hB: hrdata = {peak_bass_r, peak_bass_l};
            4'hC: hrdata = {peak_treb_r, peak_treb_l};
            4'hE: hrdata = {adc_r, adc_l};
            4'hF: hrdata = adc_frames;
            default: hrdata = 32'd0;
        endcase
    end

    // -------------------------------------------------------------------------
    // clk (25 MHz) Domain: AHB Registers, DMA Burst Refill & Telemetry Capture
    // -------------------------------------------------------------------------
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            dph_act          <= 1'b0;
            dph_wr           <= 1'b0;
            dph_addr         <= 4'd0;

            cfg_tx_en        <= 1'b0;
            cfg_dma_en       <= 1'b0;
            cfg_fmt_24b      <= 1'b0;
            cfg_rate_2x      <= 1'b0;
            cfg_mute         <= 1'b0;
            cfg_irq_half_en  <= 1'b0;
            cfg_irq_wrap_en  <= 1'b0;
            cfg_irq_und_en   <= 1'b0;
            cfg_mono_en      <= 1'b0;
            cfg_adc_en       <= 1'b0;

            dma_base         <= 21'd0;
            dma_len          <= 21'd0;
            dma_rd_off       <= 21'd0;
            irq_half         <= 1'b0;
            irq_wrap         <= 1'b0;
            irq_underrun     <= 1'b0;

            frames_played    <= 32'd0;
            underrun_cnt     <= 32'd0;
            peak_l           <= 16'd0;
            peak_r           <= 16'd0;
            peak_bass_l      <= 16'd0;
            peak_bass_r      <= 16'd0;
            peak_treb_l      <= 16'd0;
            peak_treb_r      <= 16'd0;
            slip_drop_cnt    <= 16'd0;
            slip_dup_cnt     <= 16'd0;

            dsp_st           <= DSP_IDLE;
            dsp_x_l          <= 16'sd0;
            dsp_x_r          <= 16'sd0;
            prev_x_l         <= 16'sd0;
            prev_x_r         <= 16'sd0;
            lp_l_q8          <= 24'sd0;
            lp_r_q8          <= 24'sd0;
            hp_l_q8          <= 25'sd0;
            hp_r_q8          <= 25'sd0;
            hp_acc_l         <= 25'sd0;
            hp_acc_r         <= 25'sd0;
            mul_a_l          <= 18'sd0;
            mul_b_l          <= 18'sd0;
            mul_p_l          <= 36'sd0;
            mul_a_r          <= 18'sd0;
            mul_b_r          <= 18'sd0;
            mul_p_r          <= 36'sd0;

            wr_ptr           <= 11'd0;
            wr_gray_q        <= 11'd0;
            rd_gray_s0       <= 11'd0;
            rd_gray_s1       <= 11'd0;
            clr_tgl          <= 1'b0;
            clr_pending      <= 1'b0;
            clr_tmo          <= 6'd0;
            clr_ack_sync     <= 2'b00;

            dma_st           <= DMA_IDLE;
            dma_beat_cnt     <= 2'd0;
            dma_cur_blk      <= 21'd0;
            aud_mem_req      <= 1'b0;

            slip_req_tgl     <= 1'b0;
            slip_dir_q       <= 1'b0;
            slip_ack_sync    <= 2'b00;

            frame_tgl_sync   <= 2'b00;
            frame_tgl_prev   <= 1'b0;
            adc_tgl_sync     <= 2'b00;
            adc_tgl_prev     <= 1'b0;
            adc_l            <= 16'd0;
            adc_r            <= 16'd0;
            adc_frames       <= 32'd0;
        end else begin
            // CDC synchronizers
            rd_gray_s0     <= rd_gray_q;
            rd_gray_s1     <= rd_gray_s0;
            clr_ack_sync   <= {clr_ack_sync[0], clr_ack_q};
            slip_ack_sync  <= {slip_ack_sync[0], slip_ack_q};
            frame_tgl_sync <= {frame_tgl_sync[0], frame_tgl_m};
            frame_tgl_prev <= frame_tgl_sync[1];
            adc_tgl_sync   <= {adc_tgl_sync[0], adc_tgl_m};
            adc_tgl_prev   <= adc_tgl_sync[1];
            if (adc_tgl_sync[1] != adc_tgl_prev) begin
                adc_l      <= adc_l_m;
                adc_r      <= adc_r_m;
                adc_frames <= adc_frames + 32'd1;
            end

            wr_gray_q  <= wr_ptr ^ (wr_ptr >> 1);

            if (clr_pending) begin
                clr_tmo <= clr_tmo + 6'd1;
                if (clr_ack_sync[1] == clr_tgl || clr_tmo == 6'h3F)
                    clr_pending <= 1'b0;
            end

            // Bass / Treble VU DSP Pipeline (clk_25, 2x MULT18X18SIO)
            if (!cfg_tx_en) begin
                dsp_st   <= DSP_IDLE;
                prev_x_l <= 16'sd0;
                prev_x_r <= 16'sd0;
                lp_l_q8  <= 24'sd0;
                lp_r_q8  <= 24'sd0;
                hp_l_q8  <= 25'sd0;
                hp_r_q8  <= 25'sd0;
            end else begin
                case (dsp_st)
                    DSP_IDLE: begin
                        if (frame_tgl_sync[1] != frame_tgl_prev && !cur_und_m) begin
                            dsp_x_l <= $signed(cur_l16);
                            dsp_x_r <= $signed(cur_r16);
                            mul_a_l <= lp_diff_l_w[25:8];
                            mul_b_l <= coef_lp_alpha;
                            mul_a_r <= lp_diff_r_w[25:8];
                            mul_b_r <= coef_lp_alpha;
                            dsp_st  <= DSP_LP_MUL;
                        end
                    end

                    DSP_LP_MUL: begin
                        mul_p_l <= mul_a_l * mul_b_l;
                        mul_p_r <= mul_a_r * mul_b_r;
                        dsp_st  <= DSP_LP_UPD;
                    end

                    DSP_LP_UPD: begin
                        lp_l_q8 <= lp_next_l_w;
                        lp_r_q8 <= lp_next_r_w;
                        if (abs_bass_l_w > peak_bass_l)
                            peak_bass_l <= abs_bass_l_w;
                        if (abs_bass_r_w > peak_bass_r)
                            peak_bass_r <= abs_bass_r_w;
                        mul_a_l <= $signed(hp_l_q8[24:7]);
                        mul_b_l <= coef_hp_a1;
                        mul_a_r <= $signed(hp_r_q8[24:7]);
                        mul_b_r <= coef_hp_a1;
                        dsp_st  <= DSP_HP1_MUL;
                    end

                    DSP_HP1_MUL: begin
                        mul_p_l <= mul_a_l * mul_b_l;
                        mul_p_r <= mul_a_r * mul_b_r;
                        dsp_st  <= DSP_HP1_UPD;
                    end

                    DSP_HP1_UPD: begin
                        hp_acc_l <= $signed(mul_p_l[32:8]);
                        hp_acc_r <= $signed(mul_p_r[32:8]);
                        mul_a_l  <= {dx_hp_l_w[16], dx_hp_l_w};
                        mul_b_l  <= coef_hp_g;
                        mul_a_r  <= {dx_hp_r_w[16], dx_hp_r_w};
                        mul_b_r  <= coef_hp_g;
                        dsp_st   <= DSP_HP2_MUL;
                    end

                    DSP_HP2_MUL: begin
                        mul_p_l <= mul_a_l * mul_b_l;
                        mul_p_r <= mul_a_r * mul_b_r;
                        dsp_st  <= DSP_HP2_UPD;
                    end

                    DSP_HP2_UPD: begin
                        hp_l_q8  <= hp_next_l_w;
                        hp_r_q8  <= hp_next_r_w;
                        prev_x_l <= dsp_x_l;
                        prev_x_r <= dsp_x_r;
                        if (abs_treb_l_w > peak_treb_l)
                            peak_treb_l <= abs_treb_l_w;
                        if (abs_treb_r_w > peak_treb_r)
                            peak_treb_r <= abs_treb_r_w;
                        dsp_st   <= DSP_IDLE;
                    end

                    default: dsp_st <= DSP_IDLE;
                endcase
            end

            // Frame boundary telemetry update in clk_25
            if (frame_tgl_sync[1] != frame_tgl_prev) begin
                frames_played <= frames_played + 32'd1;
                if (cur_und_m) begin
                    underrun_cnt <= underrun_cnt + 32'd1;
                    irq_underrun <= 1'b1;
                end else begin
                    if (abs_l16 > peak_l)
                        peak_l <= abs_l16;
                    if (abs_r16 > peak_r)
                        peak_r <= abs_r16;
                end
                if (cur_slip_up_m)
                    slip_dup_cnt <= slip_dup_cnt + 16'd1;
                if (cur_slip_dn_m)
                    slip_drop_cnt <= slip_drop_cnt + 16'd1;
            end

            // AHB-Lite slave capture & decode
            if (hready_in) begin
                dph_act  <= hsel && htrans[1];
                dph_wr   <= hwrite;
                dph_addr <= haddr[5:2];
            end

            if (dph_act && dph_wr) begin
                case (dph_addr)
                    4'h0: begin // 0x00 AUD_CTRL
                        cfg_tx_en       <= hwdata[0];
                        cfg_dma_en      <= hwdata[1];
                        cfg_fmt_24b     <= hwdata[2];
                        cfg_rate_2x     <= hwdata[3];
                        cfg_mute        <= hwdata[4];
                        cfg_irq_half_en <= hwdata[6];
                        cfg_irq_wrap_en <= hwdata[7];
                        cfg_irq_und_en  <= hwdata[8];
                        cfg_mono_en     <= hwdata[9];
                        cfg_adc_en      <= hwdata[10];
                        if (hwdata[5]) begin // fifo_clr W1P
                            wr_ptr       <= 11'd0;
                            wr_gray_q    <= 11'd0;
                            dma_rd_off   <= 21'd0;
                            clr_tgl      <= ~clr_tgl;
                            clr_pending  <= 1'b1;
                            clr_tmo      <= 6'd0;
                            irq_half     <= 1'b0;
                            irq_wrap     <= 1'b0;
                            irq_underrun <= 1'b0;
                            dsp_st       <= DSP_IDLE;
                            prev_x_l     <= 16'sd0;
                            prev_x_r     <= 16'sd0;
                            lp_l_q8      <= 24'sd0;
                            lp_r_q8      <= 24'sd0;
                            hp_l_q8      <= 25'sd0;
                            hp_r_q8      <= 25'sd0;
                            if (dma_st == DMA_IDLE)
                                aud_mem_req <= 1'b0;
                        end
                    end
                    4'h2: dma_base <= hwdata[24:4]; // 0x08 AUD_DMA_BASE
                    4'h3: dma_len  <= hwdata[24:4]; // 0x0C AUD_DMA_LEN
                    4'h5: begin                     // 0x14 AUD_IRQ_STAT (W1C)
                        if (hwdata[0]) irq_half     <= 1'b0;
                        if (hwdata[1]) irq_wrap     <= 1'b0;
                        if (hwdata[2]) irq_underrun <= 1'b0;
                    end
                    4'h8: begin                     // 0x20 AUD_PEAK_LR (W1C)
                        if (hwdata != 32'd0) begin
                            peak_l <= 16'd0;
                            peak_r <= 16'd0;
                        end
                    end
                    4'h9: begin                     // 0x24 AUD_SLIP_CTRL
                        if (hwdata[0] && !slip_busy) begin
                            slip_dir_q   <= hwdata[1];
                            slip_req_tgl <= ~slip_req_tgl;
                        end
                    end
                    4'hB: begin                     // 0x2C AUD_PEAK_BASS_LR (W1C)
                        if (hwdata != 32'd0) begin
                            peak_bass_l <= 16'd0;
                            peak_bass_r <= 16'd0;
                        end
                    end
                    4'hC: begin                     // 0x30 AUD_PEAK_TREB_LR (W1C)
                        if (hwdata != 32'd0) begin
                            peak_treb_l <= 16'd0;
                            peak_treb_r <= 16'd0;
                        end
                    end
                    4'hD: begin                     // 0x34 AUD_FIFO_PUSH
                        if (!cfg_dma_en && !clr_pending && !fifo_full)
                            wr_ptr <= wr_ptr + 11'd1;
                    end
                    default: begin end
                endcase
            end

            // Autonomous 4-word LPDDR DMA Burst FSM
            case (dma_st)
                DMA_IDLE: begin
                    aud_mem_req <= 1'b0;
                    if (cfg_dma_en && !clr_pending && (dma_len >= 21'd2) && fifo_has_room8 &&
                        !(dph_act && dph_wr && dph_addr == 4'h0 && hwdata[5])) begin
                        dma_cur_blk  <= dma_base + dma_rd_off;
                        aud_mem_req  <= 1'b1;
                        dma_beat_cnt <= 2'd0;
                        dma_st       <= DMA_ADDR;
                    end
                end

                DMA_ADDR: begin
                    if (aud_mem_rvalid) begin
                        aud_mem_req <= 1'b0;
                        if (!clr_pending)
                            wr_ptr <= wr_ptr + 11'd1;
                        dma_beat_cnt <= 2'd1;
                        dma_st       <= DMA_BEATS;
                    end else if (aud_mem_ready) begin
                        aud_mem_req <= 1'b0;
                        dma_st      <= DMA_BEATS;
                    end
                end

                DMA_BEATS: begin
                    if (aud_mem_rvalid) begin
                        if (!clr_pending)
                            wr_ptr <= wr_ptr + 11'd1;
                        if (dma_beat_cnt == 2'd3) begin
                            if (!clr_pending) begin
                                if ((dma_rd_off + 21'd1) >= dma_len) begin
                                    dma_rd_off <= 21'd0;
                                    irq_wrap   <= 1'b1;
                                end else begin
                                    if (dma_rd_off < (dma_len >> 1) && (dma_rd_off + 21'd1) >= (dma_len >> 1))
                                        irq_half <= 1'b1;
                                    dma_rd_off <= dma_rd_off + 21'd1;
                                end
                            end
                            dma_st <= DMA_IDLE;
                        end else begin
                            dma_beat_cnt <= dma_beat_cnt + 2'd1;
                        end
                    end
                end

                default: dma_st <= DMA_IDLE;
            endcase
        end
    end

    // -------------------------------------------------------------------------
    // audio_mclk Domain: Frame Prefetch FSM, Hardware Slip & Philips I2S TX
    // -------------------------------------------------------------------------
    localparam [3:0]
        F_IDLE  = 4'd0,
        F_START = 4'd1,
        F_RD0   = 4'd2,
        F_CAP0  = 4'd3,
        F_RD1   = 4'd4,
        F_CAP1  = 4'd5,
        F_DRP0  = 4'd6,
        F_DRP1  = 4'd7,
        F_DONE  = 4'd8,
        F_MONO0 = 4'd9,
        F_MONO1 = 4'd10,
        F_MONO2 = 4'd11;

    reg [3:0]          f_st         = F_IDLE;
    reg [23:0]         next_l_m     = 24'd0;
    reg [23:0]         next_r_m     = 24'd0;
    reg [23:0]         next_mono_m  = 24'd0;
    reg [23:0]         last_l_m     = 24'd0;
    reg [23:0]         last_r_m     = 24'd0;
    reg signed [17:0]  mono_sum_q   = 18'sd0;
    reg signed [35:0]  mono_prod_q  = 36'sd0;
    wire signed [20:0] mono_scaled_w = mono_prod_q[35:15];
    reg                next_und_m   = 1'b0;
    reg        next_sup_m   = 1'b0;
    reg        next_sdn_m   = 1'b0;
    reg        frame_ready  = 1'b0;

    reg        bclk_div_q   = 1'b0;
    reg        bclk_q       = 1'b0;
    reg [5:0]  bit_cnt      = 6'd0;
    reg [23:0] cur_l_sh     = 24'd0;
    reg [23:0] cur_r_sh     = 24'd0;
    reg        tx_running   = 1'b0;

    wire [10:0] fifo_avail_m = wr_ptr_sync - rd_ptr;
    wire [10:0] need_words_m = fmt_24b_sync[1] ? 11'd2 : 11'd1;
    wire        slip_pend_m  = (slip_req_sync[1] != slip_ack_q);

    always @(posedge audio_mclk or negedge rst_n) begin
        if (!rst_n) begin
            tx_en_sync    <= 2'b00;
            dma_en_sync   <= 2'b00;
            fmt_24b_sync  <= 2'b00;
            rate_2x_sync  <= 2'b00;
            mute_sync     <= 2'b00;
            mono_en_sync  <= 2'b00;
            adc_en_sync   <= 2'b00;
            wr_gray_s0    <= 11'd0;
            wr_gray_s1    <= 11'd0;
            clr_tgl_sync  <= 2'b00;
            clr_ack_q     <= 1'b0;
            slip_req_sync <= 2'b00;
            slip_ack_q    <= 1'b0;

            rd_ptr        <= 11'd0;
            rd_gray_q     <= 11'd0;
            fifo_rd_en_m  <= 1'b0;

            f_st          <= F_IDLE;
            next_l_m      <= 24'd0;
            next_r_m      <= 24'd0;
            next_mono_m   <= 24'd0;
            last_l_m      <= 24'd0;
            last_r_m      <= 24'd0;
            mono_sum_q    <= 18'sd0;
            mono_prod_q   <= 36'sd0;
            next_und_m    <= 1'b0;
            next_sup_m    <= 1'b0;
            next_sdn_m    <= 1'b0;
            frame_ready   <= 1'b0;

            cur_l_m       <= 24'd0;
            cur_r_m       <= 24'd0;
            cur_und_m     <= 1'b0;
            cur_slip_up_m <= 1'b0;
            cur_slip_dn_m <= 1'b0;
            frame_tgl_m   <= 1'b0;
            adc_l_sh      <= 16'd0;
            adc_r_sh      <= 16'd0;
            adc_l_m       <= 16'd0;
            adc_r_m       <= 16'd0;
            adc_tgl_m     <= 1'b0;

            bclk_div_q    <= 1'b0;
            bclk_q        <= 1'b0;
            bit_cnt       <= 6'd0;
            cur_l_sh      <= 24'd0;
            cur_r_sh      <= 24'd0;
            tx_running    <= 1'b0;
            audio_bclk    <= 1'b0;
            audio_daclrc  <= 1'b0;
            audio_dacdat  <= 1'b0;
        end else begin
            tx_en_sync    <= {tx_en_sync[0], cfg_tx_en};
            dma_en_sync   <= {dma_en_sync[0], cfg_dma_en};
            fmt_24b_sync  <= {fmt_24b_sync[0], cfg_fmt_24b};
            rate_2x_sync  <= {rate_2x_sync[0], cfg_rate_2x};
            mute_sync     <= {mute_sync[0], cfg_mute};
            mono_en_sync  <= {mono_en_sync[0], cfg_mono_en};
            adc_en_sync   <= {adc_en_sync[0], cfg_adc_en};
            wr_gray_s0    <= wr_gray_q;
            wr_gray_s1    <= wr_gray_s0;
            clr_tgl_sync  <= {clr_tgl_sync[0], clr_tgl};
            slip_req_sync <= {slip_req_sync[0], slip_req_tgl};

            fifo_rd_en_m  <= 1'b0;
            rd_gray_q     <= rd_ptr ^ (rd_ptr >> 1);

            if (clr_tgl_sync[1] != clr_ack_q) begin
                clr_ack_q    <= clr_tgl_sync[1];
                rd_ptr       <= 11'd0;
                rd_gray_q    <= 11'd0;
                f_st         <= F_IDLE;
                frame_ready  <= 1'b0;
                last_l_m     <= 24'd0;
                last_r_m     <= 24'd0;
                tx_running   <= 1'b0;
                audio_bclk   <= 1'b0;
                audio_daclrc <= 1'b0;
                audio_dacdat <= 1'b0;
            end else if (!tx_en_sync[1]) begin
                f_st         <= F_IDLE;
                frame_ready  <= 1'b0;
                tx_running   <= 1'b0;
                audio_dacdat <= 1'b0;
                if (!adc_en_sync[1]) begin
                    bclk_div_q   <= 1'b0;
                    bclk_q       <= 1'b0;
                    bit_cnt      <= 6'd0;
                    audio_bclk   <= 1'b0;
                    audio_daclrc <= 1'b0;
                end else if (rate_2x_sync[1] || bclk_div_q) begin
                    bclk_div_q <= 1'b0;
                    bclk_q     <= ~bclk_q;
                    audio_bclk <= ~bclk_q;
                    if (!bclk_q) begin
                        if (bit_cnt >= 6'd1 && bit_cnt <= 6'd16)
                            adc_l_sh <= {adc_l_sh[14:0], audio_adcdat};
                        else if (bit_cnt >= 6'd33 && bit_cnt <= 6'd48)
                            adc_r_sh <= {adc_r_sh[14:0], audio_adcdat};
                        else if (bit_cnt == 6'd49) begin
                            adc_l_m   <= adc_l_sh;
                            adc_r_m   <= adc_r_sh;
                            adc_tgl_m <= ~adc_tgl_m;
                        end
                    end else begin
                        if (bit_cnt == 6'd63) begin
                            bit_cnt      <= 6'd0;
                            audio_daclrc <= 1'b0;
                        end else begin
                            bit_cnt <= bit_cnt + 6'd1;
                            if (bit_cnt == 6'd31)
                                audio_daclrc <= 1'b1;
                        end
                    end
                end else begin
                    bclk_div_q <= 1'b1;
                end
            end else begin
                // Frame Prefetch FSM
                case (f_st)
                    F_IDLE: begin
                        if ((!tx_running && (!dma_en_sync[1] || fifo_avail_m >= 11'd4)) ||
                            (tx_running && bit_cnt == 6'd52 && !frame_ready))
                            f_st <= F_START;
                    end

                    F_START: begin
                        next_sup_m <= 1'b0;
                        next_sdn_m <= 1'b0;
                        if (slip_pend_m && slip_dir_q) begin
                            // +1 Duplicate previous stereo frame without consuming FIFO
                            slip_ack_q  <= slip_req_sync[1];
                            next_l_m    <= last_l_m;
                            next_r_m    <= last_r_m;
                            next_und_m  <= 1'b0;
                            next_sup_m  <= 1'b1;
                            f_st        <= F_MONO0;
                        end else if (slip_pend_m && !slip_dir_q) begin
                            // -1 Drop 1 extra stereo frame before reading next frame
                            slip_ack_q  <= slip_req_sync[1];
                            next_sdn_m  <= 1'b1;
                            if (fifo_avail_m >= (need_words_m << 1)) begin
                                rd_ptr <= rd_ptr + need_words_m;
                                f_st   <= F_DRP0;
                            end else if (fifo_avail_m >= need_words_m) begin
                                fifo_rd_en_m <= 1'b1;
                                f_st         <= F_RD0;
                            end else begin
                                next_l_m    <= 24'd0;
                                next_r_m    <= 24'd0;
                                next_mono_m <= 24'd0;
                                next_und_m  <= 1'b1;
                                frame_ready <= 1'b1;
                                f_st        <= F_DONE;
                            end
                        end else if (fifo_avail_m >= need_words_m) begin
                            fifo_rd_en_m <= 1'b1;
                            f_st         <= F_RD0;
                        end else begin
                            next_l_m    <= 24'd0;
                            next_r_m    <= 24'd0;
                            next_mono_m <= 24'd0;
                            next_und_m  <= 1'b1;
                            frame_ready <= 1'b1;
                            f_st        <= F_DONE;
                        end
                    end

                    F_DRP0: begin
                        fifo_rd_en_m <= 1'b1;
                        f_st         <= F_RD0;
                    end

                    F_RD0: begin
                        rd_ptr <= rd_ptr + 11'd1;
                        f_st   <= F_CAP0;
                    end

                    F_CAP0: begin
                        if (!fmt_24b_sync[1]) begin
                            next_l_m   <= {fifo_rd_data_m[15:0], 8'd0};
                            next_r_m   <= {fifo_rd_data_m[31:16], 8'd0};
                            next_und_m <= 1'b0;
                            f_st       <= F_MONO0;
                        end else begin
                            next_l_m     <= fifo_rd_data_m[23:0];
                            fifo_rd_en_m <= 1'b1;
                            f_st         <= F_RD1;
                        end
                    end

                    F_RD1: begin
                        rd_ptr <= rd_ptr + 11'd1;
                        f_st   <= F_CAP1;
                    end

                    F_CAP1: begin
                        next_r_m   <= fifo_rd_data_m[23:0];
                        next_und_m <= 1'b0;
                        f_st       <= F_MONO0;
                    end

                    // Hardware Equal-Power Mono Downmixer: 0.7071 * (L + R) via 1x MULT18X18SIO
                    F_MONO0: begin
                        mono_sum_q <= $signed({next_l_m[23], next_l_m[23:7]}) +
                                      $signed({next_r_m[23], next_r_m[23:7]});
                        f_st <= F_MONO1;
                    end

                    F_MONO1: begin
                        mono_prod_q <= mono_sum_q * 18'sd23170;
                        f_st        <= F_MONO2;
                    end

                    F_MONO2: begin
                        if (mono_scaled_w > 21'sd65535)
                            next_mono_m <= 24'h7FFFFF;
                        else if (mono_scaled_w < -21'sd65536)
                            next_mono_m <= 24'h800000;
                        else
                            next_mono_m <= {mono_scaled_w[16:0], 7'd0};
                        frame_ready <= 1'b1;
                        f_st        <= F_DONE;
                    end

                    F_DONE: begin
                        if (!frame_ready)
                            f_st <= F_IDLE;
                    end

                    default: f_st <= F_IDLE;
                endcase

                // Start I2S shifter cleanly once Frame 0 has been prefetched
                if (!tx_running && frame_ready) begin
                    tx_running    <= 1'b1;
                    bclk_div_q    <= 1'b0;
                    bclk_q        <= 1'b0;
                    bit_cnt       <= 6'd0;
                    audio_bclk    <= 1'b0;
                    audio_daclrc  <= 1'b0;
                    audio_dacdat  <= 1'b0;

                    cur_l_m       <= mute_sync[1] ? 24'd0 : next_l_m;
                    cur_r_m       <= mute_sync[1] ? 24'd0 : next_r_m;
                    cur_l_sh      <= mute_sync[1] ? 24'd0 : (mono_en_sync[1] ? next_mono_m : next_l_m);
                    cur_r_sh      <= mute_sync[1] ? 24'd0 : (mono_en_sync[1] ? next_mono_m : next_r_m);
                    if (!next_und_m) begin
                        last_l_m <= next_l_m;
                        last_r_m <= next_r_m;
                    end
                    cur_und_m     <= next_und_m;
                    cur_slip_up_m <= next_sup_m;
                    cur_slip_dn_m <= next_sdn_m;
                    frame_ready   <= 1'b0;
                end else if (tx_running) begin
                    if (rate_2x_sync[1] || bclk_div_q) begin
                        bclk_div_q <= 1'b0;
                        bclk_q     <= ~bclk_q;
                        audio_bclk <= ~bclk_q;

                        if (!bclk_q) begin
                            // BCLK rising edge -> codec samples dacdat/daclrc; sample ADC
                            if (adc_en_sync[1]) begin
                                if (bit_cnt >= 6'd1 && bit_cnt <= 6'd16)
                                    adc_l_sh <= {adc_l_sh[14:0], audio_adcdat};
                                else if (bit_cnt >= 6'd33 && bit_cnt <= 6'd48)
                                    adc_r_sh <= {adc_r_sh[14:0], audio_adcdat};
                                else if (bit_cnt == 6'd49) begin
                                    adc_l_m   <= adc_l_sh;
                                    adc_r_m   <= adc_r_sh;
                                    adc_tgl_m <= ~adc_tgl_m;
                                end
                            end
                        end else begin
                            // BCLK falling edge -> advance bit counter & drive next bit (Philips I2S)
                            if (bit_cnt == 6'd63) begin
                                bit_cnt      <= 6'd0;
                                audio_daclrc <= 1'b0;
                                audio_dacdat <= 1'b0; // 1-BCLK Philips delay slot

                                cur_l_m       <= mute_sync[1] ? 24'd0 : next_l_m;
                                cur_r_m       <= mute_sync[1] ? 24'd0 : next_r_m;
                                cur_l_sh      <= mute_sync[1] ? 24'd0 : (mono_en_sync[1] ? next_mono_m : next_l_m);
                                cur_r_sh      <= mute_sync[1] ? 24'd0 : (mono_en_sync[1] ? next_mono_m : next_r_m);
                                if (!next_und_m) begin
                                    last_l_m <= next_l_m;
                                    last_r_m <= next_r_m;
                                end
                                cur_und_m     <= next_und_m;
                                cur_slip_up_m <= next_sup_m;
                                cur_slip_dn_m <= next_sdn_m;
                                frame_ready   <= 1'b0;
                            end else begin
                                bit_cnt <= bit_cnt + 6'd1;
                                if (bit_cnt == 6'd3)
                                    frame_tgl_m <= ~frame_tgl_m;

                                if (bit_cnt < 6'd24) begin
                                    // bit_cnt 0..23 -> next slot is Left MSB..LSB (1..24)
                                    audio_daclrc <= 1'b0;
                                    audio_dacdat <= cur_l_sh[23];
                                    cur_l_sh     <= {cur_l_sh[22:0], 1'b0};
                                end else if (bit_cnt < 6'd31) begin
                                    audio_daclrc <= 1'b0;
                                    audio_dacdat <= 1'b0;
                                end else if (bit_cnt == 6'd31) begin
                                    // Entering bit 32: LRC rises, 1-BCLK Philips delay slot
                                    audio_daclrc <= 1'b1;
                                    audio_dacdat <= 1'b0;
                                end else if (bit_cnt < 6'd56) begin
                                    // bit_cnt 32..55 -> next slot is Right MSB..LSB (33..56)
                                    audio_daclrc <= 1'b1;
                                    audio_dacdat <= cur_r_sh[23];
                                    cur_r_sh     <= {cur_r_sh[22:0], 1'b0};
                                end else begin
                                    audio_daclrc <= 1'b1;
                                    audio_dacdat <= 1'b0;
                                end
                            end
                        end
                    end else begin
                        bclk_div_q <= 1'b1;
                    end
                end
            end
        end
    end

endmodule
