// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Milestone 0 Smoke Test Top-Level
// Verifies XC3S1600E clock DCM_SP (100 -> 50 MHz), inferred RAMB16,
// inferred MULT18X18SIO, button input (active-high), and RGB LEDs (active-low).

`timescale 1ns / 1ps

module smoke_top #(
    parameter integer BLINK_BIT = 24
) (
    input  wire osc_clk,
    input  wire button,
    output wire led_green,
    output wire led_blue,
    output wire led_red
);

    // -------------------------------------------------------------------------
    // Clock Generation: 100 MHz osc_clk -> 50 MHz clk_50 via DCM_SP
    // -------------------------------------------------------------------------
    wire clk_50;
    wire dcm_locked;

`ifdef SIMULATION
    reg sim_clk_50 = 1'b0;
    reg [3:0] sim_lock_cnt = 4'd0;
    always @(posedge osc_clk) begin
        sim_clk_50 <= ~sim_clk_50;
        if (sim_lock_cnt != 4'hF)
            sim_lock_cnt <= sim_lock_cnt + 4'd1;
    end
    assign clk_50 = sim_clk_50;
    assign dcm_locked = (sim_lock_cnt == 4'hF);
`else
    wire clk_100_buf;
    wire clk_50_raw;

    IBUFG u_ibufg_osc (
        .I(osc_clk),
        .O(clk_100_buf)
    );

    DCM_SP #(
        .CLKIN_DIVIDE_BY_2("TRUE"),
        .CLKIN_PERIOD(10.0),
        .CLK_FEEDBACK("1X"),
        .CLKOUT_PHASE_SHIFT("NONE"),
        .DESKEW_ADJUST("SYSTEM_SYNCHRONOUS"),
        .DLL_FREQUENCY_MODE("LOW"),
        .DUTY_CYCLE_CORRECTION("TRUE"),
        .PHASE_SHIFT(0),
        .STARTUP_WAIT("FALSE")
    ) u_dcm_sys (
        .CLKIN(clk_100_buf),
        .CLKFB(clk_50),
        .RST(1'b0),
        .PSCLK(1'b0),
        .PSEN(1'b0),
        .PSINCDEC(1'b0),
        .DSSEN(1'b0),
        .CLK0(clk_50_raw),
        .CLK90(),
        .CLK180(),
        .CLK270(),
        .CLK2X(),
        .CLK2X180(),
        .CLKDV(),
        .CLKFX(),
        .CLKFX180(),
        .LOCKED(dcm_locked),
        .STATUS(),
        .PSDONE()
    );

    BUFG u_bufg_clk50 (
        .I(clk_50_raw),
        .O(clk_50)
    );
`endif

    // -------------------------------------------------------------------------
    // Power-On Reset Stretcher (gated by dcm_locked)
    // -------------------------------------------------------------------------
    reg [5:0] por_cnt = 6'd0;
    reg       rst_n = 1'b0;

    always @(posedge clk_50) begin
        if (!dcm_locked) begin
            por_cnt <= 6'd0;
            rst_n   <= 1'b0;
        end else if (por_cnt != 6'h3F) begin
            por_cnt <= por_cnt + 6'd1;
            rst_n   <= 1'b0;
        end else begin
            rst_n   <= 1'b1;
        end
    end

    // -------------------------------------------------------------------------
    // Inferred RAMB16 (1024 x 18-bit) + Inferred MULT18X18SIO Self-Test
    // -------------------------------------------------------------------------
    (* ram_style = "block" *) reg [17:0] bram [0:1023];
    reg  [9:0]  bram_addr = 10'd0;
    reg         bram_we   = 1'b0;
    reg  [17:0] bram_wdata = 18'd0;
    reg  [17:0] bram_rdata = 18'd0;

    (* mult_style = "block" *)
    reg signed [17:0] mult_a = 18'sd0;
    reg signed [17:0] mult_b = 18'sd0;
    reg signed [35:0] mult_p = 36'sd0;

    localparam [2:0]
        ST_WRITE     = 3'd0,
        ST_READ_REQ  = 3'd1,
        ST_READ_WAIT = 3'd2,
        ST_MULT_WAIT = 3'd3,
        ST_CHECK     = 3'd4,
        ST_PASS      = 3'd5,
        ST_FAIL      = 3'd6;

    reg [2:0]  state = ST_WRITE;
    reg [3:0]  idx = 4'd0;
    reg        self_test_pass = 1'b0;
    reg        self_test_fail = 1'b0;

    wire [17:0] pattern_val = {8'hA5, 6'd0, idx} ^ 18'h12345;
    wire signed [17:0] expected_a = $signed({14'd0, idx}) + 18'sd123;
    wire signed [17:0] expected_b = -18'sd45 + $signed({14'd0, idx});
    wire signed [35:0] expected_p = expected_a * expected_b;

    always @(posedge clk_50) begin
        if (bram_we)
            bram[bram_addr] <= bram_wdata;
        bram_rdata <= bram[bram_addr];
    end

    always @(posedge clk_50) begin
        mult_p <= mult_a * mult_b;
    end

    always @(posedge clk_50) begin
        if (!rst_n) begin
            state          <= ST_WRITE;
            idx            <= 4'd0;
            bram_we        <= 1'b0;
            bram_addr      <= 10'd0;
            bram_wdata     <= 18'd0;
            mult_a         <= 18'sd0;
            mult_b         <= 18'sd0;
            self_test_pass <= 1'b0;
            self_test_fail <= 1'b0;
        end else begin
            bram_we <= 1'b0;
            case (state)
                ST_WRITE: begin
                    bram_addr  <= {6'd0, idx};
                    bram_wdata <= pattern_val;
                    bram_we    <= 1'b1;
                    if (idx == 4'd15) begin
                        idx   <= 4'd0;
                        state <= ST_READ_REQ;
                    end else begin
                        idx <= idx + 4'd1;
                    end
                end

                ST_READ_REQ: begin
                    bram_addr <= {6'd0, idx};
                    mult_a    <= expected_a;
                    mult_b    <= expected_b;
                    state     <= ST_READ_WAIT;
                end

                ST_READ_WAIT: begin
                    state <= ST_MULT_WAIT;
                end

                ST_MULT_WAIT: begin
                    state <= ST_CHECK;
                end

                ST_CHECK: begin
                    if ((bram_rdata !== pattern_val) || (mult_p !== expected_p)) begin
                        state          <= ST_FAIL;
                        self_test_fail <= 1'b1;
                    end else if (idx == 4'd15) begin
                        state          <= ST_PASS;
                        self_test_pass <= 1'b1;
                    end else begin
                        idx   <= idx + 4'd1;
                        state <= ST_READ_REQ;
                    end
                end

                ST_PASS: begin
                    self_test_pass <= 1'b1;
                end

                ST_FAIL: begin
                    self_test_fail <= 1'b1;
                end

                default: state <= ST_FAIL;
            endcase
        end
    end

    // -------------------------------------------------------------------------
    // Button Synchronizer & Heartbeat Counter
    // -------------------------------------------------------------------------
    reg [1:0] btn_sync = 2'b00;
    reg [BLINK_BIT:0] heartbeat = {(BLINK_BIT + 1){1'b0}};

    always @(posedge clk_50) begin
        btn_sync <= {btn_sync[0], button};
        if (!rst_n)
            heartbeat <= {(BLINK_BIT + 1){1'b0}};
        else
            heartbeat <= heartbeat + {{BLINK_BIT{1'b0}}, 1'b1};
    end

    // Panologic G1 LEDs are active-LOW (0 = ON, 1 = OFF)
    wire green_on = self_test_pass && heartbeat[BLINK_BIT];
    wire blue_on  = btn_sync[1];
    wire red_on   = self_test_fail;

    assign led_green = ~green_on;
    assign led_blue  = ~blue_on;
    assign led_red   = ~red_on;

endmodule
