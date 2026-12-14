// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Dual-Bank Lockstep DDR2 Controller (2 x MT47H32M16NF-25E = 128 MB @ 50 MHz)
// Synchronous 50 MHz SoC Bus & DDR2 Controller Domain + 100 MHz SDR IOB PHY

`timescale 1ns / 1ps

module ddr2_ctrl #(
    parameter integer SIM_FAST_INIT = 0,
    parameter integer MEM_ADDR_W    = 27 // [26:2] -> 128 MB
) (
    input  wire                  clk_50,
    input  wire                  clk_100,
    input  wire                  rst_n,
    input  wire [2:0]            rd_tap,

    // PanoTune Memory Bus Slave (clk_50 domain)
    output wire                  mem_init_done,
    input  wire                  mem_req,
    input  wire                  mem_we,
    input  wire                  mem_burst,
    input  wire [MEM_ADDR_W-1:2] mem_addr,
    input  wire [31:0]           mem_wdata,
    input  wire [3:0]            mem_wstrb,
    output reg  [31:0]           mem_rdata,
    output reg                   mem_rvalid,
    output wire                  mem_ready,

    // DDR2A Pads (Bank 3)
    output wire                  ddr2a_ck_p,
    output wire                  ddr2a_ck_n,
    output wire                  ddr2a_cke,
    output wire                  ddr2a_odt,
    output wire                  ddr2a_ras_n,
    output wire                  ddr2a_cas_n,
    output wire                  ddr2a_we_n,
    output wire [2:0]            ddr2a_ba,
    output wire [12:0]           ddr2a_a,
    output wire [1:0]            ddr2a_dm,
    inout  wire [15:0]           ddr2a_dq,
    inout  wire [1:0]            ddr2a_dqs_p,
    inout  wire [1:0]            ddr2a_dqs_n,

    // DDR2B Pads (Bank 1)
    output wire                  ddr2b_ck_p,
    output wire                  ddr2b_ck_n,
    output wire                  ddr2b_cke,
    output wire                  ddr2b_odt,
    output wire                  ddr2b_ras_n,
    output wire                  ddr2b_cas_n,
    output wire                  ddr2b_we_n,
    output wire [2:0]            ddr2b_ba,
    output wire [12:0]           ddr2b_a,
    output wire [1:0]            ddr2b_dm,
    inout  wire [15:0]           ddr2b_dq,
    inout  wire [1:0]            ddr2b_dqs_p,
    inout  wire [1:0]            ddr2b_dqs_n
);

    // -------------------------------------------------------------------------
    // Timing Constants @ 50 MHz (tCK = 20 ns)
    // -------------------------------------------------------------------------
    localparam [15:0] INIT_WAIT_CYCLES = (SIM_FAST_INIT != 0) ? 16'd32 : 16'd10200; // >200 us
    localparam [15:0] INIT_CKE_CYCLES  = (SIM_FAST_INIT != 0) ? 16'd8  : 16'd24;    // >=400 ns
    localparam [8:0]  TREFI_CYCLES     = 9'd360; // 7.20 us <= 7.8 us max

    localparam [3:0]
        WAIT_TRP  = 4'd1, // 2 clk_50 (40 ns >= 15 ns)
        WAIT_TRCD = 4'd1, // 2 clk_50 (40 ns >= 15 ns)
        WAIT_TRFC = 4'd5, // 6 clk_50 (120 ns >= 105 ns for 512Mb DDR2)
        WAIT_TMRD = 4'd1, // 2 clk_50 (40 ns >= 2 tCK)
        WAIT_TWR  = 4'd2; // 3 clk_50 (60 ns >= 15 ns + recovery)

    // DDR2 Mode Registers:
    // EMR1 = 0x0001 (DLL Disabled for clean <= 125 MHz operation, AL=0)
    // MR   = 0x0432 (WR=3 [11:9]=010 -> bits 11:9 = 010 => 0x0432, CL=3, BL=4)
    localparam [12:0] EMR2_VAL     = 13'h0000;
    localparam [12:0] EMR3_VAL     = 13'h0000;
    localparam [12:0] EMR1_OCD_DEF = 13'h0381; // DLL disabled + OCD Default
    localparam [12:0] EMR1_OCD_EX  = 13'h0001; // DLL disabled + OCD Exit
    localparam [12:0] MR_VAL       = 13'h0432; // WR=3tCK, CL=3, Sequential, BL=4

    // -------------------------------------------------------------------------
    // Reset Synchronizer (clk_50)
    // -------------------------------------------------------------------------
    reg rst_s1   = 1'b0;
    reg rst_50_n = 1'b0;
    always @(posedge clk_50 or negedge rst_n) begin
        if (!rst_n) begin
            rst_s1   <= 1'b0;
            rst_50_n <= 1'b0;
        end else begin
            rst_s1   <= 1'b1;
            rst_50_n <= rst_s1;
        end
    end

    // -------------------------------------------------------------------------
    // Synchronous SoC Bus Control + Read Streamer
    // -------------------------------------------------------------------------
    reg                  init_done_r  = 1'b0;
    reg                  busy_r       = 1'b0;
    reg                  rd_streaming = 1'b0;
    reg [1:0]            rd_out_idx   = 2'd0;

    reg                  req_we_r     = 1'b0;
    reg                  req_burst_r  = 1'b0;
    reg [MEM_ADDR_W-1:2] req_addr_r   = {(MEM_ADDR_W-2){1'b0}};
    reg [31:0]           req_wdata_r  = 32'd0;
    reg [3:0]            req_wstrb_r  = 4'b0000;

    reg [31:0] rbuf0 = 32'd0, rbuf1 = 32'd0, rbuf2 = 32'd0, rbuf3 = 32'd0;

    assign mem_init_done = init_done_r;
    assign mem_ready     = init_done_r && (state == ST_IDLE) && !ref_req && !busy_r && !rd_streaming;

    // -------------------------------------------------------------------------
    // JEDEC DDR2 State Machine
    // -------------------------------------------------------------------------
    localparam [4:0]
        ST_INIT_WAIT   = 5'd0,
        ST_INIT_CKE_HI = 5'd1,
        ST_INIT_PRE1   = 5'd2,
        ST_INIT_EMR2   = 5'd3,
        ST_INIT_EMR3   = 5'd4,
        ST_INIT_EMR1   = 5'd5,
        ST_INIT_MR     = 5'd6,
        ST_INIT_PRE2   = 5'd7,
        ST_INIT_REF1   = 5'd8,
        ST_INIT_REF2   = 5'd9,
        ST_INIT_OCD_D  = 5'd10,
        ST_INIT_OCD_E  = 5'd11,
        ST_IDLE        = 5'd12,
        ST_WAIT_NEXT   = 5'd13,
        ST_ACT_WAIT    = 5'd14,
        ST_WR_CMD      = 5'd15,
        ST_WR_PRE      = 5'd16,
        ST_WR_B01      = 5'd17,
        ST_WR_B23      = 5'd18,
        ST_WR_POST     = 5'd19,
        ST_WR_RECOV    = 5'd20,
        ST_RD_CMD      = 5'd21,
        ST_RD_WAIT     = 5'd22,
        ST_RD_CAP01    = 5'd23,
        ST_RD_CAP23    = 5'd24,
        ST_PRE         = 5'd25;

    reg [4:0]  state      = ST_INIT_WAIT;
    reg [4:0]  next_state = ST_IDLE;
    reg [15:0] wait_cnt   = INIT_WAIT_CYCLES;
    reg [8:0]  ref_cnt    = 9'd0;
    reg        ref_req    = 1'b0;

    reg        cmd_cke    = 1'b0;
    reg        cmd_odt    = 1'b0;
    reg        cmd_ras_n  = 1'b1;
    reg        cmd_cas_n  = 1'b1;
    reg        cmd_we_n   = 1'b1;
    reg [2:0]  cmd_ba     = 3'b000;
    reg [12:0] cmd_a      = 13'd0;

    reg        wr_dq_oe   = 1'b0;
    reg [31:0] wr_dq0     = 32'd0;
    reg [31:0] wr_dq1     = 32'd0;
    reg [3:0]  wr_dm0     = 4'b1111;
    reg [3:0]  wr_dm1     = 4'b1111;
    reg        wr_dqs_oe  = 1'b0;
    reg        wr_dqs_hi  = 1'b0;

    wire [31:0] rd_dq0, rd_dq1;

    // 2 x MT47H32M16 (4 banks -> BA[1:0], BA[2]=0; 13 rows; 10 cols -> 128 MB)
    wire [2:0]  req_bank = {1'b0, req_addr_r[26:25]};
    wire [12:0] req_row  = req_addr_r[24:12];
    wire [12:0] req_col  = {3'b000, req_addr_r[11:2]}; // A10=0

    ddr2_phy_s6 u_phy (
        .clk_100     (clk_100),
        .clk_50      (clk_50),
        .rst_50_n    (rst_50_n),
        .cmd_cke     (cmd_cke),
        .cmd_odt     (cmd_odt),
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
        .rd_tap      (rd_tap),
        .rd_dq0      (rd_dq0),
        .rd_dq1      (rd_dq1),
        .ddr2a_ck_p  (ddr2a_ck_p),
        .ddr2a_ck_n  (ddr2a_ck_n),
        .ddr2a_cke   (ddr2a_cke),
        .ddr2a_odt   (ddr2a_odt),
        .ddr2a_ras_n (ddr2a_ras_n),
        .ddr2a_cas_n (ddr2a_cas_n),
        .ddr2a_we_n  (ddr2a_we_n),
        .ddr2a_ba    (ddr2a_ba),
        .ddr2a_a     (ddr2a_a),
        .ddr2a_dm    (ddr2a_dm),
        .ddr2a_dq    (ddr2a_dq),
        .ddr2a_dqs_p (ddr2a_dqs_p),
        .ddr2a_dqs_n (ddr2a_dqs_n),
        .ddr2b_ck_p  (ddr2b_ck_p),
        .ddr2b_ck_n  (ddr2b_ck_n),
        .ddr2b_cke   (ddr2b_cke),
        .ddr2b_odt   (ddr2b_odt),
        .ddr2b_ras_n (ddr2b_ras_n),
        .ddr2b_cas_n (ddr2b_cas_n),
        .ddr2b_we_n  (ddr2b_we_n),
        .ddr2b_ba    (ddr2b_ba),
        .ddr2b_a     (ddr2b_a),
        .ddr2b_dm    (ddr2b_dm),
        .ddr2b_dq    (ddr2b_dq),
        .ddr2b_dqs_p (ddr2b_dqs_p),
        .ddr2b_dqs_n (ddr2b_dqs_n)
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
            next_state   <= ST_IDLE;
            wait_cnt     <= INIT_WAIT_CYCLES;
            init_done_r  <= 1'b0;
            busy_r       <= 1'b0;
            rd_streaming <= 1'b0;
            rd_out_idx   <= 2'd0;
            mem_rvalid   <= 1'b0;
            mem_rdata    <= 32'd0;
            req_we_r     <= 1'b0;
            req_burst_r  <= 1'b0;
            req_addr_r   <= {(MEM_ADDR_W-2){1'b0}};
            req_wdata_r  <= 32'd0;
            req_wstrb_r  <= 4'b0000;
            ref_cnt      <= 9'd0;
            ref_req      <= 1'b0;

            cmd_cke      <= 1'b0;
            cmd_odt      <= 1'b0;
            cmd_ras_n    <= 1'b1;
            cmd_cas_n    <= 1'b1;
            cmd_we_n     <= 1'b1;
            cmd_ba       <= 3'b000;
            cmd_a        <= 13'd0;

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
            issue_nop();
            mem_rvalid <= 1'b0;
            wr_dq_oe   <= 1'b0;
            wr_dqs_oe  <= 1'b0;
            wr_dqs_hi  <= 1'b0;
            wr_dm0     <= 4'b1111;
            wr_dm1     <= 4'b1111;

            if (init_done_r) begin
                if (ref_cnt == (TREFI_CYCLES - 9'd1)) begin
                    ref_cnt <= 9'd0;
                    ref_req <= 1'b1;
                end else begin
                    ref_cnt <= ref_cnt + 9'd1;
                end
            end

            if (rd_streaming) begin
                mem_rvalid <= 1'b1;
                case (rd_out_idx)
                    2'd1: mem_rdata <= rbuf1;
                    2'd2: mem_rdata <= rbuf2;
                    default: mem_rdata <= rbuf3;
                endcase
                if (rd_out_idx == 2'd3) begin
                    rd_streaming <= 1'b0;
                    busy_r       <= 1'b0;
                end else begin
                    rd_out_idx <= rd_out_idx + 2'd1;
                end
            end

            case (state)
                ST_INIT_WAIT: begin
                    cmd_cke <= 1'b0;
                    if (wait_cnt == 16'd0) begin
                        cmd_cke  <= 1'b1;
                        wait_cnt <= INIT_CKE_CYCLES;
                        state    <= ST_INIT_CKE_HI;
                    end else begin
                        wait_cnt <= wait_cnt - 16'd1;
                    end
                end

                ST_INIT_CKE_HI: begin
                    cmd_cke <= 1'b1;
                    if (wait_cnt == 16'd0)
                        state <= ST_INIT_PRE1;
                    else
                        wait_cnt <= wait_cnt - 16'd1;
                end

                ST_INIT_PRE1: begin
                    cmd_cke   <= 1'b1;
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b1; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b000;
                    cmd_a     <= 13'h0400;
                    wait_cnt   <= {12'd0, WAIT_TRP};
                    next_state <= ST_INIT_EMR2;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_EMR2: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b010; cmd_a <= EMR2_VAL;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_INIT_EMR3;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_EMR3: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b011; cmd_a <= EMR3_VAL;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_INIT_EMR1;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_EMR1: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b001; cmd_a <= EMR1_OCD_EX;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_INIT_MR;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_MR: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b000; cmd_a <= MR_VAL;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_INIT_PRE2;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_PRE2: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b1; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b000; cmd_a <= 13'h0400;
                    wait_cnt   <= {12'd0, WAIT_TRP};
                    next_state <= ST_INIT_REF1;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_REF1: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b1;
                    wait_cnt   <= {12'd0, WAIT_TRFC};
                    next_state <= ST_INIT_REF2;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_REF2: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b1;
                    wait_cnt   <= {12'd0, WAIT_TRFC};
                    next_state <= ST_INIT_OCD_D;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_OCD_D: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b001; cmd_a <= EMR1_OCD_DEF;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_INIT_OCD_E;
                    state      <= ST_WAIT_NEXT;
                end

                ST_INIT_OCD_E: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= 3'b001; cmd_a <= EMR1_OCD_EX;
                    wait_cnt   <= {12'd0, WAIT_TMRD};
                    next_state <= ST_IDLE;
                    state      <= ST_WAIT_NEXT;
                end

                ST_WAIT_NEXT: begin
                    if (wait_cnt == 16'd0) begin
                        if (next_state == ST_IDLE) begin
                            init_done_r <= 1'b1;
                            if (req_we_r && busy_r)
                                busy_r <= 1'b0;
                        end
                        state <= next_state;
                    end else begin
                        wait_cnt <= wait_cnt - 16'd1;
                    end
                end

                ST_IDLE: begin
                    init_done_r <= 1'b1;
                    if (ref_req) begin
                        ref_req    <= 1'b0;
                        cmd_ras_n  <= 1'b0; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b1;
                        wait_cnt   <= {12'd0, WAIT_TRFC};
                        next_state <= ST_IDLE;
                        state      <= ST_WAIT_NEXT;
                    end else if (mem_req && !busy_r && !rd_streaming) begin
                        req_we_r    <= mem_we;
                        req_burst_r <= mem_burst;
                        req_addr_r  <= mem_addr;
                        req_wdata_r <= mem_wdata;
                        req_wstrb_r <= mem_wstrb;
                        busy_r      <= 1'b1;

                        cmd_ras_n   <= 1'b0; cmd_cas_n <= 1'b1; cmd_we_n <= 1'b1;
                        cmd_ba      <= {1'b0, mem_addr[26:25]};
                        cmd_a       <= mem_addr[24:12];
                        wait_cnt    <= {12'd0, WAIT_TRCD};
                        state       <= ST_ACT_WAIT;
                    end
                end

                ST_ACT_WAIT: begin
                    if (wait_cnt == 16'd0)
                        state <= req_we_r ? ST_WR_CMD : ST_RD_CMD;
                    else
                        wait_cnt <= wait_cnt - 16'd1;
                end

                // DDR2 Write Latency WL = AL(0) + CL(3) - 1 = 2 tCK
                ST_WR_CMD: begin
                    cmd_ras_n <= 1'b1; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b0;
                    cmd_ba    <= req_bank;
                    cmd_a     <= req_col;
                    state     <= ST_WR_PRE;
                end

                ST_WR_PRE: begin
                    wr_dqs_oe <= 1'b1;
                    wr_dqs_hi <= 1'b0; // DQS preamble LOW before WL=2 rising DQS edge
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

                // Read Burst (BL=4, CL=3)
                ST_RD_CMD: begin
                    cmd_ras_n <= 1'b1; cmd_cas_n <= 1'b0; cmd_we_n <= 1'b1;
                    cmd_ba    <= req_bank;
                    cmd_a     <= req_col;
                    wait_cnt  <= 16'd5;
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

                ST_PRE: begin
                    cmd_ras_n <= 1'b0; cmd_cas_n <= 1'b1; cmd_we_n <= 1'b0;
                    cmd_ba    <= req_bank;
                    cmd_a     <= 13'd0;
                    if (!req_we_r) begin
                        mem_rvalid <= 1'b1;
                        mem_rdata  <= rbuf0;
                        if (!req_burst_r) begin
                            busy_r <= 1'b0;
                        end else begin
                            rd_streaming <= 1'b1;
                            rd_out_idx   <= 2'd1;
                        end
                    end
                    wait_cnt   <= {12'd0, WAIT_TRP};
                    next_state <= ST_IDLE;
                    state      <= ST_WAIT_NEXT;
                end

                default: state <= ST_IDLE;
            endcase
        end
    end

endmodule
