// SPDX-License-Identifier: GPL-3.0-or-later
// 2 KB Dual-Port Mixed-Width Packet Buffer (Port A: 2048x8, Port B: 512x32 LE)

`timescale 1ns / 1ps

module dp_bram_8x32 (
    // Port A: Byte-wide MII side (rx_clk or tx_clk)
    input  wire        clk_a,
    input  wire        en_a,
    input  wire        we_a,
    input  wire [10:0] addr_a,
    input  wire [7:0]  din_a,
    output wire [7:0]  dout_a,

    // Port B: 32-bit Little-Endian CPU side (clk_25)
    input  wire        clk_b,
    input  wire        en_b,
    input  wire        we_b,
    input  wire [8:0]  addr_b,
    input  wire [31:0] din_b,
    output wire [31:0] dout_b
);

`ifdef SIMULATION
    reg [7:0]  mem [0:2047];
    reg [7:0]  q_a = 8'd0;
    reg [31:0] q_b = 32'd0;

    integer k;
    initial begin
        for (k = 0; k < 2048; k = k + 1)
            mem[k] = 8'd0;
    end

    always @(posedge clk_a) begin
        if (en_a) begin
            if (we_a) begin
                mem[addr_a] <= din_a;
                q_a         <= din_a;
            end else begin
                q_a         <= mem[addr_a];
            end
        end
    end

    always @(posedge clk_b) begin
        if (en_b) begin
            if (we_b) begin
                mem[{addr_b, 2'b00}] <= din_b[7:0];
                mem[{addr_b, 2'b01}] <= din_b[15:8];
                mem[{addr_b, 2'b10}] <= din_b[23:16];
                mem[{addr_b, 2'b11}] <= din_b[31:24];
                q_b                  <= din_b;
            end else begin
                q_b <= {mem[{addr_b, 2'b11}], mem[{addr_b, 2'b10}],
                        mem[{addr_b, 2'b01}], mem[{addr_b, 2'b00}]};
            end
        end
    end

    assign dout_a = q_a;
    assign dout_b = q_b;
`else
    wire       dopa_unused;
    wire [3:0] dopb_unused;

    RAMB16_S9_S36 #(
        .WRITE_MODE_A ("WRITE_FIRST"),
        .WRITE_MODE_B ("WRITE_FIRST")
    ) u_ramb16 (
        .CLKA   (clk_a),
        .ENA    (en_a),
        .WEA    (we_a),
        .SSRA   (1'b0),
        .ADDRA  (addr_a),
        .DIA    (din_a),
        .DIPA   (1'b0),
        .DOA    (dout_a),
        .DOPA   (dopa_unused),

        .CLKB   (clk_b),
        .ENB    (en_b),
        .WEB    (we_b),
        .SSRB   (1'b0),
        .ADDRB  (addr_b),
        .DIB    (din_b),
        .DIPB   (4'b0000),
        .DOB    (dout_b),
        .DOPB   (dopb_unused)
    );
`endif

endmodule
