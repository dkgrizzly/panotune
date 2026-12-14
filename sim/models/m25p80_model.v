// SPDX-License-Identifier: GPL-3.0-or-later
// Behavioral Micron M25P80 1 MB SPI Flash Simulation Model (SPI Mode 0)

`timescale 1ns / 1ps

module m25p80_model #(
    parameter        INIT_HEX     = "",
    parameter integer FLASH_BYTES = 1048576, // 1 MB default (4 MB G1 SPIFS, 16 MB G2 M25P128)
    parameter integer SECTOR_BYTES = 65536,  // 64 KB default (262144 for M25P128)
    parameter [23:0] JEDEC_ID     = 24'h202014
) (
    input  wire spi_cs_n,
    input  wire spi_clk,
    input  wire spi_mosi,
    output reg  spi_miso
);

    localparam integer ADDR_MASK = FLASH_BYTES - 1;
    reg [7:0] mem [0:FLASH_BYTES-1];

    integer idx;
    initial begin
        for (idx = 0; idx < FLASH_BYTES; idx = idx + 1)
            mem[idx] = 8'hFF;
        if (INIT_HEX != "")
            $readmemh(INIT_HEX, mem);
        spi_miso = 1'b1;
    end

    reg [7:0]  rx_byte  = 8'd0;
    reg [7:0]  tx_byte  = 8'hFF;
    reg [2:0]  bit_cnt  = 3'd0;
    reg [31:0] byte_pos = 32'd0;
    reg [7:0]  cmd      = 8'd0;
    reg [23:0] addr     = 24'd0;
    reg        wel      = 1'b0;

    // Sample MOSI on rising edge; async reset when spi_cs_n is high
    always @(posedge spi_clk or posedge spi_cs_n) begin
        if (spi_cs_n) begin
            if (cmd == 8'h20 || cmd == 8'hD8 || cmd == 8'h02 || cmd == 8'h01)
                wel <= 1'b0;
            bit_cnt  <= 3'd0;
            byte_pos <= 32'd0;
            cmd      <= 8'd0;
            rx_byte  <= 8'd0;
            tx_byte  <= 8'hFF;
        end else begin
            rx_byte <= {rx_byte[6:0], spi_mosi};
            if (bit_cnt == 3'd7) begin
                bit_cnt <= 3'd0;
                begin : byte_done
                    reg [7:0] full_byte;
                    integer   er_i;
                    full_byte = {rx_byte[6:0], spi_mosi};
                    if (byte_pos == 32'd0) begin
                        cmd <= full_byte;
                        if (full_byte == 8'h9F)
                            tx_byte <= JEDEC_ID[23:16];
                        else if (full_byte == 8'h05)
                            tx_byte <= {6'd0, wel, 1'b0};
                        else
                            tx_byte <= 8'hFF;
                        if (full_byte == 8'h06)
                            wel <= 1'b1;
                        else if (full_byte == 8'h04)
                            wel <= 1'b0;
                    end else begin
                        case (cmd)
                            8'h9F: begin
                                if (byte_pos == 32'd1)      tx_byte <= JEDEC_ID[15:8];
                                else if (byte_pos == 32'd2) tx_byte <= JEDEC_ID[7:0];
                                else                        tx_byte <= 8'h00;
                            end
                            8'h05: begin
                                tx_byte <= {6'd0, wel, 1'b0};
                            end
                            8'hAB: begin
                                if (byte_pos >= 32'd3)
                                    tx_byte <= 8'h13;
                                else
                                    tx_byte <= 8'hFF;
                            end
                            8'h01: begin
                                // WRSR status write (BP bits kept clear in simulation model)
                            end
                            8'h03: begin
                                if (byte_pos == 32'd1) begin
                                    addr[23:16] <= full_byte;
                                end else if (byte_pos == 32'd2) begin
                                    addr[15:8] <= full_byte;
                                end else if (byte_pos == 32'd3) begin
                                    addr[7:0] <= full_byte;
                                    tx_byte   <= mem[{addr[23:8], full_byte} & ADDR_MASK];
                                    addr      <= {addr[23:8], full_byte} + 24'd1;
                                end else begin
                                    tx_byte <= mem[addr & ADDR_MASK];
                                    addr    <= addr + 24'd1;
                                end
                            end
                            8'h20: begin
                                if (byte_pos == 32'd1) begin
                                    addr[23:16] <= full_byte;
                                end else if (byte_pos == 32'd2) begin
                                    addr[15:8] <= full_byte;
                                end else if (byte_pos == 32'd3) begin
                                    addr[7:0] <= full_byte;
                                    if (wel) begin
                                        for (er_i = 0; er_i < 4096; er_i = er_i + 1)
                                            mem[{addr[23:12], er_i[11:0]} & ADDR_MASK] <= 8'hFF;
                                    end
                                end
                            end
                            8'hD8: begin
                                if (byte_pos == 32'd1) begin
                                    addr[23:16] <= full_byte;
                                end else if (byte_pos == 32'd2) begin
                                    addr[15:8] <= full_byte;
                                end else if (byte_pos == 32'd3) begin
                                    addr[7:0] <= full_byte;
                                    if (wel) begin
                                        if (SECTOR_BYTES == 262144) begin
                                            for (er_i = 0; er_i < 262144; er_i = er_i + 1)
                                                mem[{addr[23:18], er_i[17:0]} & ADDR_MASK] <= 8'hFF;
                                        end else begin
                                            for (er_i = 0; er_i < 65536; er_i = er_i + 1)
                                                mem[{addr[23:16], er_i[15:0]} & ADDR_MASK] <= 8'hFF;
                                        end
                                    end
                                end
                            end
                            8'h02: begin
                                if (byte_pos == 32'd1) begin
                                    addr[23:16] <= full_byte;
                                end else if (byte_pos == 32'd2) begin
                                    addr[15:8] <= full_byte;
                                end else if (byte_pos == 32'd3) begin
                                    addr[7:0] <= full_byte;
                                end else begin
                                    if (wel)
                                        mem[addr & ADDR_MASK] <= mem[addr & ADDR_MASK] & full_byte;
                                    addr[7:0] <= addr[7:0] + 8'd1;
                                end
                            end
                            default: tx_byte <= 8'hFF;
                        endcase
                    end
                    byte_pos <= byte_pos + 32'd1;
                end
            end else begin
                bit_cnt <= bit_cnt + 3'd1;
                tx_byte <= {tx_byte[6:0], 1'b1};
            end
        end
    end

    // Drive MISO on falling edge; tri-state/high when spi_cs_n is high
    always @(negedge spi_clk or posedge spi_cs_n) begin
        if (spi_cs_n)
            spi_miso <= 1'b1;
        else
            spi_miso <= tx_byte[7];
    end

endmodule
