// SPDX-License-Identifier: GPL-3.0-or-later
// 512 x 32-bit Dual-Clock BRAM FIFO Storage (clk_25 Write / audio_mclk Read)

`timescale 1ns / 1ps

module dp_bram_512x32_cdc (
    input  wire        wr_clk,
    input  wire        wr_en,
    input  wire [8:0]  wr_addr,
    input  wire [31:0] wr_data,

    input  wire        rd_clk,
    input  wire        rd_en,
    input  wire [8:0]  rd_addr,
    output wire [31:0] rd_data
);

`ifdef SIMULATION
    reg [31:0] mem [0:511];
    reg [31:0] q_b = 32'd0;

    integer k;
    initial begin
        for (k = 0; k < 512; k = k + 1)
            mem[k] = 32'd0;
    end

    always @(posedge wr_clk) begin
        if (wr_en)
            mem[wr_addr] <= wr_data;
    end

    always @(posedge rd_clk) begin
        if (rd_en)
            q_b <= mem[rd_addr];
    end

    assign rd_data = q_b;
`elsif TARGET_XC6S
    wire [31:0] dob_unused;
    wire [3:0]  dopa_unused;
    wire [3:0]  dopb_unused;

    // Spartan-6 RAMB16BWER in 36-bit SDP mode: Port A READ, Port B WRITE
    RAMB16BWER #(
        .SIM_DEVICE    ("SPARTAN6"),
        .DATA_WIDTH_A  (36),
        .DATA_WIDTH_B  (36),
        .WRITE_MODE_A  ("READ_FIRST"),
        .WRITE_MODE_B  ("READ_FIRST"),
        .DOA_REG       (0),
        .DOB_REG       (0)
    ) u_ramb16 (
        .CLKA   (rd_clk),
        .ENA    (rd_en),
        .WEA    (4'b0000),
        .REGCEA (1'b1),
        .RSTA   (1'b0),
        .ADDRA  ({rd_addr, 5'b00000}),
        .DIA    (32'd0),
        .DIPA   (4'b0000),
        .DOA    (rd_data),
        .DOPA   (dopa_unused),

        .CLKB   (wr_clk),
        .ENB    (wr_en),
        .WEB    ({4{wr_en}}),
        .REGCEB (1'b1),
        .RSTB   (1'b0),
        .ADDRB  ({wr_addr, 5'b00000}),
        .DIB    (wr_data),
        .DIPB   (4'b0000),
        .DOB    (dob_unused),
        .DOPB   (dopb_unused)
    );
`else
    wire [31:0] doa_unused;
    wire [3:0]  dopa_unused;
    wire [3:0]  dopb_unused;

    RAMB16_S36_S36 #(
        .WRITE_MODE_A ("NO_CHANGE"),
        .WRITE_MODE_B ("READ_FIRST")
    ) u_ramb16 (
        .CLKA   (wr_clk),
        .ENA    (wr_en),
        .WEA    (wr_en),
        .SSRA   (1'b0),
        .ADDRA  (wr_addr),
        .DIA    (wr_data),
        .DIPA   (4'b0000),
        .DOA    (doa_unused),
        .DOPA   (dopa_unused),

        .CLKB   (rd_clk),
        .ENB    (rd_en),
        .WEB    (1'b0),
        .SSRB   (1'b0),
        .ADDRB  (rd_addr),
        .DIB    (32'd0),
        .DIPB   (4'b0000),
        .DOB    (rd_data),
        .DOPB   (dopb_unused)
    );
`endif

endmodule
