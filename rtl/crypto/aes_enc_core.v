// SPDX-License-Identifier: GPL-3.0-or-later
// Compact Encipher-Only AES-128/256 Core Wrapper (uses secworks aes_encipher_block + aes_key_mem + aes_sbox)

`timescale 1ns / 1ps

module aes_enc_core (
    input  wire         clk,
    input  wire         reset_n,

    input  wire         init,
    input  wire         next,
    output wire         ready,

    input  wire [255:0] key,
    input  wire         keylen,

    input  wire [127:0] block,
    output wire [127:0] result,
    output wire         result_valid
);

    localparam [1:0]
        CTRL_IDLE = 2'h0,
        CTRL_INIT = 2'h1,
        CTRL_NEXT = 2'h2;

    reg [1:0] ctrl_reg    = CTRL_IDLE;
    reg [1:0] ctrl_new;
    reg       ctrl_we;
    reg       ready_reg   = 1'b1;
    reg       ready_new;
    reg       ready_we;
    reg       valid_reg   = 1'b0;
    reg       valid_new;
    reg       valid_we;

    reg       init_state;
    reg       init_key;
    reg       enc_next;

    wire [127:0] round_key;
    wire         key_ready;
    wire [3:0]   enc_round_nr;
    wire [127:0] enc_new_block;
    wire         enc_ready;
    wire [31:0]  enc_sboxw;
    wire [31:0]  keymem_sboxw;
    wire [31:0]  new_sboxw;
    wire [31:0]  muxed_sboxw = init_state ? keymem_sboxw : enc_sboxw;

    aes_encipher_block u_enc_block (
        .clk       (clk),
        .reset_n   (reset_n),
        .next      (enc_next),
        .keylen    (keylen),
        .round     (enc_round_nr),
        .round_key (round_key),
        .sboxw     (enc_sboxw),
        .new_sboxw (new_sboxw),
        .block     (block),
        .new_block (enc_new_block),
        .ready     (enc_ready)
    );

    aes_key_mem u_keymem (
        .clk       (clk),
        .reset_n   (reset_n),
        .key       (key),
        .keylen    (keylen),
        .init      (init_key),
        .round     (enc_round_nr),
        .round_key (round_key),
        .ready     (key_ready),
        .sboxw     (keymem_sboxw),
        .new_sboxw (new_sboxw)
    );

    aes_sbox u_sbox (
        .sboxw     (muxed_sboxw),
        .new_sboxw (new_sboxw)
    );

    assign ready        = ready_reg;
    assign result       = enc_new_block;
    assign result_valid = valid_reg;

    always @(posedge clk or negedge reset_n) begin
        if (!reset_n) begin
            ctrl_reg  <= CTRL_IDLE;
            ready_reg <= 1'b1;
            valid_reg <= 1'b0;
        end else begin
            if (ctrl_we)  ctrl_reg  <= ctrl_new;
            if (ready_we) ready_reg <= ready_new;
            if (valid_we) valid_reg <= valid_new;
        end
    end

    always @(*) begin
        init_state = 1'b0;
        init_key   = 1'b0;
        enc_next   = 1'b0;
        ready_new  = 1'b0;
        ready_we   = 1'b0;
        valid_new  = 1'b0;
        valid_we   = 1'b0;
        ctrl_new   = CTRL_IDLE;
        ctrl_we    = 1'b0;

        case (ctrl_reg)
            CTRL_IDLE: begin
                if (init) begin
                    init_state = 1'b1;
                    init_key   = 1'b1;
                    ready_new  = 1'b0;
                    ready_we   = 1'b1;
                    valid_new  = 1'b0;
                    valid_we   = 1'b1;
                    ctrl_new   = CTRL_INIT;
                    ctrl_we    = 1'b1;
                end else if (next) begin
                    enc_next   = 1'b1;
                    ready_new  = 1'b0;
                    ready_we   = 1'b1;
                    valid_new  = 1'b0;
                    valid_we   = 1'b1;
                    ctrl_new   = CTRL_NEXT;
                    ctrl_we    = 1'b1;
                end
            end

            CTRL_INIT: begin
                init_state = 1'b1;
                if (key_ready) begin
                    ready_new = 1'b1;
                    ready_we  = 1'b1;
                    ctrl_new  = CTRL_IDLE;
                    ctrl_we   = 1'b1;
                end
            end

            CTRL_NEXT: begin
                if (enc_ready) begin
                    ready_new = 1'b1;
                    ready_we  = 1'b1;
                    valid_new = 1'b1;
                    valid_we  = 1'b1;
                    ctrl_new  = CTRL_IDLE;
                    ctrl_we   = 1'b1;
                end
            end

            default: begin
                ctrl_new = CTRL_IDLE;
                ctrl_we  = 1'b1;
            end
        endcase
    end

endmodule

`default_nettype wire
