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
    reg tog50      = 1'b0;
    reg tog50_n100 = 1'b0;
    reg tog50_p100 = 1'b0;

    always @(posedge clk_50)  tog50      <= ~tog50;
    always @(negedge clk_100) tog50_n100 <= tog50;
    always @(posedge clk_100) tog50_p100 <= tog50_n100;

    // phase_t10 is HIGH at posedge clk_100 in the middle of each clk_50 cycle (t=10,30,...).
    // phase_t0  is HIGH at posedge clk_100 coincident with posedge clk_50 (t=0,20,...).
    wire phase_t10 = (tog50_n100 != tog50_p100);
    wire phase_t0  = ~phase_t10;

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
    // Write DQS[3:0] (staged at phase_t10 -> launched into IOB at posedge clk_100)
    // -------------------------------------------------------------------------
    reg wr_dqs_oe_hold = 1'b0;
    reg wr_dqs_hi_hold = 1'b0;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            wr_dqs_oe_hold <= 1'b0;
            wr_dqs_hi_hold <= 1'b0;
        end else if (phase_t10) begin
            wr_dqs_oe_hold <= wr_dqs_oe;
            wr_dqs_hi_hold <= wr_dqs_hi;
        end
    end

    (* IOB = "TRUE" *) reg [3:0] dqs_o_r = 4'b0000;
    (* IOB = "TRUE" *) reg [3:0] dqs_t_r = 4'b1111;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            dqs_o_r <= 4'b0000;
            dqs_t_r <= 4'b1111;
        end else begin
            dqs_o_r <= {4{phase_t0 ? wr_dqs_hi_hold : 1'b0}};
            dqs_t_r <= {4{~wr_dqs_oe_hold}};
        end
    end

    // -------------------------------------------------------------------------
    // Write DQ[31:0] & DM[3:0] Pre-Stage (posedge clk_100) -> IOB (negedge clk_100)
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

    // Pure FF -> IOB transfer on negedge clk_100 (zero LUT/reset logic on 5 ns path)
    (* IOB = "TRUE" *) reg [3:0]  dm_o_r = 4'b1111;
    (* IOB = "TRUE" *) reg [31:0] dq_o_r = 32'd0;
    (* IOB = "TRUE" *) reg [31:0] dq_t_r = 32'hFFFF_FFFF;

    always @(negedge clk_100) begin
        dm_o_r <= dm_mux_r;
        dq_o_r <= dq_mux_r;
        dq_t_r <= {{8{oe_mux_b[3]}}, {8{oe_mux_b[2]}}, {8{oe_mux_b[1]}}, {8{oe_mux_b[0]}}};
    end

    assign lpddr_dm = dm_o_r;

    // -------------------------------------------------------------------------
    // Read DQ[31:0] Capture (IOB reg on posedge clk_100 -> aligned pair on clk_100)
    // -------------------------------------------------------------------------
    wire [31:0] dq_i;
    (* IOB = "TRUE" *) reg [31:0] dq_in_r = 32'd0;
    reg [31:0] dq_in_d = 32'd0;
    reg [31:0] rd_q0_r = 32'd0;
    reg [31:0] rd_q1_r = 32'd0;

    always @(posedge clk_100) begin
        dq_in_r <= dq_i;
        dq_in_d <= dq_in_r;
        if (phase_t10) begin
            rd_q0_r <= dq_in_d;
            rd_q1_r <= dq_in_r;
        end
    end

    assign rd_dq0 = rd_q0_r;
    assign rd_dq1 = rd_q1_r;

    // -------------------------------------------------------------------------
    // Bidirectional Pin Buffers
    // -------------------------------------------------------------------------
`ifdef SIMULATION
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
`else
    genvar b;
    generate
        for (b = 0; b < 4; b = b + 1) begin : gen_byte_iobuf
            wire dqs_i_unused;
            IOBUF u_dqs_iob (
                .I  (dqs_o_r[b]),
                .O  (dqs_i_unused),
                .T  (dqs_t_r[b]),
                .IO (lpddr_dqs[b])
            );
        end
    endgenerate

    genvar i;
    generate
        for (i = 0; i < 32; i = i + 1) begin : gen_dq_iobuf
            IOBUF u_dq_iob (
                .I  (dq_o_r[i]),
                .O  (dq_i[i]),
                .T  (dq_t_r[i]),
                .IO (lpddr_dq[i])
            );
        end
    endgenerate
`endif

endmodule
