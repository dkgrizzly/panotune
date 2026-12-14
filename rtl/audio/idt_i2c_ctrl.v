// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room IDT ICS307M Serializer + WM8750BL Open-Drain I2C Master (0x1000_3000)

`timescale 1ns / 1ps

module idt_i2c_ctrl #(
    parameter integer CLK_MHZ           = 25,
    parameter integer INTERNAL_MCLK_SEL = 0
) (
    input  wire        clk,
    input  wire        rst_n,

    // AHB-Lite Slave (4 KB @ 0x1000_3000)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    // IDT ICS307M Clock Synthesizer Interface
    input  wire        audio_mclk_in,
    output reg         idt_sclk,
    output reg         idt_data,
    output reg         idt_strobe,
    output reg         mclk_sel_44k1,

    // Audio Codec Open-Drain I2C Interface (WM8750BL)
    inout  wire        audio_scl,
    inout  wire        audio_sda
`ifdef VERILATOR
    ,
    input  wire        sim_audio_scl_i,
    output wire        sim_audio_scl_oe_n,
    input  wire        sim_audio_sda_i,
    output wire        sim_audio_sda_oe_n
`endif
);

    // -------------------------------------------------------------------------
    // Pad Buffers & Input Synchronizers
    // -------------------------------------------------------------------------
    reg  scl_oe_n = 1'b1;
    reg  sda_oe_n = 1'b1;
    wire scl_i;
    wire sda_i;

`ifdef SIMULATION
`ifdef VERILATOR
    assign audio_scl          = 1'b0;
    assign audio_sda          = 1'b0;
    assign scl_i              = sim_audio_scl_i;
    assign sim_audio_scl_oe_n = scl_oe_n;
    assign sda_i              = sim_audio_sda_i;
    assign sim_audio_sda_oe_n = sda_oe_n;
`else
    assign audio_scl = scl_oe_n ? 1'bz : 1'b0;
    assign scl_i     = audio_scl;
    assign audio_sda = sda_oe_n ? 1'bz : 1'b0;
    assign sda_i     = audio_sda;
`endif
`else
    IOBUF u_iobuf_audio_scl (
        .I  (1'b0),
        .O  (scl_i),
        .T  (scl_oe_n),
        .IO (audio_scl)
    );

    IOBUF u_iobuf_audio_sda (
        .I  (1'b0),
        .O  (sda_i),
        .T  (sda_oe_n),
        .IO (audio_sda)
    );
`endif

    (* ASYNC_REG = "TRUE" *) reg [1:0] scl_sync = 2'b11;
    (* ASYNC_REG = "TRUE" *) reg [1:0] sda_sync = 2'b11;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            scl_sync <= 2'b11;
            sda_sync <= 2'b11;
        end else begin
            scl_sync <= {scl_sync[0], scl_i};
            sda_sync <= {sda_sync[0], sda_i};
        end
    end

    // -------------------------------------------------------------------------
    // Live audio_mclk_in Frequency Counter (Gray CDC into clk_25, 1024-cycle window)
    // -------------------------------------------------------------------------
    reg [15:0] mclk_cnt    = 16'd0;
    reg [15:0] mclk_gray_q = 16'd0;
    always @(posedge audio_mclk_in or negedge rst_n) begin
        if (!rst_n) begin
            mclk_cnt    <= 16'd0;
            mclk_gray_q <= 16'd0;
        end else begin
            mclk_cnt    <= mclk_cnt + 16'd1;
            mclk_gray_q <= mclk_cnt ^ (mclk_cnt >> 1);
        end
    end

    (* ASYNC_REG = "TRUE" *) reg [15:0] mclk_gray_s0 = 16'd0;
    (* ASYNC_REG = "TRUE" *) reg [15:0] mclk_gray_s1 = 16'd0;
    reg [15:0] mclk_prev_bin = 16'd0;
    reg [15:0] mclk_edge_cnt = 16'd0;
    reg [10:0] win_cnt       = 11'd0;
    localparam [10:0] WIN_MAX = (CLK_MHZ >= 50) ? 11'h7FF : 11'h3FF;

    function [15:0] gray2bin16;
        input [15:0] g;
        integer idx;
        begin
            gray2bin16[15] = g[15];
            for (idx = 14; idx >= 0; idx = idx - 1)
                gray2bin16[idx] = gray2bin16[idx + 1] ^ g[idx];
        end
    endfunction

    wire [15:0] mclk_bin_now = gray2bin16(mclk_gray_s1);

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            mclk_gray_s0  <= 16'd0;
            mclk_gray_s1  <= 16'd0;
            mclk_prev_bin <= 16'd0;
            mclk_edge_cnt <= 16'd0;
            win_cnt       <= 11'd0;
        end else begin
            mclk_gray_s0 <= mclk_gray_q;
            mclk_gray_s1 <= mclk_gray_s0;
            if (win_cnt == WIN_MAX) begin
                win_cnt       <= 11'd0;
                mclk_edge_cnt <= mclk_bin_now - mclk_prev_bin;
                mclk_prev_bin <= mclk_bin_now;
            end else begin
                win_cnt <= win_cnt + 11'd1;
            end
        end
    end

    // -------------------------------------------------------------------------
    // AHB-Lite Interface Registers
    // -------------------------------------------------------------------------
    reg        dph_act    = 1'b0;
    reg        dph_wr     = 1'b0;
    reg [5:2]  dph_addr   = 4'd0;

    localparam [7:0] DEFAULT_I2C_DIV = (CLK_MHZ >= 50) ? 8'd124 : 8'd62;

    reg [23:0] idt_word   = 24'd0;
    reg        idt_start  = 1'b0;
    reg [7:0]  i2c_div    = DEFAULT_I2C_DIV; // ~99 kHz @ 25/50 MHz
    reg [11:0] i2c_cmd_q  = 12'd0;
    reg        i2c_start  = 1'b0;

    // IDT ICS307M Serializer State
    localparam [1:0]
        IDT_IDLE   = 2'd0,
        IDT_SHIFT  = 2'd1,
        IDT_STROBE = 2'd2;

    reg [1:0]  idt_st     = IDT_IDLE;
    reg [3:0]  idt_tcnt   = 4'd0;
    reg [4:0]  idt_bit    = 5'd0;
    reg        idt_clk_ph = 1'b0;
    reg [23:0] idt_shreg  = 24'd0;
    wire       idt_busy   = idt_start || (idt_st != IDT_IDLE);

    // I2C Master State
    localparam [2:0]
        I2C_IDLE  = 3'd0,
        I2C_START = 3'd1,
        I2C_STOP  = 3'd2,
        I2C_WRITE = 3'd3,
        I2C_READ  = 3'd4;

    reg [2:0]  i2c_st     = I2C_IDLE;
    reg [7:0]  i2c_divcnt = 8'd0;
    reg [1:0]  i2c_phase  = 2'd0;
    reg [3:0]  i2c_bitidx = 4'd0;
    reg [7:0]  i2c_txsh   = 8'd0;
    reg [7:0]  i2c_rxsh   = 8'd0;
    reg        i2c_ackout = 1'b0;
    reg        i2c_ackerr = 1'b0;
    wire       i2c_busy   = i2c_start || (i2c_st != I2C_IDLE);

    assign hreadyout = 1'b1;
    assign hresp     = 1'b0;

    initial begin
        idt_sclk      = 1'b0;
        idt_data      = 1'b0;
        idt_strobe    = 1'b0;
        mclk_sel_44k1 = 1'b0;
    end

    always @(*) begin
        case (dph_addr)
            4'h0: hrdata = {8'd0, idt_word};
            4'h1: hrdata = {mclk_edge_cnt, 15'd0, idt_busy};
            4'h4: hrdata = {24'd0, i2c_div};
            4'h5: hrdata = {20'd0, i2c_cmd_q};
            4'h6: hrdata = {20'd0, sda_sync[1], scl_sync[1], i2c_ackerr, i2c_busy, i2c_rxsh};
            default: hrdata = 32'd0;
        endcase
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            dph_act    <= 1'b0;
            dph_wr     <= 1'b0;
            dph_addr   <= 4'd0;

            idt_word   <= 24'd0;
            idt_start  <= 1'b0;
            idt_st     <= IDT_IDLE;
            idt_tcnt   <= 4'd0;
            idt_bit    <= 5'd0;
            idt_clk_ph <= 1'b0;
            idt_shreg  <= 24'd0;
            idt_sclk      <= 1'b0;
            idt_data      <= 1'b0;
            idt_strobe    <= 1'b0;
            mclk_sel_44k1 <= 1'b0;

            i2c_div    <= DEFAULT_I2C_DIV;
            i2c_cmd_q  <= 12'd0;
            i2c_start  <= 1'b0;
            i2c_st     <= I2C_IDLE;
            i2c_divcnt <= 8'd0;
            i2c_phase  <= 2'd0;
            i2c_bitidx <= 4'd0;
            i2c_txsh   <= 8'd0;
            i2c_rxsh   <= 8'd0;
            i2c_ackout <= 1'b0;
            i2c_ackerr <= 1'b0;
            scl_oe_n   <= 1'b1;
            sda_oe_n   <= 1'b1;
        end else begin
            idt_start <= 1'b0;
            i2c_start <= 1'b0;

            if (hready_in) begin
                dph_act  <= hsel && htrans[1];
                dph_wr   <= hwrite;
                dph_addr <= haddr[5:2];
            end

            if (dph_act && dph_wr) begin
                case (dph_addr)
                    4'h0: begin // 0x00 IDT_WORD
                        idt_word      <= hwdata[23:0];
                        mclk_sel_44k1 <= (hwdata[23:0] == 24'h3243CA);
                        if (INTERNAL_MCLK_SEL == 0)
                            idt_start <= 1'b1;
                    end
                    4'h4: begin // 0x10 I2C_CTRL
                        i2c_div <= hwdata[7:0];
                    end
                    4'h5: begin // 0x14 I2C_CMD
                        i2c_cmd_q <= hwdata[11:0];
                        if (hwdata[10:8] != 3'd0)
                            i2c_start <= 1'b1;
                    end
                    default: begin end
                endcase
            end

            // -----------------------------------------------------------------
            // IDT ICS307M 24-bit MSB-first Serializer
            // -----------------------------------------------------------------
            case (idt_st)
                IDT_IDLE: begin
                    idt_sclk   <= 1'b0;
                    idt_strobe <= 1'b0;
                    if (idt_start) begin
                        idt_shreg  <= idt_word;
                        idt_data   <= idt_word[23];
                        idt_bit    <= 5'd23;
                        idt_tcnt   <= 4'd0;
                        idt_clk_ph <= 1'b0;
                        idt_st     <= IDT_SHIFT;
                    end
                end

                IDT_SHIFT: begin
                    if (idt_tcnt == 4'hF) begin
                        idt_tcnt <= 4'd0;
                        if (!idt_clk_ph) begin
                            idt_sclk   <= 1'b1;
                            idt_clk_ph <= 1'b1;
                        end else begin
                            idt_sclk   <= 1'b0;
                            idt_clk_ph <= 1'b0;
                            if (idt_bit == 5'd0) begin
                                idt_st <= IDT_STROBE;
                            end else begin
                                idt_bit   <= idt_bit - 5'd1;
                                idt_shreg <= {idt_shreg[22:0], 1'b0};
                                idt_data  <= idt_shreg[22];
                            end
                        end
                    end else begin
                        idt_tcnt <= idt_tcnt + 4'd1;
                    end
                end

                IDT_STROBE: begin
                    if (idt_tcnt == 4'hF) begin
                        idt_tcnt <= 4'd0;
                        if (!idt_clk_ph) begin
                            idt_strobe <= 1'b1;
                            idt_clk_ph <= 1'b1;
                        end else begin
                            idt_strobe <= 1'b0;
                            idt_clk_ph <= 1'b0;
                            idt_st     <= IDT_IDLE;
                        end
                    end else begin
                        idt_tcnt <= idt_tcnt + 4'd1;
                    end
                end

                default: idt_st <= IDT_IDLE;
            endcase

            // -----------------------------------------------------------------
            // Byte-Level Open-Drain I2C Master
            // -----------------------------------------------------------------
            if (i2c_st == I2C_IDLE) begin
                if (i2c_start) begin
                    i2c_divcnt <= i2c_div;
                    i2c_phase  <= 2'd0;
                    i2c_bitidx <= 4'd0;
                    case (i2c_cmd_q[10:8])
                        3'd1: begin // START / ReSTART
                            sda_oe_n <= 1'b1;
                            i2c_st   <= I2C_START;
                        end
                        3'd2: begin // STOP
                            scl_oe_n <= 1'b0;
                            sda_oe_n <= 1'b0;
                            i2c_st   <= I2C_STOP;
                        end
                        3'd3: begin // WRITE
                            i2c_txsh <= i2c_cmd_q[7:0];
                            scl_oe_n <= 1'b0;
                            sda_oe_n <= i2c_cmd_q[7] ? 1'b1 : 1'b0;
                            i2c_st   <= I2C_WRITE;
                        end
                        3'd4: begin // READ
                            i2c_rxsh   <= 8'd0;
                            i2c_ackout <= i2c_cmd_q[11];
                            scl_oe_n   <= 1'b0;
                            sda_oe_n   <= 1'b1;
                            i2c_st     <= I2C_READ;
                        end
                        default: i2c_st <= I2C_IDLE;
                    endcase
                end
            end else if (i2c_divcnt != 8'd0) begin
                i2c_divcnt <= i2c_divcnt - 8'd1;
            end else begin
                i2c_divcnt <= i2c_div;
                case (i2c_st)
                    I2C_START: begin
                        case (i2c_phase)
                            2'd0: begin scl_oe_n <= 1'b1; i2c_phase <= 2'd1; end
                            2'd1: begin sda_oe_n <= 1'b0; i2c_phase <= 2'd2; end
                            2'd2: begin scl_oe_n <= 1'b0; i2c_phase <= 2'd3; end
                            2'd3: begin i2c_st   <= I2C_IDLE; end
                        endcase
                    end

                    I2C_STOP: begin
                        case (i2c_phase)
                            2'd0: begin scl_oe_n <= 1'b1; i2c_phase <= 2'd1; end
                            2'd1: begin sda_oe_n <= 1'b1; i2c_phase <= 2'd2; end
                            2'd2: begin i2c_st   <= I2C_IDLE; end
                            default: i2c_st <= I2C_IDLE;
                        endcase
                    end

                    I2C_WRITE: begin
                        case (i2c_phase)
                            2'd0: begin scl_oe_n <= 1'b1; i2c_phase <= 2'd1; end
                            2'd1: begin
                                if (i2c_bitidx == 4'd8)
                                    i2c_ackerr <= sda_sync[1];
                                i2c_phase <= 2'd2;
                            end
                            2'd2: begin scl_oe_n <= 1'b0; i2c_phase <= 2'd3; end
                            2'd3: begin
                                if (i2c_bitidx == 4'd8) begin
                                    sda_oe_n <= 1'b1;
                                    i2c_st   <= I2C_IDLE;
                                end else begin
                                    i2c_bitidx <= i2c_bitidx + 4'd1;
                                    if (i2c_bitidx == 4'd7) begin
                                        sda_oe_n <= 1'b1; // release SDA for slave ACK
                                    end else begin
                                        i2c_txsh <= {i2c_txsh[6:0], 1'b0};
                                        sda_oe_n <= i2c_txsh[6] ? 1'b1 : 1'b0;
                                    end
                                    i2c_phase <= 2'd0;
                                end
                            end
                        endcase
                    end

                    I2C_READ: begin
                        case (i2c_phase)
                            2'd0: begin scl_oe_n <= 1'b1; i2c_phase <= 2'd1; end
                            2'd1: begin
                                if (i2c_bitidx < 4'd8)
                                    i2c_rxsh <= {i2c_rxsh[6:0], sda_sync[1]};
                                i2c_phase <= 2'd2;
                            end
                            2'd2: begin scl_oe_n <= 1'b0; i2c_phase <= 2'd3; end
                            2'd3: begin
                                if (i2c_bitidx == 4'd8) begin
                                    sda_oe_n <= 1'b1;
                                    i2c_st   <= I2C_IDLE;
                                end else begin
                                    i2c_bitidx <= i2c_bitidx + 4'd1;
                                    if (i2c_bitidx == 4'd7)
                                        sda_oe_n <= i2c_ackout ? 1'b1 : 1'b0;
                                    else
                                        sda_oe_n <= 1'b1;
                                    i2c_phase <= 2'd0;
                                end
                            end
                        endcase
                    end

                    default: i2c_st <= I2C_IDLE;
                endcase
            end
        end
    end

endmodule
