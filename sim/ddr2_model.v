// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Behavioral JEDEC DDR2 SDRAM Model (MT47H32M16, 4 banks x 16-bit, CL=3, BL=4, WL=2)

`timescale 1ns / 1ps

module ddr2_model #(
    parameter integer ROW_BITS_SIM = 5,
    parameter integer CHECK_TREFI  = 1
) (
    input  wire        ck_p,
    input  wire        ck_n,
    input  wire        cke,
    input  wire        odt,
    input  wire        ras_n,
    input  wire        cas_n,
    input  wire        we_n,
    input  wire [2:0]  ba,
    input  wire [12:0] a,
    input  wire [1:0]  dm,
    inout  wire [15:0] dq,
    inout  wire [1:0]  dqs_p,
    inout  wire [1:0]  dqs_n
);

    localparam integer SIM_ROWS  = (1 << ROW_BITS_SIM);
    localparam integer MEM_WORDS = 4 * SIM_ROWS * 1024;
    localparam integer IDX_BITS  = ROW_BITS_SIM + 12;

    reg [15:0] mem [0:MEM_WORDS-1];
    integer init_idx;
    initial begin
        for (init_idx = 0; init_idx < MEM_WORDS; init_idx = init_idx + 1)
            mem[init_idx] = 16'h0000;
    end

    function [IDX_BITS-1:0] mem_index;
        input [1:0]  bank;
        input [12:0] row;
        input [9:0]  col;
        reg [12:0] rfold;
        begin
            if (ROW_BITS_SIM == 5)
                rfold = {8'd0, row[4:0] ^ row[9:5] ^ {2'b00, row[12:10]}};
            else
                rfold = row;
            mem_index = {bank, rfold[ROW_BITS_SIM-1:0], col};
        end
    endfunction

    reg        seen_pre1 = 1'b0;
    reg [3:0]  init_refs = 4'd0;
    reg        init_mr   = 1'b0;
    reg        init_emr1 = 1'b0;
    reg        init_emr2 = 1'b0;
    reg        init_emr3 = 1'b0;
    reg        init_ok   = 1'b0;

    reg [3:0]  bank_open = 4'b0000;
    reg [12:0] open_row [0:3];

    reg [31:0] cyc_cnt       = 32'd0;
    reg [31:0] last_pre_cyc  = 32'd0;
    reg [31:0] last_ref_cyc  = 32'd0;
    reg [31:0] last_act_cyc [0:3];
    reg [31:0] last_wr_cyc  [0:3];
    reg [31:0] ref_timer_cyc = 32'd0;

    initial begin
        open_row[0] = 13'd0; open_row[1] = 13'd0;
        open_row[2] = 13'd0; open_row[3] = 13'd0;
        last_act_cyc[0] = 32'd0; last_act_cyc[1] = 32'd0;
        last_act_cyc[2] = 32'd0; last_act_cyc[3] = 32'd0;
        last_wr_cyc[0]  = 32'd0; last_wr_cyc[1]  = 32'd0;
        last_wr_cyc[2]  = 32'd0; last_wr_cyc[3]  = 32'd0;
    end

    reg        rd_pipe_v   [0:3];
    reg [1:0]  rd_pipe_ba  [0:3];
    reg [12:0] rd_pipe_row [0:3];
    reg [9:0]  rd_pipe_col [0:3];

    reg        rd_burst_on = 1'b0;
    reg [1:0]  rd_cur_ba   = 2'd0;
    reg [12:0] rd_cur_row  = 13'd0;
    reg [9:0]  rd_cur_col  = 10'd0;
    reg [1:0]  rd_beat     = 2'd0;
    reg        rd_oe       = 1'b0;
    reg [15:0] rd_dq_out   = 16'd0;

    reg        wr_start_tog = 1'b0;
    reg [1:0]  wr_tgt_ba    = 2'd0;
    reg [12:0] wr_tgt_row   = 13'd0;
    reg [9:0]  wr_tgt_col   = 10'd0;

    integer k;
    initial begin
        for (k = 0; k < 4; k = k + 1) begin
            rd_pipe_v[k] = 1'b0; rd_pipe_ba[k] = 2'd0;
            rd_pipe_row[k] = 13'd0; rd_pipe_col[k] = 10'd0;
        end
    end

    wire [2:0] cmd = {ras_n, cas_n, we_n};
    localparam [2:0]
        CMD_LMR = 3'b000,
        CMD_REF = 3'b001,
        CMD_PRE = 3'b010,
        CMD_ACT = 3'b011,
        CMD_WR  = 3'b100,
        CMD_RD  = 3'b101;

    always @(posedge ck_p or negedge ck_p) begin
        if (ck_p === 1'b1) begin
            cyc_cnt <= cyc_cnt + 32'd1;

            if (init_ok && CHECK_TREFI != 0) begin
                if (ref_timer_cyc > 32'd390) begin
                    $display("DDR2 MODEL FAIL: tREFI violation (%0d cycles)", ref_timer_cyc);
                    $fatal(1);
                end
                ref_timer_cyc <= ref_timer_cyc + 32'd1;
            end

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
                                           {rd_cur_col[9:2], rd_cur_col[1:0] + 2'd2})];
                rd_beat   <= 2'd3;
            end else begin
                rd_oe       <= 1'b0;
                rd_burst_on <= 1'b0;
            end

            if (cke === 1'b1) begin
                case (cmd)
                    CMD_PRE: begin
                        last_pre_cyc <= cyc_cnt;
                        if (a[10]) begin
                            bank_open <= 4'b0000;
                            seen_pre1 <= 1'b1;
                        end else begin
                            if (bank_open[ba[1:0]] && last_wr_cyc[ba[1:0]] != 0 &&
                                (cyc_cnt - last_wr_cyc[ba[1:0]]) < 32'd3) begin
                                $display("DDR2 MODEL FAIL: tWR violated on bank %0d", ba[1:0]);
                                $fatal(1);
                            end
                            bank_open[ba[1:0]] <= 1'b0;
                        end
                    end

                    CMD_REF: begin
                        if (!seen_pre1 || bank_open != 4'b0000) begin
                            $display("DDR2 MODEL FAIL: REFRESH invalid bank state");
                            $fatal(1);
                        end
                        last_ref_cyc  <= cyc_cnt;
                        ref_timer_cyc <= 32'd0;
                        if (init_refs < 4'd15)
                            init_refs <= init_refs + 4'd1;
                    end

                    CMD_LMR: begin
                        if (!seen_pre1 || bank_open != 4'b0000) begin
                            $display("DDR2 MODEL FAIL: LMR invalid bank state");
                            $fatal(1);
                        end
                        case (ba[1:0])
                            2'b00: init_mr   <= 1'b1;
                            2'b01: begin
                                init_emr1 <= 1'b1;
                                if (init_mr && init_emr2 && init_emr3 && init_refs >= 4'd2 && a[9:7] == 3'b000)
                                    init_ok <= 1'b1;
                            end
                            2'b10: init_emr2 <= 1'b1;
                            2'b11: init_emr3 <= 1'b1;
                        endcase
                    end

                    CMD_ACT: begin
                        if (!init_ok) begin
                            $display("DDR2 MODEL FAIL: ACTIVATE before init_ok");
                            $fatal(1);
                        end
                        bank_open[ba[1:0]]    <= 1'b1;
                        open_row[ba[1:0]]     <= a;
                        last_act_cyc[ba[1:0]] <= cyc_cnt;
                    end

                    CMD_WR: begin
                        if (!bank_open[ba[1:0]]) begin
                            $display("DDR2 MODEL FAIL: WRITE to closed bank");
                            $fatal(1);
                        end
                        last_wr_cyc[ba[1:0]] <= cyc_cnt;
                        wr_tgt_ba            <= ba[1:0];
                        wr_tgt_row           <= open_row[ba[1:0]];
                        wr_tgt_col           <= a[9:0];
                        wr_start_tog         <= ~wr_start_tog;
                    end

                    CMD_RD: begin
                        if (!bank_open[ba[1:0]]) begin
                            $display("DDR2 MODEL FAIL: READ to closed bank");
                            $fatal(1);
                        end
                        rd_pipe_v[3]   <= 1'b1;
                        rd_pipe_ba[3]  <= ba[1:0];
                        rd_pipe_row[3] <= open_row[ba[1:0]];
                        rd_pipe_col[3] <= a[9:0];
                    end

                    default: ;
                endcase
            end
        end else if (ck_p === 1'b0) begin
            if (rd_burst_on && (rd_beat == 2'd1 || rd_beat == 2'd3)) begin
                rd_oe     <= 1'b1;
                rd_dq_out <= mem[mem_index(rd_cur_ba, rd_cur_row,
                                           {rd_cur_col[9:2], rd_cur_col[1:0] + rd_beat})];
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
    wire [15:0] #(4.5) dq_dly = rd_dq_out;
    assign dq = oe_dly ? dq_dly : 16'hzzzz;
`else
    assign dq = rd_oe ? rd_dq_out : 16'hzzzz;
`endif
    assign dqs_p = 2'bzz;
    assign dqs_n = 2'bzz;

    reg        dqs_ack_tog = 1'b0;
    reg [2:0]  dqs_beat    = 3'd4;
    reg [9:0]  cap_col;
    reg [IDX_BITS-1:0] cap_idx;

    always @(posedge dqs_p[0] or negedge dqs_p[0]) begin
        if (dqs_p[0] === 1'b1) begin
            if (dqs_ack_tog != wr_start_tog) begin
                dqs_ack_tog <= wr_start_tog;
                dqs_beat    <= 3'd1;
                cap_idx = mem_index(wr_tgt_ba, wr_tgt_row, wr_tgt_col);
                if (!dm[0]) mem[cap_idx][7:0]  <= dq[7:0];
                if (!dm[1]) mem[cap_idx][15:8] <= dq[15:8];
            end else if (dqs_beat == 3'd2) begin
                dqs_beat <= 3'd3;
                cap_col  = {wr_tgt_col[9:2], wr_tgt_col[1:0] + 2'd2};
                cap_idx  = mem_index(wr_tgt_ba, wr_tgt_row, cap_col);
                if (!dm[0]) mem[cap_idx][7:0]  <= dq[7:0];
                if (!dm[1]) mem[cap_idx][15:8] <= dq[15:8];
            end
        end else if (dqs_p[0] === 1'b0) begin
            if (dqs_ack_tog == wr_start_tog && (dqs_beat == 3'd1 || dqs_beat == 3'd3)) begin
                cap_col = {wr_tgt_col[9:2], wr_tgt_col[1:0] + ((dqs_beat == 3'd1) ? 2'd1 : 2'd3)};
                cap_idx = mem_index(wr_tgt_ba, wr_tgt_row, cap_col);
                if (!dm[0]) mem[cap_idx][7:0]  <= dq[7:0];
                if (!dm[1]) mem[cap_idx][15:8] <= dq[15:8];
                dqs_beat <= (dqs_beat == 3'd1) ? 3'd2 : 3'd4;
            end
        end
    end

endmodule
