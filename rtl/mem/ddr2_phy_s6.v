// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room Spartan-6 Dual-Bank Lockstep DDR2 PHY (2 x MT47H32M16, 32-bit @ 50 MHz DDR)
// Drives Bank 3 (DDR2A: DQ[15:0]) and Bank 1 (DDR2B: DQ[31:16]) identically from clk_100
// SDR IOB primitives with replicated per-bank command/address FFs and IOBUFDS/OBUFDS pads.

`timescale 1ns / 1ps

module ddr2_phy_s6 (
    input  wire        clk_100,
    input  wire        clk_50,
    input  wire        rst_50_n,

    // Controller Interface (clk_50 domain)
    input  wire        cmd_cke,
    input  wire        cmd_odt,
    input  wire        cmd_ras_n,
    input  wire        cmd_cas_n,
    input  wire        cmd_we_n,
    input  wire [2:0]  cmd_ba,
    input  wire [12:0] cmd_a,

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

    // DDR2A Pads (Bank 3, Lower 16-bit Lane DQ[15:0])
    output wire        ddr2a_ck_p,
    output wire        ddr2a_ck_n,
    output wire        ddr2a_cke,
    output wire        ddr2a_odt,
    output wire        ddr2a_ras_n,
    output wire        ddr2a_cas_n,
    output wire        ddr2a_we_n,
    output wire [2:0]  ddr2a_ba,
    output wire [12:0] ddr2a_a,
    output wire [1:0]  ddr2a_dm,
    inout  wire [15:0] ddr2a_dq,
    inout  wire [1:0]  ddr2a_dqs_p,
    inout  wire [1:0]  ddr2a_dqs_n,

    // DDR2B Pads (Bank 1, Upper 16-bit Lane DQ[31:16])
    output wire        ddr2b_ck_p,
    output wire        ddr2b_ck_n,
    output wire        ddr2b_cke,
    output wire        ddr2b_odt,
    output wire        ddr2b_ras_n,
    output wire        ddr2b_cas_n,
    output wire        ddr2b_we_n,
    output wire [2:0]  ddr2b_ba,
    output wire [12:0] ddr2b_a,
    output wire [1:0]  ddr2b_dm,
    inout  wire [15:0] ddr2b_dq,
    inout  wire [1:0]  ddr2b_dqs_p,
    inout  wire [1:0]  ddr2b_dqs_n
);

    // -------------------------------------------------------------------------
    // Synchronous 1:2 Phase Marker (clk_50 vs clk_100)
    // -------------------------------------------------------------------------
    reg tog50       = 1'b0;
    reg tog50_n100  = 1'b0;
    reg tog50_p100  = 1'b0;
    reg phase_t10_r = 1'b0;

    always @(posedge clk_50)  tog50      <= ~tog50;
    always @(negedge clk_100) tog50_n100 <= tog50;
    always @(posedge clk_100) begin
        tog50_p100  <= tog50_n100;
        phase_t10_r <= (tog50_n100 == tog50_p100);
    end

    wire phase_t10 = phase_t10_r;
    wire phase_t0  = ~phase_t10_r;

    // -------------------------------------------------------------------------
    // Differential Clocks (50 MHz DDR2 CK on both Bank 3 and Bank 1)
    // -------------------------------------------------------------------------
`ifdef SIMULATION
    reg ck_p_sim = 1'b0;
    always @(posedge clk_100) ck_p_sim <= phase_t0;
    assign ddr2a_ck_p = ck_p_sim;
    assign ddr2a_ck_n = ~ck_p_sim;
    assign ddr2b_ck_p = ck_p_sim;
    assign ddr2b_ck_n = ~ck_p_sim;
`else
    (* keep = "true" *) reg ck_a_q = 1'b0;
    (* keep = "true" *) reg ck_b_q = 1'b0;
    always @(posedge clk_100) begin
        ck_a_q <= phase_t0;
        ck_b_q <= phase_t0;
    end
    OBUFDS #(.IOSTANDARD("DIFF_SSTL18_II")) u_obufds_cka (
        .I  (ck_a_q),
        .O  (ddr2a_ck_p),
        .OB (ddr2a_ck_n)
    );
    OBUFDS #(.IOSTANDARD("DIFF_SSTL18_II")) u_obufds_ckb (
        .I  (ck_b_q),
        .O  (ddr2b_ck_p),
        .OB (ddr2b_ck_n)
    );
`endif

    // -------------------------------------------------------------------------
    // Replicated Command / Address Registers (10 ns setup & hold around CK)
    // -------------------------------------------------------------------------
    (* IOB = "TRUE", keep = "true" *) reg        a_cke_r   = 1'b0;
    (* IOB = "TRUE", keep = "true" *) reg        a_odt_r   = 1'b0;
    (* IOB = "TRUE", keep = "true" *) reg        a_ras_n_r = 1'b1;
    (* IOB = "TRUE", keep = "true" *) reg        a_cas_n_r = 1'b1;
    (* IOB = "TRUE", keep = "true" *) reg        a_we_n_r  = 1'b1;
    (* IOB = "TRUE", keep = "true" *) reg [2:0]  a_ba_r    = 3'b000;
    (* IOB = "TRUE", keep = "true" *) reg [12:0] a_a_r     = 13'd0;

    (* IOB = "TRUE", keep = "true" *) reg        b_cke_r   = 1'b0;
    (* IOB = "TRUE", keep = "true" *) reg        b_odt_r   = 1'b0;
    (* IOB = "TRUE", keep = "true" *) reg        b_ras_n_r = 1'b1;
    (* IOB = "TRUE", keep = "true" *) reg        b_cas_n_r = 1'b1;
    (* IOB = "TRUE", keep = "true" *) reg        b_we_n_r  = 1'b1;
    (* IOB = "TRUE", keep = "true" *) reg [2:0]  b_ba_r    = 3'b000;
    (* IOB = "TRUE", keep = "true" *) reg [12:0] b_a_r     = 13'd0;

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            a_cke_r   <= 1'b0; a_odt_r <= 1'b0; a_ras_n_r <= 1'b1;
            a_cas_n_r <= 1'b1; a_we_n_r <= 1'b1; a_ba_r <= 3'b000; a_a_r <= 13'd0;
            b_cke_r   <= 1'b0; b_odt_r <= 1'b0; b_ras_n_r <= 1'b1;
            b_cas_n_r <= 1'b1; b_we_n_r <= 1'b1; b_ba_r <= 3'b000; b_a_r <= 13'd0;
        end else if (phase_t10) begin
            a_cke_r   <= cmd_cke;   a_odt_r   <= cmd_odt;
            a_ras_n_r <= cmd_ras_n; a_cas_n_r <= cmd_cas_n; a_we_n_r <= cmd_we_n;
            a_ba_r    <= cmd_ba;    a_a_r     <= cmd_a;
            b_cke_r   <= cmd_cke;   b_odt_r   <= cmd_odt;
            b_ras_n_r <= cmd_ras_n; b_cas_n_r <= cmd_cas_n; b_we_n_r <= cmd_we_n;
            b_ba_r    <= cmd_ba;    b_a_r     <= cmd_a;
        end
    end

    assign ddr2a_cke   = a_cke_r;   assign ddr2a_odt   = a_odt_r;
    assign ddr2a_ras_n = a_ras_n_r; assign ddr2a_cas_n = a_cas_n_r;
    assign ddr2a_we_n  = a_we_n_r;  assign ddr2a_ba    = a_ba_r;
    assign ddr2a_a     = a_a_r;

    assign ddr2b_cke   = b_cke_r;   assign ddr2b_odt   = b_odt_r;
    assign ddr2b_ras_n = b_ras_n_r; assign ddr2b_cas_n = b_cas_n_r;
    assign ddr2b_we_n  = b_we_n_r;  assign ddr2b_ba    = b_ba_r;
    assign ddr2b_a     = b_a_r;

    // -------------------------------------------------------------------------
    // Write DQS & DQ/DM Pre-Stage (matches LPDDR PHY half-cycle center align)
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

    reg [31:0] wr_dq1_hold = 32'd0;
    reg [3:0]  wr_dm1_hold = 4'b1111;
    reg        wr_oe1_hold = 1'b1;
    reg [31:0] dq_mux_r    = 32'd0;
`ifdef SIMULATION
    reg [3:0]  dm_mux_r    = 4'b1111;
    reg [3:0]  oe_mux_b    = 4'b1111;
`else
    wire [3:0] dm_mux_r;
    wire [3:0] oe_mux_b;
    wire [3:0] dm_mux_d = phase_t10 ? wr_dm0 : wr_dm1_hold;
    wire       oe_mux_d = phase_t10 ? ~wr_dq_oe : wr_oe1_hold;
    genvar bi;
    generate
        for (bi = 0; bi < 4; bi = bi + 1) begin : gen_oe_mux_ff
            (* keep = "true" *) FDPE #(.INIT(1'b1)) u_oe_mux_ff (
                .Q   (oe_mux_b[bi]),
                .C   (clk_100),
                .CE  (1'b1),
                .PRE (!rst_50_n),
                .D   (oe_mux_d)
            );
        end
        for (bi = 0; bi < 4; bi = bi + 1) begin : gen_dm_mux_ff
            (* keep = "true" *) FDPE #(.INIT(1'b1)) u_dm_mux_ff (
                .Q   (dm_mux_r[bi]),
                .C   (clk_100),
                .CE  (1'b1),
                .PRE (!rst_50_n),
                .D   (dm_mux_d[bi])
            );
        end
    endgenerate
`endif

    always @(posedge clk_100) begin
        if (!rst_50_n) begin
            wr_dq1_hold <= 32'd0;
            wr_dm1_hold <= 4'b1111;
            wr_oe1_hold <= 1'b1;
            dq_mux_r    <= 32'd0;
`ifdef SIMULATION
            dm_mux_r    <= 4'b1111;
            oe_mux_b    <= 4'b1111;
`endif
        end else if (phase_t10) begin
            dq_mux_r    <= wr_dq0;
`ifdef SIMULATION
            dm_mux_r    <= wr_dm0;
            oe_mux_b    <= {4{~wr_dq_oe}};
`endif
            wr_dq1_hold <= wr_dq1;
            wr_dm1_hold <= wr_dm1;
            wr_oe1_hold <= ~wr_dq_oe;
        end else begin
            dq_mux_r    <= wr_dq1_hold;
`ifdef SIMULATION
            dm_mux_r    <= wr_dm1_hold;
            oe_mux_b    <= {4{wr_oe1_hold}};
`endif
        end
    end

    // -------------------------------------------------------------------------
    // Pad Buffers & Differential DQS (DDR2A = [15:0], DDR2B = [31:16])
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

    assign ddr2a_dm = dm_o_r[1:0];
    assign ddr2b_dm = dm_o_r[3:2];

    genvar gd;
    generate
        for (gd = 0; gd < 2; gd = gd + 1) begin : gen_sim_dqs
            assign ddr2a_dqs_p[gd] = dqs_t_r[gd]     ? 1'bz :  dqs_o_r[gd];
            assign ddr2a_dqs_n[gd] = dqs_t_r[gd]     ? 1'bz : ~dqs_o_r[gd];
            assign ddr2b_dqs_p[gd] = dqs_t_r[gd + 2] ? 1'bz :  dqs_o_r[gd + 2];
            assign ddr2b_dqs_n[gd] = dqs_t_r[gd + 2] ? 1'bz : ~dqs_o_r[gd + 2];
        end
    endgenerate

    genvar gq;
    generate
        for (gq = 0; gq < 16; gq = gq + 1) begin : gen_sim_dq
            assign ddr2a_dq[gq] = dq_t_r[gq]      ? 1'bz : dq_o_r[gq];
            assign ddr2b_dq[gq] = dq_t_r[gq + 16] ? 1'bz : dq_o_r[gq + 16];
        end
    endgenerate

    assign dq_i = {ddr2b_dq, ddr2a_dq};

    reg [31:0] dq_in_sim_d = 32'd0;
    reg [31:0] dq_in_sim_r = 32'd0;
    always @(negedge clk_100) begin
        dq_in_sim_d <= dq_i;
        dq_in_sim_r <= dq_in_sim_d;
    end
    assign dq_in_r = dq_in_sim_r;
`else
    wire [3:0] dm_pad;
    assign ddr2a_dm = dm_pad[1:0];
    assign ddr2b_dm = dm_pad[3:2];

    genvar b;
    generate
        for (b = 0; b < 4; b = b + 1) begin : gen_byte_pads
            wire dqs_o_q, dqs_t_q, dqs_i_unused;
            (* IOB = "TRUE", keep = "true" *) FDRE #(.INIT(1'b0)) u_dqs_o_ff (
                .C(clk_100), .CE(1'b1), .R(1'b0), .D(dqs_o_pre), .Q(dqs_o_q)
            );
            (* IOB = "TRUE", keep = "true" *) FDSE #(.INIT(1'b1)) u_dqs_t_ff (
                .C(clk_100), .CE(1'b1), .S(1'b0), .D(dqs_t_pre), .Q(dqs_t_q)
            );
            if (b < 2) begin : gen_dqs_a
                IOBUFDS #(.IOSTANDARD("DIFF_SSTL18_II")) u_dqs_a (
                    .I(dqs_o_q), .O(dqs_i_unused), .T(dqs_t_q),
                    .IO(ddr2a_dqs_p[b]), .IOB(ddr2a_dqs_n[b])
                );
            end else begin : gen_dqs_b
                IOBUFDS #(.IOSTANDARD("DIFF_SSTL18_II")) u_dqs_b (
                    .I(dqs_o_q), .O(dqs_i_unused), .T(dqs_t_q),
                    .IO(ddr2b_dqs_p[b - 2]), .IOB(ddr2b_dqs_n[b - 2])
                );
            end

            (* IOB = "TRUE", keep = "true" *) FDSE_1 #(.INIT(1'b1)) u_dm_ff (
                .C(clk_100), .CE(1'b1), .S(1'b0), .D(dm_mux_r[b]), .Q(dm_pad[b])
            );
        end
    endgenerate

    genvar i;
    generate
        for (i = 0; i < 32; i = i + 1) begin : gen_dq_pads
            wire dq_o_q, dq_t_q;
            (* IOB = "TRUE", keep = "true" *) FDRE_1 #(.INIT(1'b0)) u_dq_o_ff (
                .C(clk_100), .CE(1'b1), .R(1'b0), .D(dq_mux_r[i]), .Q(dq_o_q)
            );
            (* IOB = "TRUE", keep = "true" *) FDSE_1 #(.INIT(1'b1)) u_dq_t_ff (
                .C(clk_100), .CE(1'b1), .S(1'b0), .D(oe_mux_b[i >> 3]), .Q(dq_t_q)
            );
            (* IOB = "TRUE", keep = "true" *) FDRE_1 #(.INIT(1'b0)) u_dq_i_ff (
                .C(clk_100), .CE(1'b1), .R(1'b0), .D(dq_i[i]), .Q(dq_in_r[i])
            );
            if (i < 16) begin : gen_dq_a
                IOBUF #(.IOSTANDARD("SSTL18_II")) u_dq_a (
                    .I(dq_o_q), .O(dq_i[i]), .T(dq_t_q), .IO(ddr2a_dq[i])
                );
            end else begin : gen_dq_b
                IOBUF #(.IOSTANDARD("SSTL18_II")) u_dq_b (
                    .I(dq_o_q), .O(dq_i[i]), .T(dq_t_q), .IO(ddr2b_dq[i - 16])
                );
            end
        end
    endgenerate
`endif

    // -------------------------------------------------------------------------
    // Read DQ[31:0] 8-Tap Pipeline -> phase_t0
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
