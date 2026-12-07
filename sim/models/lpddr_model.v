// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Behavioral JEDEC Mobile LPDDR Model (MT46H8M32LFB5-6, 4 banks x 32-bit)
// Verifies JEDEC initialization, row/bank protocol, AC cycle/time checks, BL=4, and DM[3:0].

`timescale 1ns / 1ps

module lpddr_model #(
    parameter integer ROW_BITS_SIM = 5,     // Backed rows/bank in sim (5 -> 64K x 32b = 256 KB)
    parameter integer CHECK_TREFI  = 1      // Enforce <= 7800 ns refresh interval after init
) (
    input  wire        lpddr_ck_p,
    input  wire        lpddr_ck_n,
    input  wire        lpddr_cke,
    input  wire        lpddr_ras_n,
    input  wire        lpddr_cas_n,
    input  wire        lpddr_we_n,
    input  wire [1:0]  lpddr_ba,
    input  wire [11:0] lpddr_a,
    input  wire [3:0]  lpddr_dm,
    inout  wire [31:0] lpddr_dq,
    inout  wire [3:0]  lpddr_dqs
);

    localparam integer SIM_ROWS = (1 << ROW_BITS_SIM);
    localparam integer MEM_WORDS = 4 * SIM_ROWS * 512;
    localparam integer IDX_BITS = ROW_BITS_SIM + 11;

    reg [31:0] mem [0:MEM_WORDS-1];
    integer init_idx;
    initial begin
        for (init_idx = 0; init_idx < MEM_WORDS; init_idx = init_idx + 1)
            mem[init_idx] = 32'h0000_0000;
    end

    function [IDX_BITS-1:0] mem_index;
        input [1:0]  bank;
        input [11:0] row;
        input [8:0]  col;
        reg [11:0] rfold12;
        begin
            if (ROW_BITS_SIM == 5)
                rfold12 = {7'd0, row[4:0] ^ {1'b0, row[11:8]} ^ row[9:5]};
            else
                rfold12 = row;
            mem_index = {bank, rfold12[ROW_BITS_SIM-1:0], col};
        end
    endfunction

    // Initialization & Bank State
    reg        seen_pre_all = 1'b0;
    reg [3:0]  init_ref_cnt = 4'd0;
    reg        seen_lmr     = 1'b0;
    reg        seen_emrs    = 1'b0;
    reg        init_ok      = 1'b0;

    reg [3:0]  bank_open    = 4'b0000;
    reg [11:0] open_row [0:3];

    // Timing cycle counters (in lpddr_ck_p cycles @ 50 MHz -> 20 ns/cycle)
    reg [31:0] cyc_cnt      = 32'd0;
    reg [31:0] last_pre_cyc = 32'd0;
    reg [31:0] last_ref_cyc = 32'd0;
    reg [31:0] last_lmr_cyc = 32'd0;
    reg [31:0] last_act_cyc [0:3];
    reg [31:0] last_wr_cyc  [0:3];
    reg [31:0] ref_timer_cyc = 32'd0;

    initial begin
        open_row[0] = 12'd0; open_row[1] = 12'd0;
        open_row[2] = 12'd0; open_row[3] = 12'd0;
        last_act_cyc[0] = 32'd0; last_act_cyc[1] = 32'd0;
        last_act_cyc[2] = 32'd0; last_act_cyc[3] = 32'd0;
        last_wr_cyc[0]  = 32'd0; last_wr_cyc[1]  = 32'd0;
        last_wr_cyc[2]  = 32'd0; last_wr_cyc[3]  = 32'd0;
    end

    // Read pipeline (CL=3, BL=4)
    reg        rd_pipe_v   [0:3];
    reg [1:0]  rd_pipe_ba  [0:3];
    reg [11:0] rd_pipe_row [0:3];
    reg [8:0]  rd_pipe_col [0:3];

    reg        rd_burst_on = 1'b0;
    reg [1:0]  rd_cur_ba   = 2'd0;
    reg [11:0] rd_cur_row  = 12'd0;
    reg [8:0]  rd_cur_col  = 9'd0;
    reg [1:0]  rd_beat     = 2'd0;

    reg        rd_oe       = 1'b0;
    reg [31:0] rd_dq_out   = 32'd0;

    // Write target handshake to DQS capture domain
    reg        wr_start_tog = 1'b0;
    reg [1:0]  wr_tgt_ba    = 2'd0;
    reg [11:0] wr_tgt_row   = 12'd0;
    reg [8:0]  wr_tgt_col   = 9'd0;

    integer k;
    initial begin
        for (k = 0; k < 4; k = k + 1) begin
            rd_pipe_v[k]   = 1'b0;
            rd_pipe_ba[k]  = 2'd0;
            rd_pipe_row[k] = 12'd0;
            rd_pipe_col[k] = 9'd0;
        end
    end

    wire [2:0] cmd = {lpddr_ras_n, lpddr_cas_n, lpddr_we_n};
    localparam [2:0]
        CMD_LMR  = 3'b000,
        CMD_REF  = 3'b001,
        CMD_PRE  = 3'b010,
        CMD_ACT  = 3'b011,
        CMD_WR   = 3'b100,
        CMD_RD   = 3'b101,
        CMD_NOP  = 3'b111;

    // -------------------------------------------------------------------------
    // Command Decode, Timing Checks & Read Output Drive
    // -------------------------------------------------------------------------
    always @(posedge lpddr_ck_p or negedge lpddr_ck_p) begin
        if (lpddr_ck_p === 1'b1) begin
            cyc_cnt <= cyc_cnt + 32'd1;

            if (init_ok && CHECK_TREFI != 0) begin
                if (ref_timer_cyc > 32'd390) begin // 390 * 20 ns = 7800 ns max tREFI
                    $display("LPDDR MODEL FAIL: tREFI violation (%0d cycles without REFRESH)", ref_timer_cyc);
                    $fatal(1);
                end
                ref_timer_cyc <= ref_timer_cyc + 32'd1;
            end

            // Advance Read CL=3 pipeline
            rd_pipe_v[3]   <= 1'b0;
            rd_pipe_v[2]   <= rd_pipe_v[3];
            rd_pipe_ba[2]  <= rd_pipe_ba[3];
            rd_pipe_row[2] <= rd_pipe_row[3];
            rd_pipe_col[2] <= rd_pipe_col[3];
            rd_pipe_v[1]   <= rd_pipe_v[2];
            rd_pipe_ba[1]  <= rd_pipe_ba[2];
            rd_pipe_row[1] <= rd_pipe_row[2];
            rd_pipe_col[1] <= rd_pipe_col[2];
            rd_pipe_v[0]   <= rd_pipe_v[1];
            rd_pipe_ba[0]  <= rd_pipe_ba[1];
            rd_pipe_row[0] <= rd_pipe_row[1];
            rd_pipe_col[0] <= rd_pipe_col[1];

            // Drive even read beats (Beat 0 at CL=3, Beat 2 one cycle later)
            if (rd_pipe_v[1]) begin
                rd_oe       <= 1'b1;
                rd_dq_out   <= mem[mem_index(rd_pipe_ba[1], rd_pipe_row[1], rd_pipe_col[1])];
                rd_burst_on <= 1'b1;
                rd_cur_ba   <= rd_pipe_ba[1];
                rd_cur_row  <= rd_pipe_row[1];
                rd_cur_col  <= rd_pipe_col[1];
                rd_beat     <= 2'd1;
            end else if (rd_burst_on && rd_beat == 2'd2) begin
                rd_oe     <= 1'b1;
                rd_dq_out <= mem[mem_index(rd_cur_ba, rd_cur_row,
                                           {rd_cur_col[8:2], rd_cur_col[1:0] + 2'd2})];
                rd_beat   <= 2'd3;
            end else begin
                rd_oe       <= 1'b0;
                rd_burst_on <= 1'b0;
            end

            // Command Handling (when CKE == 1)
            if (lpddr_cke === 1'b1) begin
                case (cmd)
                    CMD_NOP: ;

                    CMD_PRE: begin
                        if (seen_pre_all && (cyc_cnt - last_ref_cyc) < 32'd4 && init_ref_cnt != 0) begin
                            $display("LPDDR MODEL FAIL: tRFC violated before PRE");
                            $fatal(1);
                        end
                        last_pre_cyc <= cyc_cnt;
                        if (lpddr_a[10]) begin
                            bank_open    <= 4'b0000;
                            seen_pre_all <= 1'b1;
                        end else begin
                            if (bank_open[lpddr_ba]) begin
                                if ((cyc_cnt - last_act_cyc[lpddr_ba]) < 32'd3) begin
                                    $display("LPDDR MODEL FAIL: tRAS violated on bank %0d", lpddr_ba);
                                    $fatal(1);
                                end
                                if (last_wr_cyc[lpddr_ba] != 0 && (cyc_cnt - last_wr_cyc[lpddr_ba]) < 32'd3) begin
                                    $display("LPDDR MODEL FAIL: tWR violated on bank %0d", lpddr_ba);
                                    $fatal(1);
                                end
                            end
                            bank_open[lpddr_ba] <= 1'b0;
                        end
                    end

                    CMD_REF: begin
                        if (!seen_pre_all || bank_open != 4'b0000) begin
                            $display("LPDDR MODEL FAIL: REFRESH with open banks or before PRECHARGE ALL");
                            $fatal(1);
                        end
                        if ((cyc_cnt - last_pre_cyc) < 32'd1) begin
                            $display("LPDDR MODEL FAIL: tRP violated before REF");
                            $fatal(1);
                        end
                        if (init_ref_cnt != 0 && (cyc_cnt - last_ref_cyc) < 32'd4) begin
                            $display("LPDDR MODEL FAIL: back-to-back tRFC violated");
                            $fatal(1);
                        end
                        last_ref_cyc  <= cyc_cnt;
                        ref_timer_cyc <= 32'd0;
                        if (init_ref_cnt < 4'd15)
                            init_ref_cnt <= init_ref_cnt + 4'd1;
                    end

                    CMD_LMR: begin
                        if (!seen_pre_all || bank_open != 4'b0000) begin
                            $display("LPDDR MODEL FAIL: LMR with open banks");
                            $fatal(1);
                        end
                        last_lmr_cyc <= cyc_cnt;
                        if (lpddr_ba == 2'b00) begin
                            if (lpddr_a !== 12'h032) begin
                                $display("LPDDR MODEL FAIL: unexpected MR value %03x (expect 032 BL4/CL3)", lpddr_a);
                                $fatal(1);
                            end
                            seen_lmr <= 1'b1;
                        end else if (lpddr_ba == 2'b10) begin
                            seen_emrs <= 1'b1;
                            if (seen_pre_all && init_ref_cnt >= 4'd2 && seen_lmr)
                                init_ok <= 1'b1;
                        end
                    end

                    CMD_ACT: begin
                        if (!init_ok) begin
                            $display("LPDDR MODEL FAIL: ACTIVATE before JEDEC init completed");
                            $fatal(1);
                        end
                        if ((cyc_cnt - last_pre_cyc) < 32'd1 || (cyc_cnt - last_ref_cyc) < 32'd4) begin
                            $display("LPDDR MODEL FAIL: tRP/tRFC violated before ACTIVATE");
                            $fatal(1);
                        end
                        if (bank_open[lpddr_ba]) begin
                            $display("LPDDR MODEL FAIL: ACTIVATE on already-open bank %0d", lpddr_ba);
                            $fatal(1);
                        end
                        bank_open[lpddr_ba]    <= 1'b1;
                        open_row[lpddr_ba]     <= lpddr_a;
                        last_act_cyc[lpddr_ba] <= cyc_cnt;
                    end

                    CMD_WR: begin
                        if (!bank_open[lpddr_ba]) begin
                            $display("LPDDR MODEL FAIL: WRITE to closed bank %0d", lpddr_ba);
                            $fatal(1);
                        end
                        if ((cyc_cnt - last_act_cyc[lpddr_ba]) < 32'd1) begin
                            $display("LPDDR MODEL FAIL: tRCD violated on WRITE");
                            $fatal(1);
                        end
                        last_wr_cyc[lpddr_ba] <= cyc_cnt;
                        wr_tgt_ba             <= lpddr_ba;
                        wr_tgt_row            <= open_row[lpddr_ba];
                        wr_tgt_col            <= lpddr_a[8:0];
                        wr_start_tog          <= ~wr_start_tog;
                    end

                    CMD_RD: begin
                        if (!bank_open[lpddr_ba]) begin
                            $display("LPDDR MODEL FAIL: READ to closed bank %0d", lpddr_ba);
                            $fatal(1);
                        end
                        if ((cyc_cnt - last_act_cyc[lpddr_ba]) < 32'd1) begin
                            $display("LPDDR MODEL FAIL: tRCD violated on READ");
                            $fatal(1);
                        end
                        rd_pipe_v[3]   <= 1'b1;
                        rd_pipe_ba[3]  <= lpddr_ba;
                        rd_pipe_row[3] <= open_row[lpddr_ba];
                        rd_pipe_col[3] <= lpddr_a[8:0];
                    end

                    default: ;
                endcase
            end
        end else if (lpddr_ck_p === 1'b0) begin
            // Drive odd read beats (Beat 1, Beat 3) on falling lpddr_ck_p
            if (rd_burst_on && (rd_beat == 2'd1 || rd_beat == 2'd3)) begin
                rd_oe     <= 1'b1;
                rd_dq_out <= mem[mem_index(rd_cur_ba, rd_cur_row,
                                           {rd_cur_col[8:2], rd_cur_col[1:0] + rd_beat})];
                if (rd_beat == 2'd1)
                    rd_beat <= 2'd2;
                else
                    rd_burst_on <= 1'b0;
            end else begin
                rd_oe <= 1'b0;
            end
        end
    end

`ifndef VERILATOR
    wire        #(4.5) oe_dly = rd_oe;
    wire [31:0] #(4.5) dq_dly = rd_dq_out;
    assign lpddr_dq = oe_dly ? dq_dly : 32'hzzzz_zzzz;
`else
    assign lpddr_dq = rd_oe ? rd_dq_out : 32'hzzzz_zzzz;
`endif

    // -------------------------------------------------------------------------
    // Write DQS DDR Capture + Per-Byte DM[3:0] Masking
    // -------------------------------------------------------------------------
    reg       dqs_ack_tog = 1'b0;
    reg [2:0] dqs_beat    = 3'd4;
    reg [8:0] cap_col;
    reg [IDX_BITS-1:0] cap_idx;

    always @(posedge lpddr_dqs[0] or negedge lpddr_dqs[0]) begin
        if (lpddr_dqs[0] === 1'b1) begin
            if (dqs_ack_tog != wr_start_tog) begin
                // Beat 0 of new WRITE burst
                dqs_ack_tog <= wr_start_tog;
                dqs_beat    <= 3'd1;
                cap_idx = mem_index(wr_tgt_ba, wr_tgt_row, wr_tgt_col);
                if (!lpddr_dm[0]) mem[cap_idx][7:0]   <= lpddr_dq[7:0];
                if (!lpddr_dm[1]) mem[cap_idx][15:8]  <= lpddr_dq[15:8];
                if (!lpddr_dm[2]) mem[cap_idx][23:16] <= lpddr_dq[23:16];
                if (!lpddr_dm[3]) mem[cap_idx][31:24] <= lpddr_dq[31:24];
            end else if (dqs_beat == 3'd2) begin
                // Beat 2
                dqs_beat <= 3'd3;
                cap_col  = {wr_tgt_col[8:2], wr_tgt_col[1:0] + 2'd2};
                cap_idx  = mem_index(wr_tgt_ba, wr_tgt_row, cap_col);
                if (!lpddr_dm[0]) mem[cap_idx][7:0]   <= lpddr_dq[7:0];
                if (!lpddr_dm[1]) mem[cap_idx][15:8]  <= lpddr_dq[15:8];
                if (!lpddr_dm[2]) mem[cap_idx][23:16] <= lpddr_dq[23:16];
                if (!lpddr_dm[3]) mem[cap_idx][31:24] <= lpddr_dq[31:24];
            end
        end else if (lpddr_dqs[0] === 1'b0) begin
            if (dqs_ack_tog == wr_start_tog && (dqs_beat == 3'd1 || dqs_beat == 3'd3)) begin
                // Beat 1 or Beat 3
                cap_col = {wr_tgt_col[8:2], wr_tgt_col[1:0] + ((dqs_beat == 3'd1) ? 2'd1 : 2'd3)};
                cap_idx = mem_index(wr_tgt_ba, wr_tgt_row, cap_col);
                if (!lpddr_dm[0]) mem[cap_idx][7:0]   <= lpddr_dq[7:0];
                if (!lpddr_dm[1]) mem[cap_idx][15:8]  <= lpddr_dq[15:8];
                if (!lpddr_dm[2]) mem[cap_idx][23:16] <= lpddr_dq[23:16];
                if (!lpddr_dm[3]) mem[cap_idx][31:24] <= lpddr_dq[31:24];
                dqs_beat <= (dqs_beat == 3'd1) ? 3'd2 : 3'd4;
            end
        end
    end

endmodule
