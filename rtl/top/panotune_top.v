// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Hardware Top-Level (Milestone 1: Hazard3 SoC + 8 KB BRAM memory stub)
// Milestone 2 replaces the 8 KB BRAM memory stub with lpddr_ctrl + lpddr_phy_s3e.

`timescale 1ns / 1ps

module panotune_top (
    input  wire osc_clk,
    input  wire button,
    output wire led_red,
    output wire led_green,
    output wire led_blue,

    output wire spi_cs_n,
    output wire spi_clk,
    output wire spi_mosi,
    input  wire spi_miso,

    output wire uart_txd,
    input  wire uart_rxd
);

    wire clk_50, clk_50_90, clk_50_180, clk_50_270, clk_25;
    wire dcm_locked, rst_n;
    wire soft_reset_req;

    reg soft_rst_n = 1'b1;
    always @(posedge clk_25) begin
        soft_rst_n <= ~soft_reset_req;
    end

    wire clk_100_in;
`ifdef SIMULATION
    assign clk_100_in = osc_clk;
`else
    IBUFG u_ibufg_osc (
        .I(osc_clk),
        .O(clk_100_in)
    );
`endif

    clock_reset_gen u_clk_rst (
        .clk_100_in (clk_100_in),
        .ext_rst_n  (1'b1),
        .clk_50     (clk_50),
        .clk_50_90  (clk_50_90),
        .clk_50_180 (clk_50_180),
        .clk_50_270 (clk_50_270),
        .clk_25     (clk_25),
        .dcm_locked (dcm_locked),
        .rst_n      (rst_n)
    );

    // Memory Bus (connected to 8 KB BRAM stub in M1; LPDDR in M2)
    wire        mem_req, mem_we, mem_burst;
    wire [24:2] mem_addr;
    wire [31:0] mem_wdata;
    wire [3:0]  mem_wstrb;
    reg  [31:0] mem_rdata = 32'd0;
    reg         mem_rvalid = 1'b0;
    wire        mem_ready;

    (* ram_style = "block" *) reg [31:0] stub_mem [0:2047];
    reg        burst_active = 1'b0;
    reg [1:0]  burst_cnt    = 2'd0;
    reg [10:0] burst_addr   = 11'd0;

    assign mem_ready = !burst_active;

    wire [10:0] stub_addr = burst_active ? (burst_addr + {9'd0, burst_cnt}) : mem_addr[12:2];
    wire        stub_we   = !burst_active && mem_req && mem_we;

    always @(posedge clk_25) begin
        if (stub_we) begin
            if (mem_wstrb[0]) stub_mem[stub_addr][7:0]   <= mem_wdata[7:0];
            if (mem_wstrb[1]) stub_mem[stub_addr][15:8]  <= mem_wdata[15:8];
            if (mem_wstrb[2]) stub_mem[stub_addr][23:16] <= mem_wdata[23:16];
            if (mem_wstrb[3]) stub_mem[stub_addr][31:24] <= mem_wdata[31:24];
        end
        mem_rdata <= stub_mem[stub_addr];
    end

    always @(posedge clk_25 or negedge rst_n) begin
        if (!rst_n) begin
            burst_active <= 1'b0;
            burst_cnt    <= 2'd0;
            burst_addr   <= 11'd0;
            mem_rvalid   <= 1'b0;
        end else begin
            mem_rvalid <= 1'b0;
            if (!burst_active) begin
                if (mem_req && !mem_we) begin
                    if (mem_burst) begin
                        burst_active <= 1'b1;
                        burst_cnt    <= 2'd0;
                        burst_addr   <= mem_addr[12:2];
                    end else begin
                        mem_rvalid <= 1'b1;
                    end
                end
            end else begin
                mem_rvalid <= 1'b1;
                if (burst_cnt == 2'd3)
                    burst_active <= 1'b0;
                else
                    burst_cnt <= burst_cnt + 2'd1;
            end
        end
    end

    wire soc_rst_n = rst_n && soft_rst_n;

    panotune_soc #(
        .BOOT_INIT_HEX ("build/boot.hex"),
        .CLK_MHZ       (8'd25)
    ) u_soc (
        .clk            (clk_25),
        .rst_n          (soc_rst_n),
        .dcm_locked     (dcm_locked),
        .mem_init_done  (1'b1),
        .mem_req        (mem_req),
        .mem_we         (mem_we),
        .mem_burst      (mem_burst),
        .mem_addr       (mem_addr),
        .mem_wdata      (mem_wdata),
        .mem_wstrb      (mem_wstrb),
        .mem_rdata      (mem_rdata),
        .mem_rvalid     (mem_rvalid),
        .mem_ready      (mem_ready),
        .spi_cs_n       (spi_cs_n),
        .spi_clk        (spi_clk),
        .spi_mosi       (spi_mosi),
        .spi_miso       (spi_miso),
        .button         (button),
        .led_red        (led_red),
        .led_green      (led_green),
        .led_blue       (led_blue),
        .usb_rst_n      (),
        .uhub_rst_n     (),
        .eth_rst_n      (),
        .uart_txd       (uart_txd),
        .uart_rxd       (uart_rxd),
        .soft_reset_req (soft_reset_req)
    );

endmodule
