// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room IEEE 802.3 Clause-22 MDIO Master (MDC = clk_25 / 20 = 1.25 MHz)

`timescale 1ns / 1ps

module eth_mdio #(
    parameter integer CLK_MHZ = 25
) (
    input  wire        clk,
    input  wire        rst_n,

    input  wire        start,
    input  wire        rw,       // 1 = Read, 0 = Write
    input  wire [4:0]  phy_addr,
    input  wire [4:0]  reg_addr,
    input  wire [15:0] wdata,

    output reg         busy,
    output reg  [15:0] rdata,

    output reg         mdc,
    output reg         mdio_o,
    output reg         mdio_oe,
    input  wire        mdio_i
);

    localparam [4:0] DIV_MAX = (CLK_MHZ >= 50) ? 5'd19 : 5'd9;

    // 64-bit MDIO frame: 32 preamble + ST(2) + OP(2) + PHYAD(5) + REGAD(5) + TA(2) + DATA(16)
    reg [4:0]  div_cnt   = 5'd0;
    reg [5:0]  bit_idx   = 6'd0;
    reg        op_rw     = 1'b0;
    reg [63:0] shift_out = 64'hFFFF_FFFF_FFFF_FFFF;
    reg [15:0] shift_in  = 16'd0;
    reg        mdio_i_r  = 1'b1;

    initial begin
        busy    = 1'b0;
        rdata   = 16'd0;
        mdc     = 1'b0;
        mdio_o  = 1'b1;
        mdio_oe = 1'b0;
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            busy      <= 1'b0;
            rdata     <= 16'd0;
            mdc       <= 1'b0;
            mdio_o    <= 1'b1;
            mdio_oe   <= 1'b0;
            div_cnt   <= 5'd0;
            bit_idx   <= 6'd0;
            op_rw     <= 1'b0;
            shift_out <= 64'hFFFF_FFFF_FFFF_FFFF;
            shift_in  <= 16'd0;
            mdio_i_r  <= 1'b1;
        end else begin
            mdio_i_r <= mdio_i;

            if (!busy) begin
                mdc     <= 1'b0;
                mdio_o  <= 1'b1;
                mdio_oe <= 1'b0;
                div_cnt <= 5'd0;
                if (start) begin
                    busy      <= 1'b1;
                    op_rw     <= rw;
                    bit_idx   <= 6'd63;
                    shift_in  <= 16'd0;
                    shift_out <= {
                        32'hFFFF_FFFF,
                        2'b01,                      // ST
                        rw ? 2'b10 : 2'b01,         // OP: 10=Read, 01=Write
                        phy_addr,
                        reg_addr,
                        rw ? 2'b11 : 2'b10,         // TA (unused during read)
                        rw ? 16'hFFFF : wdata
                    };
                    mdio_o    <= 1'b1;
                    mdio_oe   <= 1'b1;
                end
            end else begin
                if (!mdc) begin
                    // MDC low half-period: drive MDIO early for maximum setup
                    if (op_rw && (bit_idx <= 6'd17)) begin
                        mdio_oe <= 1'b0;
                        mdio_o  <= 1'b1;
                    end else begin
                        mdio_oe <= 1'b1;
                        mdio_o  <= shift_out[bit_idx];
                    end

                    if (div_cnt == DIV_MAX) begin
                        // Sample PHY read data right as MDC rises (IEEE 802.3 Clause 22):
                        // PHY launched this bit after the previous MDC rising edge.
                        if (op_rw && (bit_idx <= 6'd15))
                            shift_in[bit_idx[3:0]] <= mdio_i_r;
                        div_cnt <= 5'd0;
                        mdc     <= 1'b1;
                    end else begin
                        div_cnt <= div_cnt + 5'd1;
                    end
                end else begin
                    // MDC high half-period
                    if (div_cnt == DIV_MAX) begin
                        div_cnt <= 5'd0;
                        mdc     <= 1'b0;

                        if (bit_idx == 6'd0) begin
                            busy    <= 1'b0;
                            mdio_oe <= 1'b0;
                            mdio_o  <= 1'b1;
                            if (op_rw)
                                rdata <= shift_in;
                        end else begin
                            bit_idx <= bit_idx - 6'd1;
                        end
                    end else begin
                        div_cnt <= div_cnt + 5'd1;
                    end
                end
            end
        end
    end

endmodule
