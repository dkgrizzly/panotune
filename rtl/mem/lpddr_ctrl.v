// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Mobile LPDDR Controller (MT46H8M32LFB5-6, 32 MB @ 50 MHz DDR / 25 MHz Bus)

`timescale 1ns / 1ps

module lpddr_ctrl #(
    parameter integer SIM_FAST_INIT = 0
) (
    // 25 MHz Synchronous SoC / Cache Bus Domain
    input  wire        clk_25,
    input  wire        rst_n,

    // 50 MHz LPDDR Controller + 100 MHz Single-Clock SDR IOB PHY Domain
    input  wire        clk_100,
    input  wire        clk_50,
    input  wire [2:0]  rd_tap,

    // Status & PanoTune Memory Bus Slave (clk_25 domain)
    output wire        mem_init_done,
    input  wire        mem_req,
    input  wire        mem_we,
    input  wire        mem_burst,
    input  wire [24:2] mem_addr,
    input  wire [31:0] mem_wdata,
    input  wire [3:0]  mem_wstrb,
    output reg  [31:0] mem_rdata,
    output reg         mem_rvalid,
    output wire        mem_ready,

    // Mobile LPDDR External Pads (Bank 1.8V)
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
    inout  wire [3:0]  lpddr_dqs
);

    // -------------------------------------------------------------------------
    // Timing Constants @ 50 MHz (tCK = 20 ns)
    // -------------------------------------------------------------------------
    localparam [15:0] INIT_WAIT_CYCLES = (SIM_FAST_INIT != 0) ? 16'd32 : 16'd10200; // >200 us
    localparam [8:0]  TREFI_CYCLES     = 9'd360; // 7.20 us <= 7.8 us max

    localparam [3:0]
        WAIT_TRP  = 4'd1, // 2 clk_50 (40 ns >= 18 ns)
        WAIT_TRCD = 4'd1, // 2 clk_50 (40 ns >= 18 ns)
        WAIT_TRFC = 4'd4, // 5 clk_50 (100 ns >= 72 ns)
        WAIT_TMRD = 4'd1, // 2 clk_50 (40 ns >= 2 tCK)
        WAIT_TWR  = 4'd2; // 3 clk_50 post-write margin (>= 40 ns)

    // Mode Registers: BL=4, Sequential, CL=3
    localparam [11:0] LMR_VAL  = 12'h032;
    localparam [11:0] EMRS_VAL = 12'h000;

    // -------------------------------------------------------------------------
    // Reset Synchronizer into clk_50 Domain
    // -------------------------------------------------------------------------
    reg rst_sync1 = 1'b0;
    reg rst_50_n  = 1'b0;

    always @(posedge clk_50 or negedge rst_n) begin
        if (!rst_n) begin
            rst_sync1 <= 1'b0;
            rst_50_n  <= 1'b0;
        end else begin
            rst_sync1 <= 1'b1;
            rst_50_n  <= rst_sync1;
        end
    end

    // -------------------------------------------------------------------------
    // clk_25 Bus Bridge
    // -------------------------------------------------------------------------
    reg        init_done_50 = 1'b0;
    reg        init_done_25 = 1'b0;

    reg        busy_25      = 1'b0;
    reg        rd_streaming = 1'b0;
    reg [1:0]  rd_out_idx   = 2'd0;

    reg        req_tog      = 1'b0;
    reg        ack_tog      = 1'b0;

    reg        req_we_r     = 1'b0;
    reg        req_burst_r  = 1'b0;
    reg [24:2] req_addr_r   = 23'd0;
    reg [31:0] req_wdata_r  = 32'd0;
    reg [3:0]  req_wstrb_r  = 4'b0000;

    reg [31:0] rbuf0 = 32'd0;
    reg [31:0] rbuf1 = 32'd0;
    reg [31:0] rbuf2 = 32'd0;
    reg [31:0] rbuf3 = 32'd0;

    assign mem_init_done = init_done_25;
    assign mem_ready     = init_done_25 && !busy_25;

    always @(posedge clk_25 or negedge rst_n) begin
        if (!rst_n) begin
            init_done_25 <= 1'b0;
            busy_25      <= 1'b0;
            rd_streaming <= 1'b0;
            rd_out_idx   <= 2'd0;
            req_tog      <= 1'b0;
            req_we_r     <= 1'b0;
            req_burst_r  <= 1'b0;
            req_addr_r   <= 23'd0;
            req_wdata_r  <= 32'd0;
            req_wstrb_r  <= 4'b0000;
            mem_rvalid   <= 1'b0;
            mem_rdata    <= 32'd0;
        end else begin
            init_done_25 <= init_done_50;
            mem_rvalid   <= 1'b0;

            if (!busy_25) begin
                if (init_done_25 && mem_req) begin
                    req_we_r    <= mem_we;
                    req_burst_r <= mem_burst;
                    req_addr_r  <= mem_addr;
                    req_wdata_r <= mem_wdata;
                    req_wstrb_r <= mem_wstrb;
                    busy_25     <= 1'b1;
                    req_tog     <= ~req_tog;
                end
            end else if (rd_streaming) begin
                mem_rvalid <= 1'b1;
                case (rd_out_idx)
                    2'd1: mem_rdata <= rbuf1;
                    2'd2: mem_rdata <= rbuf2;
                    default: mem_rdata <= rbuf3;
                endcase
                if (rd_out_idx == 2'd3) begin
                    rd_streaming <= 1'b0;
                    busy_25      <= 1'b0;
                end else begin
                    rd_out_idx <= rd_out_idx + 2'd1;
                end
            end else if (ack_tog == req_tog) begin
                if (req_we_r) begin
                    busy_25 <= 1'b0;
                end else begin
                    mem_rvalid <= 1'b1;
                    mem_rdata  <= rbuf0;
                    if (!req_burst_r) begin
                        busy_25 <= 1'b0;
                    end else begin
                        rd_streaming <= 1'b1;
                        rd_out_idx   <= 2'd1;
                    end
                end
            end
        end
    end

    // -------------------------------------------------------------------------
    // clk_50 Controller FSM + PHY Interface
    // -------------------------------------------------------------------------
    localparam [4:0]
        ST_INIT_WAIT  = 5'd0,
        ST_INIT_PRE   = 5'd1,
        ST_INIT_REF1  = 5'd2,
        ST_INIT_REF2  = 5'd3,
        ST_INIT_LMR   = 5'd4,
        ST_INIT_EMRS  = 5'd5,
        ST_IDLE       = 5'd6,
        ST_WAIT_NEXT  = 5'd7,
        ST_ACT_WAIT   = 5'd8,
        ST_WR_CMD     = 5'd9,
        ST_WR_B01     = 5'd10,
        ST_WR_B23     = 5'd11,
        ST_WR_POST    = 5'd12,
        ST_WR_RECOV   = 5'd13,
        ST_RD_CMD     = 5'd14,
        ST_RD_WAIT    = 5'd15,
        ST_RD_CAP01   = 5'd16,
        ST_RD_CAP23   = 5'd17,
        ST_PRE        = 5'd18;

    reg [4:0]  state      = ST_INIT_WAIT;
    reg [4:0]  next_state = ST_IDLE;
    reg [15:0] wait_cnt   = INIT_WAIT_CYCLES;
    reg        ack_on_idle = 1'b0;

    reg [8:0]  ref_cnt    = 9'd0;
    reg        ref_req    = 1'b0;

    // PHY Control Signals (driven by clk_50 registers)
    reg        cmd_cke    = 1'b0;
    reg        cmd_ras_n  = 1'b1;
    reg        cmd_cas_n  = 1'b1;
    reg        cmd_we_n   = 1'b1;
    reg [1:0]  cmd_ba     = 2'b00;
    reg [11:0] cmd_a      = 12'd0;

    reg        wr_dq_oe   = 1'b0;
    reg [31:0] wr_dq0     = 32'd0;
    reg [31:0] wr_dq1     = 32'd0;
    reg [3:0]  wr_dm0     = 4'b1111;
    reg [3:0]  wr_dm1     = 4'b1111;
    reg        wr_dqs_oe  = 1'b0;
    reg        wr_dqs_hi  = 1'b0;

    wire [31:0] rd_dq0;
    wire [31:0] rd_dq1;

    wire [1:0]  req_bank = req_addr_r[24:23];
    wire [11:0] req_row  = req_addr_r[22:11];
    wire [8:0]  req_col  = req_addr_r[10:2];

    reg [2:0] rd_tap_50 = 3'd4;
    always @(posedge clk_50 or negedge rst_50_n) begin
        if (!rst_50_n)
            rd_tap_50 <= 3'd4;
        else
            rd_tap_50 <= rd_tap;
    end

    lpddr_phy_s3e u_phy (
        .clk_100     (clk_100),
        .clk_50      (clk_50),
        .rst_50_n    (rst_50_n),
        .cmd_cke     (cmd_cke),
        .cmd_ras_n   (cmd_ras_n),
        .cmd_cas_n   (cmd_cas_n),
        .cmd_we_n    (cmd_we_n),
        .cmd_ba      (cmd_ba),
        .cmd_a       (cmd_a),
        .wr_dq_oe    (wr_dq_oe),
        .wr_dq0      (wr_dq0),
        .wr_dq1      (wr_dq1),
        .wr_dm0      (wr_dm0),
        .wr_dm1      (wr_dm1),
        .wr_dqs_oe   (wr_dqs_oe),
        .wr_dqs_hi   (wr_dqs_hi),
        .rd_tap      (rd_tap_50),
        .rd_dq0      (rd_dq0),
        .rd_dq1      (rd_dq1),
        .lpddr_ck_p  (lpddr_ck_p),
        .lpddr_ck_n  (lpddr_ck_n),
        .lpddr_cke   (lpddr_cke),
        .lpddr_ras_n (lpddr_ras_n),
        .lpddr_cas_n (lpddr_cas_n),
        .lpddr_we_n  (lpddr_we_n),
        .lpddr_ba    (lpddr_ba),
        .lpddr_a     (lpddr_a),
        .lpddr_dm    (lpddr_dm),
        .lpddr_dq    (lpddr_dq),
        .lpddr_dqs   (lpddr_dqs)
    );

    task issue_nop;
        begin
            cmd_ras_n <= 1'b1;
            cmd_cas_n <= 1'b1;
            cmd_we_n  <= 1'b1;
        end
    endtask

    always @(posedge clk_50 or negedge rst_50_n) begin
        if (!rst_50_n) begin
            state        <= ST_INIT_WAIT;
            next_state   <= ST_INIT_PRE;
            wait_cnt     <= INIT_WAIT_CYCLES;
            ack_on_idle  <= 1'b0;
            init_done_50 <= 1'b0;
            ref_cnt      <= 9'd0;
            ref_req      <= 1'b0;
            ack_tog      <= 1'b0;

            cmd_cke      <= 1'b0;
            cmd_ras_n    <= 1'b1;
            cmd_cas_n    <= 1'b1;
            cmd_we_n     <= 1'b1;
            cmd_ba       <= 2'b00;
            cmd_a        <= 12'd0;

            wr_dq_oe     <= 1'b0;
            wr_dq0       <= 32'd0;
            wr_dq1       <= 32'd0;
            wr_dm0       <= 4'b1111;
            wr_dm1       <= 4'b1111;
            wr_dqs_oe    <= 1'b0;
            wr_dqs_hi    <= 1'b0;

            rbuf0        <= 32'd0;
            rbuf1        <= 32'd0;
            rbuf2        <= 32'd0;
            rbuf3        <= 32'd0;
        end else begin
            // Default: NOP and idle DQS/DQ
            issue_nop();
            wr_dq_oe  <= 1'b0;
            wr_dqs_oe <= 1'b0;
            wr_dqs_hi <= 1'b0;
            wr_dm0    <= 4'b1111;
            wr_dm1    <= 4'b1111;

            // Periodic Auto-Refresh Timer (every 7.20 us after init)
            if (init_done_50) begin
                if (ref_cnt == (TREFI_CYCLES - 9'd1)) begin
                    ref_cnt <= 9'd0;
                    ref_req <= 1'b1;
                end else begin
                    ref_cnt <= ref_cnt + 9'd1;
                end
            end

            case (state)
                ST_INIT_WAIT: begin
                    cmd_cke <= 1'b1;
                    if (wait_cnt == 16'd0)
                        state <= ST_INIT_PRE;
                    else
                        wait_cnt <= wait_cnt - 16'd1;
                end

                ST_INIT_PRE: begin
                    cmd_cke   <= 1'b1;
                    cmd_ras_n <= 1'b0;
                    cmd_cas_n <= 1'b1;
                    cmd_we_n  <= 1'b0;
                    cmd_ba    <= 2'b00;
                    cmd_a     <= 12'h400; // PRECHARGE ALL (A10=1)
                    wait_cnt   <= {12'd0, WAIT_TRP};
                    next_state <= ST_INIT_REF1;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_REF1: begin
                    cmd_ras_n  <= 1'b0;
                    cmd_cas_n  <= 1'b0;
                    cmd_we_n   <= 1'b1;
                    wait_cnt   <= {12'd0, WAIT_TRFC};
                    next_state <= ST_INIT_REF2;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_REF2: begin
                    cmd_ras_n  <= 1'b0;
                    cmd_cas_n  <= 1'b0;
                    cmd_we_n   <= 1'b1;
                    wait_cnt   <= {12'd0, WAIT_TRFC};
                    next_state <= ST_INIT_LMR;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_LMR: begin
                    cmd_ras_n  <= 1'b0;
                    cmd_cas_n  <= 1'b0;
                    cmd_we_n   <= 1'b0;
                    cmd_ba     <= 2'b00;
                    cmd_a      <= LMR_VAL;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_INIT_EMRS;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_EMRS: begin
                    cmd_ras_n  <= 1'b0;
                    cmd_cas_n  <= 1'b0;
                    cmd_we_n   <= 1'b0;
                    cmd_ba     <= 2'b10;
                    cmd_a      <= EMRS_VAL;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_IDLE;
                    state      <= ST_WAIT_NEXT;
                end

                ST_WAIT_NEXT: begin
                    if (wait_cnt == 16'd0) begin
                        if (next_state == ST_IDLE) begin
                            init_done_50 <= 1'b1;
                            if (ack_on_idle) begin
                                ack_tog     <= req_tog;
                                ack_on_idle <= 1'b0;
                            end
                        end
                        state <= next_state;
                    end else begin
                        wait_cnt <= wait_cnt - 16'd1;
                    end
                end

                ST_IDLE: begin
                    init_done_50 <= 1'b1;
                    if (ref_req) begin
                        ref_req    <= 1'b0;
                        cmd_ras_n  <= 1'b0;
                        cmd_cas_n  <= 1'b0;
                        cmd_we_n   <= 1'b1;
                        wait_cnt   <= {12'd0, WAIT_TRFC};
                        next_state <= ST_IDLE;
                        state      <= ST_WAIT_NEXT;
                    end else if (req_tog != ack_tog) begin
                        // ACTIVATE row
                        cmd_ras_n <= 1'b0;
                        cmd_cas_n <= 1'b1;
                        cmd_we_n  <= 1'b1;
                        cmd_ba    <= req_bank;
                        cmd_a     <= req_row;
                        wait_cnt  <= {12'd0, WAIT_TRCD};
                        state     <= ST_ACT_WAIT;
                    end
                end

                ST_ACT_WAIT: begin
                    if (wait_cnt == 16'd0)
                        state <= req_we_r ? ST_WR_CMD : ST_RD_CMD;
                    else
                        wait_cnt <= wait_cnt - 16'd1;
                end

                // -------------------------------------------------------------
                // Write Burst (BL=4, Beat 0 enabled by ~req_wstrb_r, Beats 1..3 masked)
                // -------------------------------------------------------------
                ST_WR_CMD: begin
                    cmd_ras_n <= 1'b1;
                    cmd_cas_n <= 1'b0;
                    cmd_we_n  <= 1'b0;
                    cmd_ba    <= req_bank;
                    cmd_a     <= {3'b000, req_col}; // A10=0 (manual precharge)
                    wr_dqs_oe <= 1'b1;              // Drive DQS=0 preamble
                    wr_dqs_hi <= 1'b0;
                    state     <= ST_WR_B01;
                end

                ST_WR_B01: begin
                    wr_dqs_oe <= 1'b1;
                    wr_dqs_hi <= 1'b1;
                    wr_dq_oe  <= 1'b1;
                    wr_dq0    <= req_wdata_r;
                    wr_dm0    <= ~req_wstrb_r;
                    wr_dq1    <= 32'd0;
                    wr_dm1    <= 4'b1111;
                    state     <= ST_WR_B23;
                end

                ST_WR_B23: begin
                    wr_dqs_oe <= 1'b1;
                    wr_dqs_hi <= 1'b1;
                    wr_dq_oe  <= 1'b1;
                    wr_dq0    <= 32'd0;
                    wr_dm0    <= 4'b1111;
                    wr_dq1    <= 32'd0;
                    wr_dm1    <= 4'b1111;
                    state     <= ST_WR_POST;
                end

                ST_WR_POST: begin
                    // Hold DQS driven LOW for 1 full clk_50 postamble
                    wr_dqs_oe <= 1'b1;
                    wr_dqs_hi <= 1'b0;
                    wait_cnt  <= {12'd0, WAIT_TWR};
                    state     <= ST_WR_RECOV;
                end

                ST_WR_RECOV: begin
                    if (wait_cnt == 16'd0)
                        state <= ST_PRE;
                    else
                        wait_cnt <= wait_cnt - 16'd1;
                end

                // -------------------------------------------------------------
                // Read Burst (BL=4, CL=3)
                // -------------------------------------------------------------
                ST_RD_CMD: begin
                    cmd_ras_n <= 1'b1;
                    cmd_cas_n <= 1'b0;
                    cmd_we_n  <= 1'b1;
                    cmd_ba    <= req_bank;
                    cmd_a     <= {3'b000, req_col}; // A10=0
                    wait_cnt  <= 16'd6;             // 7 wait cycles -> C8 capture
                    state     <= ST_RD_WAIT;
                end

                ST_RD_WAIT: begin
                    if (wait_cnt == 16'd0)
                        state <= ST_RD_CAP01;
                    else
                        wait_cnt <= wait_cnt - 16'd1;
                end

                ST_RD_CAP01: begin
                    rbuf0 <= rd_dq0;
                    rbuf1 <= rd_dq1;
                    state <= ST_RD_CAP23;
                end

                ST_RD_CAP23: begin
                    rbuf2 <= rd_dq0;
                    rbuf3 <= rd_dq1;
                    state <= ST_PRE;
                end

                // -------------------------------------------------------------
                // Precharge Bank & Complete Bridge Handshake
                // -------------------------------------------------------------
                ST_PRE: begin
                    cmd_ras_n   <= 1'b0;
                    cmd_cas_n   <= 1'b1;
                    cmd_we_n    <= 1'b0;
                    cmd_ba      <= req_bank;
                    cmd_a       <= 12'd0; // A10=0 (selected bank)
                    ack_on_idle <= 1'b1;
                    wait_cnt    <= {12'd0, WAIT_TRP};
                    next_state  <= ST_IDLE;
                    state       <= ST_WAIT_NEXT;
                end

                default: state <= ST_IDLE;
            endcase
        end
    end

endmodule
