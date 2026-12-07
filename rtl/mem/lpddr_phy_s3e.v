// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Spartan-3E Mobile LPDDR PHY (MT46H8M32LFB5-6, 32-bit DDR @ 50 MHz)
// Uses unified single-clock (clk_100) SDR IOB registers so every LPDDR pad pair
// shares one OTCLK/ICLK net, avoiding Spartan-3E Place:17 IOB-pair conflicts.

`timescale 1ns / 1ps

module lpddr_phy_s3e (
    input  wire        clk_100,
    input  wire        clk_50,
    input  wire        rst_50_n,

    // Controller Interface (clk_50 domain)
    input  wire        cmd_cke,
    input  wire        cmd_ras_n,
    input  wire        cmd_cas_n,
    input  wire        cmd_we_n,
    input  wire [1:0]  cmd_ba,
    input  wire [11:0] cmd_a,

    input  wire        wr_dq_oe,
    input  wire [31:0] wr_dq0,
    input  wire [31:0] wr_dq1,
    input  wire [3:0]  wr_dm0,
    input  wire [3:0]  wr_dm1,

    input  wire        wr_dqs_oe,
    input  wire        wr_dqs_hi,
    input  wire [2:0]  rd_tap,

    output wire [31:0] rd_dq0,
    output wire [31:0] rd_dq1,

    // Mobile LPDDR Pads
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
    // Synchronous 1:2 Phase Marker (5.0 ns setup/hold between clk_50 & clk_100)
    // -------------------------------------------------------------------------
    reg tog50       = 1'b0;
    reg tog50_n100  = 1'b0;
    reg tog50_p100  = 1'b0;
    reg phase_t10_r = 1'b0;

    always @(posedge clk_50)  tog50       <= ~tog50;
    always @(negedge clk_100) tog50_n100  <= tog50;
    always @(posedge clk_100) begin
        tog50_p100  <= tog50_n100;
        phase_t10_r <= (tog50_n100 == tog50_p100);
    end

    // phase_t10 is HIGH at posedge clk_100 in the middle of each clk_50 cycle (t=10,30,...).
    // phase_t0  is HIGH at posedge clk_100 coincident with posedge clk_50 (t=0,20,...).
    wire phase_t10 = phase_t10_r;
    wire phase_t0  = ~phase_t10_r;

    // -------------------------------------------------------------------------
    // Differential Clock Output IOB Registers (50 MHz from 100 MHz SDR)
    // -------------------------------------------------------------------------
    (* IOB = "TRUE" *) reg ck_p_r = 1'b0;
    (* IOB = "TRUE" *) reg ck_n_r = 1'b1;

    always @(posedge clk_100) begin
        ck_p_r <= phase_t0;
        ck_n_r <= ~phase_t0;
    end

    assign lpddr_ck_p = ck_p_r;
    assign lpddr_ck_n = ck_n_r;

    // -------------------------------------------------------------------------
    // Command / Address IOB Registers (updated at t=10ns for 10ns setup/hold)
    // -------------------------------------------------------------------------
    (* IOB = "TRUE" *) reg        cke_r   = 1'b0;
    (* IOB = "TRUE" *) reg        ras_n_r = 1'b1;
    (* IOB = "TRUE" *) reg        cas_n_r = 1'b1;
    (* IOB = "TRUE" *) reg        we_n_r  = 1'b1;
    (* IOB = "TRUE" *) reg [1:0]  ba_r    = 2'b00;
    (* IOB = "TRUE" *) reg [11:0] a_r     = 12'd0;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            cke_r   <= 1'b0;
            ras_n_r <= 1'b1;
            cas_n_r <= 1'b1;
            we_n_r  <= 1'b1;
            ba_r    <= 2'b00;
            a_r     <= 12'd0;
        end else if (phase_t10) begin
            cke_r   <= cmd_cke;
            ras_n_r <= cmd_ras_n;
            cas_n_r <= cmd_cas_n;
            we_n_r  <= cmd_we_n;
            ba_r    <= cmd_ba;
            a_r     <= cmd_a;
        end
    end

    assign lpddr_cke   = cke_r;
    assign lpddr_ras_n = ras_n_r;
    assign lpddr_cas_n = cas_n_r;
    assign lpddr_we_n  = we_n_r;
    assign lpddr_ba    = ba_r;
    assign lpddr_a     = a_r;

    // -------------------------------------------------------------------------
    // Write DQS[3:0] Pre-Stage (clk_50 -> posedge clk_100, eliminates half-cycle)
    // -------------------------------------------------------------------------
    reg dqs_o_pre = 1'b0;
    reg dqs_t_pre = 1'b1;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            dqs_o_pre <= 1'b0;
            dqs_t_pre <= 1'b1;
        end else if (phase_t10) begin
            dqs_o_pre <= wr_dqs_hi;
            dqs_t_pre <= ~wr_dqs_oe;
        end else begin
            dqs_o_pre <= 1'b0;
        end
    end

    // -------------------------------------------------------------------------
    // Write DQ[31:0] & DM[3:0] Pre-Stage (posedge clk_100)
    // -------------------------------------------------------------------------
    reg [31:0] wr_dq1_hold = 32'd0;
    reg [3:0]  wr_dm1_hold = 4'b1111;
    reg        wr_oe1_hold = 1'b1;

    reg [31:0] dq_mux_r = 32'd0;
    reg [3:0]  dm_mux_r = 4'b1111;
    (* keep = "true" *) reg [3:0] oe_mux_b = 4'b1111;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            wr_dq1_hold <= 32'd0;
            wr_dm1_hold <= 4'b1111;
            wr_oe1_hold <= 1'b1;
            dq_mux_r    <= 32'd0;
            dm_mux_r    <= 4'b1111;
            oe_mux_b    <= 4'b1111;
        end else if (phase_t10) begin
            dq_mux_r    <= wr_dq0;
            dm_mux_r    <= wr_dm0;
            oe_mux_b    <= {4{~wr_dq_oe}};
            wr_dq1_hold <= wr_dq1;
            wr_dm1_hold <= wr_dm1;
            wr_oe1_hold <= ~wr_dq_oe;
        end else begin
            dq_mux_r    <= wr_dq1_hold;
            dm_mux_r    <= wr_dm1_hold;
            oe_mux_b    <= {4{wr_oe1_hold}};
        end
    end

    // -------------------------------------------------------------------------
    // IOB Output, Tristate, Input Registers & Bidirectional Buffers
    // -------------------------------------------------------------------------
    wire [31:0] dq_i;
    wire [31:0] dq_in_r;

`ifdef SIMULATION
    reg [3:0] dqs_o_r = 4'b0000;
    reg [3:0] dqs_t_r = 4'b1111;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            dqs_o_r <= 4'b0000;
            dqs_t_r <= 4'b1111;
        end else begin
            dqs_o_r <= {4{dqs_o_pre}};
            dqs_t_r <= {4{dqs_t_pre}};
        end
    end

    reg [3:0]  dm_o_r = 4'b1111;
    reg [31:0] dq_o_r = 32'd0;
    reg [31:0] dq_t_r = 32'hFFFF_FFFF;

    always @(negedge clk_100) begin
        dm_o_r <= dm_mux_r;
        dq_o_r <= dq_mux_r;
        dq_t_r <= {{8{oe_mux_b[3]}}, {8{oe_mux_b[2]}}, {8{oe_mux_b[1]}}, {8{oe_mux_b[0]}}};
    end

    assign lpddr_dm = dm_o_r;

    genvar gdqs;
    generate
        for (gdqs = 0; gdqs < 4; gdqs = gdqs + 1) begin : gen_sim_dqs
            assign lpddr_dqs[gdqs] = dqs_t_r[gdqs] ? 1'bz : dqs_o_r[gdqs];
        end
    endgenerate

    genvar gdq;
    generate
        for (gdq = 0; gdq < 32; gdq = gdq + 1) begin : gen_sim_dq
            assign lpddr_dq[gdq] = dq_t_r[gdq] ? 1'bz : dq_o_r[gdq];
        end
    endgenerate

    assign dq_i = lpddr_dq;

    // Model ~1 clk_100 (10 ns) real-board + IFD round-trip delay before negedge capture
    reg [31:0] dq_in_sim_d = 32'd0;
    reg [31:0] dq_in_sim_r = 32'd0;

    always @(negedge clk_100) begin
        dq_in_sim_d <= dq_i;
        dq_in_sim_r <= dq_in_sim_d;
    end

    assign dq_in_r = dq_in_sim_r;
`else
    // Explicit per-pin IOB FFs prevent Yosys opt_merge from coalescing DQS/DQ/DM FFs
    genvar b;
    generate
        for (b = 0; b < 4; b = b + 1) begin : gen_byte_iobuf
            wire dqs_o_q;
            wire dqs_t_q;
            wire dqs_i_unused;

            (* IOB = "TRUE", keep = "true" *) FDRE #(.INIT(1'b0)) u_dqs_o_ff (
                .C  (clk_100),
                .CE (1'b1),
                .R  (1'b0),
                .D  (dqs_o_pre),
                .Q  (dqs_o_q)
            );
            (* IOB = "TRUE", keep = "true" *) FDSE #(.INIT(1'b1)) u_dqs_t_ff (
                .C  (clk_100),
                .CE (1'b1),
                .S  (1'b0),
                .D  (dqs_t_pre),
                .Q  (dqs_t_q)
            );
            IOBUF u_dqs_iob (
                .I  (dqs_o_q),
                .O  (dqs_i_unused),
                .T  (dqs_t_q),
                .IO (lpddr_dqs[b])
            );

            (* IOB = "TRUE", keep = "true" *) FDSE_1 #(.INIT(1'b1)) u_dm_o_ff (
                .C  (clk_100),
                .CE (1'b1),
                .S  (1'b0),
                .D  (dm_mux_r[b]),
                .Q  (lpddr_dm[b])
            );
        end
    endgenerate

    genvar i;
    generate
        for (i = 0; i < 32; i = i + 1) begin : gen_dq_iobuf
            wire dq_o_q;
            wire dq_t_q;

            (* IOB = "TRUE", keep = "true" *) FDRE_1 #(.INIT(1'b0)) u_dq_o_ff (
                .C  (clk_100),
                .CE (1'b1),
                .R  (1'b0),
                .D  (dq_mux_r[i]),
                .Q  (dq_o_q)
            );
            (* IOB = "TRUE", keep = "true" *) FDSE_1 #(.INIT(1'b1)) u_dq_t_ff (
                .C  (clk_100),
                .CE (1'b1),
                .S  (1'b0),
                .D  (oe_mux_b[i >> 3]),
                .Q  (dq_t_q)
            );
            (* IOB = "TRUE", keep = "true" *) FDRE_1 #(.INIT(1'b0)) u_dq_i_ff (
                .C  (clk_100),
                .CE (1'b1),
                .R  (1'b0),
                .D  (dq_i[i]),
                .Q  (dq_in_r[i])
            );
            IOBUF u_dq_iob (
                .I  (dq_o_q),
                .O  (dq_i[i]),
                .T  (dq_t_q),
                .IO (lpddr_dq[i])
            );
        end
    endgenerate
`endif

    // -------------------------------------------------------------------------
    // Read DQ[31:0] 8-Tap Pipeline (negedge clk_100 IOB -> 8x clk_100 -> phase_t0)
    // -------------------------------------------------------------------------
    reg [31:0] s0 = 32'd0, s1 = 32'd0, s2 = 32'd0, s3 = 32'd0;
    reg [31:0] s4 = 32'd0, s5 = 32'd0, s6 = 32'd0, s7 = 32'd0;
    reg [31:0] rd_q0_r = 32'd0;
    reg [31:0] rd_q1_r = 32'd0;

    always @(posedge clk_100) begin
        s0 <= dq_in_r;
        s1 <= s0;
        s2 <= s1;
        s3 <= s2;
        s4 <= s3;
        s5 <= s4;
        s6 <= s5;
        s7 <= s6;
        if (phase_t0) begin
            case (rd_tap)
                3'd0:    begin rd_q0_r <= s7; rd_q1_r <= s6; end
                3'd1:    begin rd_q0_r <= s6; rd_q1_r <= s5; end
                3'd2:    begin rd_q0_r <= s5; rd_q1_r <= s4; end
                3'd3:    begin rd_q0_r <= s4; rd_q1_r <= s3; end
                3'd4:    begin rd_q0_r <= s3; rd_q1_r <= s2; end
                3'd5:    begin rd_q0_r <= s2; rd_q1_r <= s1; end
                default: begin rd_q0_r <= s1; rd_q1_r <= s0; end
            endcase
        end
    end

    assign rd_dq0 = rd_q0_r;
    assign rd_dq1 = rd_q1_r;

endmodule
