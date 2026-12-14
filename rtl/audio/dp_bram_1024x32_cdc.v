// SPDX-License-Identifier: GPL-3.0-or-later
// 1024 x 32-bit Dual-Clock BRAM FIFO Storage (4 KB, 2x RAMB16_S18_S18, clk_25 Write / audio_mclk Read)

`timescale 1ns / 1ps

module dp_bram_1024x32_cdc (
    input  wire        wr_clk,
    input  wire        wr_en,
    input  wire [9:0]  wr_addr,
    input  wire [31:0] wr_data,

    input  wire        rd_clk,
    input  wire        rd_en,
    input  wire [9:0]  rd_addr,
    output wire [31:0] rd_data
);

`ifdef SIMULATION
    reg [31:0] mem [0:1023];
    reg [31:0] q_b = 32'd0;

    integer k;
    initial begin
        for (k = 0; k < 1024; k = k + 1)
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
    wire [31:0] doa_lo_unused, doa_hi_unused;
    wire [31:0] dob_lo, dob_hi;
    wire [3:0]  dopa_lo_unused, dopa_hi_unused;
    wire [3:0]  dopb_lo_unused, dopb_hi_unused;

    RAMB16BWER #(
        .SIM_DEVICE    ("SPARTAN6"),
        .DATA_WIDTH_A  (18),
        .DATA_WIDTH_B  (18),
        .WRITE_MODE_A  ("NO_CHANGE"),
        .WRITE_MODE_B  ("READ_FIRST"),
        .DOA_REG       (0),
        .DOB_REG       (0)
    ) u_ramb16_lo (
        .CLKA   (wr_clk),
        .ENA    (wr_en),
        .WEA    ({4{wr_en}}),
        .REGCEA (1'b1),
        .RSTA   (1'b0),
        .ADDRA  ({wr_addr, 4'b0000}),
        .DIA    ({16'd0, wr_data[15:0]}),
        .DIPA   (4'b0000),
        .DOA    (doa_lo_unused),
        .DOPA   (dopa_lo_unused),

        .CLKB   (rd_clk),
        .ENB    (rd_en),
        .WEB    (4'b0000),
        .REGCEB (1'b1),
        .RSTB   (1'b0),
        .ADDRB  ({rd_addr, 4'b0000}),
        .DIB    (32'd0),
        .DIPB   (4'b0000),
        .DOB    (dob_lo),
        .DOPB   (dopb_lo_unused)
    );

    RAMB16BWER #(
        .SIM_DEVICE    ("SPARTAN6"),
        .DATA_WIDTH_A  (18),
        .DATA_WIDTH_B  (18),
        .WRITE_MODE_A  ("NO_CHANGE"),
        .WRITE_MODE_B  ("READ_FIRST"),
        .DOA_REG       (0),
        .DOB_REG       (0)
    ) u_ramb16_hi (
        .CLKA   (wr_clk),
        .ENA    (wr_en),
        .WEA    ({4{wr_en}}),
        .REGCEA (1'b1),
        .RSTA   (1'b0),
        .ADDRA  ({wr_addr, 4'b0000}),
        .DIA    ({16'd0, wr_data[31:16]}),
        .DIPA   (4'b0000),
        .DOA    (doa_hi_unused),
        .DOPA   (dopa_hi_unused),

        .CLKB   (rd_clk),
        .ENB    (rd_en),
        .WEB    (4'b0000),
        .REGCEB (1'b1),
        .RSTB   (1'b0),
        .ADDRB  ({rd_addr, 4'b0000}),
        .DIB    (32'd0),
        .DIPB   (4'b0000),
        .DOB    (dob_hi),
        .DOPB   (dopb_hi_unused)
    );

    assign rd_data = {dob_hi[15:0], dob_lo[15:0]};
`else
    wire [15:0] doa_lo_unused, doa_hi_unused;
    wire [1:0]  dopa_lo_unused, dopa_hi_unused;
    wire [1:0]  dopb_lo_unused, dopb_hi_unused;

    RAMB16_S18_S18 #(
        .WRITE_MODE_A ("NO_CHANGE"),
        .WRITE_MODE_B ("READ_FIRST")
    ) u_ramb16_lo (
        .CLKA   (wr_clk),
        .ENA    (wr_en),
        .WEA    (wr_en),
        .SSRA   (1'b0),
        .ADDRA  (wr_addr),
        .DIA    (wr_data[15:0]),
        .DIPA   (2'b00),
        .DOA    (doa_lo_unused),
        .DOPA   (dopa_lo_unused),

        .CLKB   (rd_clk),
        .ENB    (rd_en),
        .WEB    (1'b0),
        .SSRB   (1'b0),
        .ADDRB  (rd_addr),
        .DIB    (16'd0),
        .DIPB   (2'b00),
        .DOB    (rd_data[15:0]),
        .DOPB   (dopb_lo_unused)
    );

    RAMB16_S18_S18 #(
        .WRITE_MODE_A ("NO_CHANGE"),
        .WRITE_MODE_B ("READ_FIRST")
    ) u_ramb16_hi (
        .CLKA   (wr_clk),
        .ENA    (wr_en),
        .WEA    (wr_en),
        .SSRA   (1'b0),
        .ADDRA  (wr_addr),
        .DIA    (wr_data[31:16]),
        .DIPA   (2'b00),
        .DOA    (doa_hi_unused),
        .DOPA   (dopa_hi_unused),

        .CLKB   (rd_clk),
        .ENB    (rd_en),
        .WEB    (1'b0),
        .SSRB   (1'b0),
        .ADDRB  (rd_addr),
        .DIB    (16'd0),
        .DIPB   (2'b00),
        .DOB    (rd_data[31:16]),
        .DOPB   (dopb_hi_unused)
    );
`endif

endmodule
