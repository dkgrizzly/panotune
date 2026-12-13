// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune AHB-Lite Hardware Crypto Accelerator (0x1000_8000, 4 KB)
// Wraps secworks AES-128/256, secworks ChaCha20 (RFC 8439 IETF mode), and clean-room GHASH.

`timescale 1ns / 1ps

module crypto_accel #(
    parameter ENABLE_AES_DEC = 0,
    parameter ENABLE_CHACHA  = 0
) (
    input  wire        clk,
    input  wire        rst_n,

    // AHB-Lite Slave (0x1000_8000, 4 KB)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp
);

    localparam [31:0] CRYPTO_ID_VAL = 32'h5054_4352; // "PTCR"

    function [31:0] bswap32;
        input [31:0] w;
        begin
            bswap32 = {w[7:0], w[15:8], w[23:16], w[31:24]};
        end
    endfunction

    assign hreadyout = 1'b1;
    assign hresp     = 1'b0;

    // -------------------------------------------------------------------------
    // AES-128 / AES-256 Core (secworks/aes)
    // -------------------------------------------------------------------------
    reg         aes_init_pulse = 1'b0;
    reg         aes_next_pulse = 1'b0;
    reg         aes_encdec_reg = 1'b1;
    reg         aes_keylen_reg = 1'b0;
    reg [31:0]  aes_key_reg [0:7];
    reg [31:0]  aes_blk_reg [0:3];

    wire [255:0] aes_key_bus = {
        aes_key_reg[0], aes_key_reg[1], aes_key_reg[2], aes_key_reg[3],
        aes_key_reg[4], aes_key_reg[5], aes_key_reg[6], aes_key_reg[7]
    };
    wire [127:0] aes_blk_bus = {
        aes_blk_reg[0], aes_blk_reg[1], aes_blk_reg[2], aes_blk_reg[3]
    };

    wire         aes_core_ready;
    wire [127:0] aes_core_result;
    wire         aes_core_valid;

    generate
        if (ENABLE_AES_DEC != 0) begin : gen_aes_full
            aes_core u_aes (
                .clk          (clk),
                .reset_n      (rst_n),
                .encdec       (aes_encdec_reg),
                .init         (aes_init_pulse),
                .next         (aes_next_pulse),
                .ready        (aes_core_ready),
                .key          (aes_key_bus),
                .keylen       (aes_keylen_reg),
                .block        (aes_blk_bus),
                .result       (aes_core_result),
                .result_valid (aes_core_valid)
            );
        end else begin : gen_aes_enc
            aes_enc_core u_aes (
                .clk          (clk),
                .reset_n      (rst_n),
                .init         (aes_init_pulse),
                .next         (aes_next_pulse),
                .ready        (aes_core_ready),
                .key          (aes_key_bus),
                .keylen       (aes_keylen_reg),
                .block        (aes_blk_bus),
                .result       (aes_core_result),
                .result_valid (aes_core_valid)
            );
        end
    endgenerate

    wire aes_ready_eff = aes_core_ready && !aes_init_pulse && !aes_next_pulse;
    wire aes_valid_eff = aes_core_valid && !aes_init_pulse && !aes_next_pulse;

    // -------------------------------------------------------------------------
    // NIST SP 800-38D GHASH Core
    // -------------------------------------------------------------------------
    reg         ghash_clear_pulse = 1'b0;
    reg         ghash_next_pulse  = 1'b0;
    reg         ghash_load_pulse  = 1'b0;
    reg [31:0]  ghash_h_reg     [0:3];
    reg [31:0]  ghash_x_reg     [0:3];
    reg [31:0]  ghash_yload_reg [0:3];

    wire [127:0] ghash_h_bus     = {ghash_h_reg[0], ghash_h_reg[1], ghash_h_reg[2], ghash_h_reg[3]};
    wire [127:0] ghash_x_bus     = {ghash_x_reg[0], ghash_x_reg[1], ghash_x_reg[2], ghash_x_reg[3]};
    wire [127:0] ghash_yload_bus = {ghash_yload_reg[0], ghash_yload_reg[1], ghash_yload_reg[2], ghash_yload_reg[3]};
    wire [127:0] ghash_y_out;
    wire         ghash_core_ready;

    ghash_core u_ghash (
        .clk       (clk),
        .rst_n     (rst_n),
        .clear_y   (ghash_clear_pulse),
        .load_y    (ghash_load_pulse),
        .next      (ghash_next_pulse),
        .h_in      (ghash_h_bus),
        .x_in      (ghash_x_bus),
        .y_load_in (ghash_yload_bus),
        .y_out     (ghash_y_out),
        .ready     (ghash_core_ready)
    );

    wire ghash_ready_eff = ghash_core_ready && !ghash_clear_pulse && !ghash_load_pulse && !ghash_next_pulse;

    // -------------------------------------------------------------------------
    // ChaCha20 IETF Core (secworks/chacha, RFC 8439 mapping)
    // -------------------------------------------------------------------------
    reg         chacha_init_pulse = 1'b0;
    reg         chacha_next_pulse = 1'b0;
    reg [4:0]   chacha_rounds_reg = 5'd20;
    reg [31:0]  chacha_key_reg [0:7];
    reg [31:0]  chacha_iv_reg  [0:2];
    reg [31:0]  chacha_ctr_reg = 32'd0;

    wire         chacha_core_ready;
    wire [511:0] chacha_core_out;
    wire         chacha_core_valid;

    generate
        if (ENABLE_CHACHA != 0) begin : gen_chacha
            // secworks/chacha runs l2b() on key[0..7] and iv[0..1], and uses ctr[31:0]/ctr[63:32] directly.
            // Pre-swapping LE32 software words feeds exact RFC 8439 state[4..11], state[12]=ctr, state[13..15]=nonce.
            wire [255:0] chacha_key_bus = {
                bswap32(chacha_key_reg[0]), bswap32(chacha_key_reg[1]),
                bswap32(chacha_key_reg[2]), bswap32(chacha_key_reg[3]),
                bswap32(chacha_key_reg[4]), bswap32(chacha_key_reg[5]),
                bswap32(chacha_key_reg[6]), bswap32(chacha_key_reg[7])
            };
            wire [63:0] chacha_iv_bus  = {bswap32(chacha_iv_reg[1]), bswap32(chacha_iv_reg[2])};
            wire [63:0] chacha_ctr_bus = {chacha_iv_reg[0], chacha_ctr_reg};

            chacha_core u_chacha (
                .clk            (clk),
                .reset_n        (rst_n),
                .init           (chacha_init_pulse),
                .next           (chacha_next_pulse),
                .key            (chacha_key_bus),
                .keylen         (1'b1),
                .iv             (chacha_iv_bus),
                .ctr            (chacha_ctr_bus),
                .rounds         (chacha_rounds_reg),
                .data_in        (512'd0),
                .ready          (chacha_core_ready),
                .data_out       (chacha_core_out),
                .data_out_valid (chacha_core_valid)
            );
        end else begin : gen_no_chacha
            assign chacha_core_ready = 1'b0;
            assign chacha_core_out   = 512'd0;
            assign chacha_core_valid = 1'b0;
        end
    endgenerate

    wire chacha_ready_eff = chacha_core_ready && !chacha_init_pulse && !chacha_next_pulse;
    wire chacha_valid_eff = chacha_core_valid && !chacha_init_pulse && !chacha_next_pulse;

    wire [31:0] crypto_cap_val = {
        28'd0,
        (ENABLE_AES_DEC != 0) ? 1'b1 : 1'b0,
        (ENABLE_CHACHA != 0) ? 1'b1 : 1'b0,
        1'b1,
        1'b1
    };

    // -------------------------------------------------------------------------
    // AHB-Lite Interface (Single-Cycle)
    // -------------------------------------------------------------------------
    reg        dph_active = 1'b0;
    reg        dph_write  = 1'b0;
    reg [7:0]  dph_waddr  = 8'd0; // haddr[9:2]
    reg [31:0] reg_rdata  = 32'd0;

    integer i;
    initial begin
        for (i = 0; i < 8; i = i + 1) begin
            aes_key_reg[i]    = 32'd0;
            chacha_key_reg[i] = 32'd0;
        end
        for (i = 0; i < 4; i = i + 1) begin
            aes_blk_reg[i]     = 32'd0;
            ghash_h_reg[i]     = 32'd0;
            ghash_x_reg[i]     = 32'd0;
            ghash_yload_reg[i] = 32'd0;
        end
        for (i = 0; i < 3; i = i + 1)
            chacha_iv_reg[i] = 32'd0;
    end

    always @(*) begin
        hrdata = reg_rdata;
    end

    wire [6:0] wr_off = dph_waddr[6:0];
    wire [6:0] rd_off = haddr[8:2];

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            dph_active        <= 1'b0;
            dph_write         <= 1'b0;
            dph_waddr         <= 8'd0;
            reg_rdata         <= 32'd0;
            aes_init_pulse    <= 1'b0;
            aes_next_pulse    <= 1'b0;
            aes_encdec_reg    <= 1'b1;
            aes_keylen_reg    <= 1'b0;
            ghash_clear_pulse <= 1'b0;
            ghash_next_pulse  <= 1'b0;
            ghash_load_pulse  <= 1'b0;
            chacha_init_pulse <= 1'b0;
            chacha_next_pulse <= 1'b0;
            chacha_rounds_reg <= 5'd20;
            chacha_ctr_reg    <= 32'd0;
            for (i = 0; i < 8; i = i + 1) begin
                aes_key_reg[i]    <= 32'd0;
                chacha_key_reg[i] <= 32'd0;
            end
            for (i = 0; i < 4; i = i + 1) begin
                aes_blk_reg[i]     <= 32'd0;
                ghash_h_reg[i]     <= 32'd0;
                ghash_x_reg[i]     <= 32'd0;
                ghash_yload_reg[i] <= 32'd0;
            end
            for (i = 0; i < 3; i = i + 1)
                chacha_iv_reg[i] <= 32'd0;
        end else begin
            aes_init_pulse    <= 1'b0;
            aes_next_pulse    <= 1'b0;
            ghash_clear_pulse <= 1'b0;
            ghash_next_pulse  <= 1'b0;
            ghash_load_pulse  <= 1'b0;
            chacha_init_pulse <= 1'b0;
            chacha_next_pulse <= 1'b0;

            // Data Phase Writes
            if (dph_active && dph_write) begin
                if (wr_off == 7'h04) begin // 0x010 AES_CTRL
                    aes_encdec_reg <= hwdata[2];
                    aes_keylen_reg <= hwdata[3];
                    if (hwdata[0])
                        aes_init_pulse <= 1'b1;
                    else if (hwdata[1])
                        aes_next_pulse <= 1'b1;
                end else if (wr_off >= 7'h08 && wr_off <= 7'h0F) begin // 0x020..0x03C AES_KEY0..7
                    aes_key_reg[wr_off[2:0]] <= hwdata;
                end else if (wr_off >= 7'h10 && wr_off <= 7'h13) begin // 0x040..0x04C AES_BLK0..3
                    aes_blk_reg[wr_off[1:0]] <= hwdata;
                end else if (wr_off == 7'h20) begin // 0x080 GHASH_CTRL
                    if (hwdata[0])
                        ghash_clear_pulse <= 1'b1;
                    else if (hwdata[2])
                        ghash_load_pulse <= 1'b1;
                    else if (hwdata[1])
                        ghash_next_pulse <= 1'b1;
                end else if (wr_off >= 7'h24 && wr_off <= 7'h27) begin // 0x090..0x09C GHASH_H0..3
                    ghash_h_reg[wr_off[1:0]] <= hwdata;
                end else if (wr_off >= 7'h28 && wr_off <= 7'h2B) begin // 0x0A0..0x0AC GHASH_X0..3
                    ghash_x_reg[wr_off[1:0]] <= hwdata;
                end else if (wr_off >= 7'h2C && wr_off <= 7'h2F) begin // 0x0B0..0x0BC GHASH_Y0..3
                    ghash_yload_reg[wr_off[1:0]] <= hwdata;
                    if (wr_off == 7'h2F)
                        ghash_load_pulse <= 1'b1;
                end else if (ENABLE_CHACHA != 0 && wr_off == 7'h40) begin // 0x100 CHACHA_CTRL
                    if (hwdata[7:3] != 5'd0)
                        chacha_rounds_reg <= hwdata[7:3];
                    if (hwdata[0])
                        chacha_init_pulse <= 1'b1;
                    else if (hwdata[1])
                        chacha_next_pulse <= 1'b1;
                end else if (ENABLE_CHACHA != 0 && wr_off >= 7'h44 && wr_off <= 7'h4B) begin // 0x110..0x12C CHACHA_KEY0..7
                    chacha_key_reg[wr_off[2:0] ^ 3'd4] <= hwdata;
                end else if (ENABLE_CHACHA != 0 && wr_off >= 7'h4C && wr_off <= 7'h4E) begin // 0x130..0x138 CHACHA_IV0..2
                    chacha_iv_reg[wr_off[1:0]] <= hwdata;
                end else if (ENABLE_CHACHA != 0 && wr_off == 7'h4F) begin // 0x13C CHACHA_CTR
                    chacha_ctr_reg <= hwdata;
                end
            end

            // Address Phase Latch & Read Pre-Fetch
            if (hready_in) begin
                dph_active <= hsel && htrans[1];
                dph_write  <= hwrite;
                dph_waddr  <= haddr[9:2];

                if (hsel && htrans[1] && !hwrite) begin
                    if (rd_off == 7'h00)
                        reg_rdata <= CRYPTO_ID_VAL;
                    else if (rd_off == 7'h01)
                        reg_rdata <= crypto_cap_val;
                    else if (rd_off == 7'h04)
                        reg_rdata <= {28'd0, aes_keylen_reg, aes_encdec_reg, 2'b00};
                    else if (rd_off == 7'h05)
                        reg_rdata <= {30'd0, aes_valid_eff, aes_ready_eff};
                    else if (rd_off >= 7'h08 && rd_off <= 7'h0F)
                        reg_rdata <= aes_key_reg[rd_off[2:0]];
                    else if (rd_off >= 7'h10 && rd_off <= 7'h13)
                        reg_rdata <= aes_blk_reg[rd_off[1:0]];
                    else if (rd_off == 7'h14)
                        reg_rdata <= aes_core_result[127:96];
                    else if (rd_off == 7'h15)
                        reg_rdata <= aes_core_result[95:64];
                    else if (rd_off == 7'h16)
                        reg_rdata <= aes_core_result[63:32];
                    else if (rd_off == 7'h17)
                        reg_rdata <= aes_core_result[31:0];
                    else if (rd_off == 7'h21)
                        reg_rdata <= {31'd0, ghash_ready_eff};
                    else if (rd_off >= 7'h24 && rd_off <= 7'h27)
                        reg_rdata <= ghash_h_reg[rd_off[1:0]];
                    else if (rd_off >= 7'h28 && rd_off <= 7'h2B)
                        reg_rdata <= ghash_x_reg[rd_off[1:0]];
                    else if (rd_off == 7'h2C)
                        reg_rdata <= ghash_y_out[127:96];
                    else if (rd_off == 7'h2D)
                        reg_rdata <= ghash_y_out[95:64];
                    else if (rd_off == 7'h2E)
                        reg_rdata <= ghash_y_out[63:32];
                    else if (rd_off == 7'h2F)
                        reg_rdata <= ghash_y_out[31:0];
                    else if (ENABLE_CHACHA != 0 && rd_off == 7'h40)
                        reg_rdata <= {24'd0, chacha_rounds_reg, 3'b000};
                    else if (ENABLE_CHACHA != 0 && rd_off == 7'h41)
                        reg_rdata <= {30'd0, chacha_valid_eff, chacha_ready_eff};
                    else if (ENABLE_CHACHA != 0 && rd_off >= 7'h44 && rd_off <= 7'h4B)
                        reg_rdata <= chacha_key_reg[rd_off[2:0] ^ 3'd4];
                    else if (ENABLE_CHACHA != 0 && rd_off >= 7'h4C && rd_off <= 7'h4E)
                        reg_rdata <= chacha_iv_reg[rd_off[1:0]];
                    else if (ENABLE_CHACHA != 0 && rd_off == 7'h4F)
                        reg_rdata <= chacha_ctr_reg;
                    else if (ENABLE_CHACHA != 0 && rd_off >= 7'h50 && rd_off <= 7'h5F) begin
                        case (rd_off[3:0])
                            4'h0: reg_rdata <= bswap32(chacha_core_out[511:480]);
                            4'h1: reg_rdata <= bswap32(chacha_core_out[479:448]);
                            4'h2: reg_rdata <= bswap32(chacha_core_out[447:416]);
                            4'h3: reg_rdata <= bswap32(chacha_core_out[415:384]);
                            4'h4: reg_rdata <= bswap32(chacha_core_out[383:352]);
                            4'h5: reg_rdata <= bswap32(chacha_core_out[351:320]);
                            4'h6: reg_rdata <= bswap32(chacha_core_out[319:288]);
                            4'h7: reg_rdata <= bswap32(chacha_core_out[287:256]);
                            4'h8: reg_rdata <= bswap32(chacha_core_out[255:224]);
                            4'h9: reg_rdata <= bswap32(chacha_core_out[223:192]);
                            4'hA: reg_rdata <= bswap32(chacha_core_out[191:160]);
                            4'hB: reg_rdata <= bswap32(chacha_core_out[159:128]);
                            4'hC: reg_rdata <= bswap32(chacha_core_out[127:96]);
                            4'hD: reg_rdata <= bswap32(chacha_core_out[95:64]);
                            4'hE: reg_rdata <= bswap32(chacha_core_out[63:32]);
                            4'hF: reg_rdata <= bswap32(chacha_core_out[31:0]);
                        endcase
                    end else begin
                        reg_rdata <= 32'd0;
                    end
                end
            end
        end
    end

endmodule

`default_nettype wire
