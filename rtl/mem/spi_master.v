// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune SPI Mode 0 Flash Master Controller (0x1000_2000)

`timescale 1ns / 1ps

module spi_master (
    input  wire        clk,
    input  wire        rst_n,

    // AHB-Lite Slave
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    // External SPI Flash Pins (M25P80)
    output reg         spi_cs_n,
    output reg         spi_clk,
    output wire        spi_mosi,
    input  wire        spi_miso
);

    reg        cs_assert = 1'b0;
    reg [7:0]  clk_div   = 8'd1; // default 12.5 MHz @ 50 MHz
    reg        busy      = 1'b0;
    reg        rx_valid  = 1'b0;
    reg [31:0] tx_shift  = 32'd0;
    reg [31:0] rx_shift  = 32'd0;
    reg [31:0] rx_word   = 32'd0;
    reg [5:0]  bit_cnt   = 6'd0;
    reg [7:0]  div_cnt   = 8'd0;

    reg        dph_active = 1'b0;
    reg        dph_write  = 1'b0;
    reg [7:0]  dph_addr   = 8'd0;

    assign spi_mosi = tx_shift[31];

    always @(*) begin
        case (dph_addr[3:2])
            2'd0: hrdata = {16'd0, clk_div, 7'd0, cs_assert};
            2'd1: hrdata = {30'd0, rx_valid, busy};
            2'd2: hrdata = {24'd0, rx_word[7:0]};
            2'd3: hrdata = rx_word;
            default: hrdata = 32'd0;
        endcase
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            cs_assert  <= 1'b0;
            clk_div    <= 8'd1;
            busy       <= 1'b0;
            rx_valid   <= 1'b0;
            tx_shift   <= 32'd0;
            rx_shift   <= 32'd0;
            rx_word    <= 32'd0;
            bit_cnt    <= 6'd0;
            div_cnt    <= 8'd0;
            spi_cs_n   <= 1'b1;
            spi_clk    <= 1'b0;
            dph_active <= 1'b0;
            dph_write  <= 1'b0;
            dph_addr   <= 8'd0;
        end else begin
            spi_cs_n <= ~cs_assert;

            // SPI Mode 0 Shift Engine:
            //   - Sample MISO on rising edge (MOSI held stable)
            //   - Advance MOSI on falling edge
            if (busy) begin
                if (div_cnt == 8'd0) begin
                    div_cnt <= clk_div;
                    if (!spi_clk) begin
                        spi_clk  <= 1'b1;
                        rx_shift <= {rx_shift[30:0], spi_miso};
                    end else begin
                        spi_clk  <= 1'b0;
                        tx_shift <= {tx_shift[30:0], 1'b0};
                        if (bit_cnt == 6'd1) begin
                            busy     <= 1'b0;
                            rx_valid <= 1'b1;
                            rx_word  <= rx_shift;
                        end else begin
                            bit_cnt <= bit_cnt - 6'd1;
                        end
                    end
                end else begin
                    div_cnt <= div_cnt - 8'd1;
                end
            end else begin
                spi_clk <= 1'b0;
            end

            // AHB-Lite write data phase
            if (dph_active && dph_write) begin
                case (dph_addr[3:2])
                    2'd0: begin // SPI_CTRL
                        cs_assert <= hwdata[0];
                        spi_cs_n  <= ~hwdata[0];
                        clk_div   <= hwdata[15:8];
                    end
                    2'd2: begin // SPI_TXRX (8-bit)
                        if (!busy) begin
                            tx_shift <= {hwdata[7:0], 24'd0};
                            rx_shift <= 32'd0;
                            bit_cnt  <= 6'd8;
                            div_cnt  <= clk_div;
                            busy     <= 1'b1;
                            rx_valid <= 1'b0;
                            spi_clk  <= 1'b0;
                        end
                    end
                    2'd3: begin // SPI_TXRX32 (32-bit MSB-first)
                        if (!busy) begin
                            tx_shift <= hwdata;
                            rx_shift <= 32'd0;
                            bit_cnt  <= 6'd32;
                            div_cnt  <= clk_div;
                            busy     <= 1'b1;
                            rx_valid <= 1'b0;
                            spi_clk  <= 1'b0;
                        end
                    end
                    default: ;
                endcase
            end

            // AHB-Lite address phase
            if (hready_in) begin
                dph_active <= hsel && htrans[1];
                dph_write  <= hwrite;
                if (hsel && htrans[1])
                    dph_addr <= haddr[7:0];
            end
        end
    end

    assign hreadyout = 1'b1;
    assign hresp     = 1'b0;

endmodule
