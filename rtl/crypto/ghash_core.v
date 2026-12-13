// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room NIST SP 800-38D GF(2^128) GHASH Block Multiplier (4 bits/cycle)

`timescale 1ns / 1ps

module ghash_core (
    input  wire         clk,
    input  wire         rst_n,

    input  wire         clear_y,
    input  wire         load_y,
    input  wire         next,
    input  wire [127:0] h_in,
    input  wire [127:0] x_in,
    input  wire [127:0] y_load_in,

    output wire [127:0] y_out,
    output wire         ready
);

    localparam [127:0] GCM_R = 128'hE100_0000_0000_0000_0000_0000_0000_0000;

    reg         busy_reg = 1'b0;
    reg [4:0]   step_reg = 5'd0;
    reg [127:0] y_reg    = 128'd0;
    reg [127:0] v_reg    = 128'd0;
    reg [127:0] p_reg    = 128'd0;
    reg [127:0] z_reg    = 128'd0;

    assign y_out = y_reg;
    assign ready = !busy_reg && !next;

    // Advance 4 GF(2^128) bits per cycle (128 bits / 4 = 32 cycles)
    reg [127:0] z_nxt;
    reg [127:0] v_nxt;
    reg [127:0] p_nxt;
    integer     k;

    always @(*) begin
        z_nxt = z_reg;
        v_nxt = v_reg;
        p_nxt = p_reg;
        for (k = 0; k < 4; k = k + 1) begin
            if (p_nxt[127])
                z_nxt = z_nxt ^ v_nxt;
            if (v_nxt[0])
                v_nxt = {1'b0, v_nxt[127:1]} ^ GCM_R;
            else
                v_nxt = {1'b0, v_nxt[127:1]};
            p_nxt = {p_nxt[126:0], 1'b0};
        end
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            busy_reg <= 1'b0;
            step_reg <= 5'd0;
            y_reg    <= 128'd0;
            v_reg    <= 128'd0;
            p_reg    <= 128'd0;
            z_reg    <= 128'd0;
        end else if (clear_y) begin
            busy_reg <= 1'b0;
            step_reg <= 5'd0;
            y_reg    <= 128'd0;
        end else if (load_y) begin
            busy_reg <= 1'b0;
            step_reg <= 5'd0;
            y_reg    <= y_load_in;
        end else if (next && !busy_reg) begin
            busy_reg <= 1'b1;
            step_reg <= 5'd0;
            v_reg    <= h_in;
            p_reg    <= y_reg ^ x_in;
            z_reg    <= 128'd0;
        end else if (busy_reg) begin
            v_reg <= v_nxt;
            p_reg <= p_nxt;
            z_reg <= z_nxt;
            if (step_reg == 5'd31) begin
                y_reg    <= z_nxt;
                busy_reg <= 1'b0;
            end else begin
                step_reg <= step_reg + 5'd1;
            end
        end
    end

endmodule
