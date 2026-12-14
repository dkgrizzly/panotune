// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 10/100/1000 GMII + MII Ethernet MAC Loopback & CRC-32 Testbench

`timescale 1ns / 1ps

module tb_eth_gmii;

    reg clk_50  = 1'b0; // 50 MHz SoC bus clock
    reg clk_125 = 1'b0; // 125 MHz GMII clock
    reg clk_25  = 1'b0; // 25 MHz MII clock
    reg rst_n   = 1'b0;

    always #10.0 clk_50  = ~clk_50;
    always #4.0  clk_125 = ~clk_125;
    always #20.0 clk_25  = ~clk_25;

    reg        hsel   = 1'b0;
    reg [1:0]  htrans = 2'b00;
    reg        hwrite = 1'b0;
    reg [31:0] haddr  = 32'd0;
    reg [31:0] hwdata = 32'd0;
    wire [31:0] hrdata;
    wire       hreadyout, hresp, eth_irq;

    wire       eth_mdc;
    tri1       eth_mdio;
    wire       eth_txen, eth_txer, eth_gtx_clk_out;
    wire [3:0] eth_txd, eth_txd_hi;

    reg        gmii_loop = 1'b1;
    wire       eth_rxc   = gmii_loop ? clk_125 : clk_25;
    wire       eth_txc   = clk_25;
    reg        bad_fcs   = 1'b0;
    wire [3:0] eth_rxd    = bad_fcs ? (eth_txd ^ 4'h1) : eth_txd;
    wire [3:0] eth_rxd_hi = eth_txd_hi;
    wire       eth_rxdv   = eth_txen;

    eth_mac #(
        .CLK_MHZ      (50),
        .SUPPORT_GMII (1)
    ) dut (
        .clk             (clk_50),
        .rst_n           (rst_n),
        .hsel            (hsel),
        .htrans          (htrans),
        .hwrite          (hwrite),
        .haddr           (haddr),
        .hwdata          (hwdata),
        .hready_in       (1'b1),
        .hrdata          (hrdata),
        .hreadyout       (hreadyout),
        .hresp           (hresp),
        .eth_irq         (eth_irq),
        .eth_mdio        (eth_mdio),
        .eth_mdc         (eth_mdc),
        .eth_rxd         (eth_rxd),
        .eth_rxd_hi      (eth_rxd_hi),
        .eth_rxdv        (eth_rxdv),
        .eth_rxc         (eth_rxc),
        .eth_rxer        (1'b0),
        .eth_txer        (eth_txer),
        .eth_txc         (eth_txc),
        .eth_txen        (eth_txen),
        .eth_txd         (eth_txd),
        .eth_txd_hi      (eth_txd_hi),
        .eth_gtx_clk_in  (clk_125),
        .eth_gtx_clk_out (eth_gtx_clk_out),
        .eth_col         (1'b0),
        .eth_crs         (1'b0),
        .eth_int_n       (1'b1),
        .eth_link        (1'b1)
    );

    task ahb_write;
        input [31:0] addr;
        input [31:0] data;
        begin
            @(posedge clk_50);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b1;
            haddr  <= addr;
            @(posedge clk_50);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            hwdata <= data;
            @(posedge clk_50);
        end
    endtask

    task ahb_read;
        input  [31:0] addr;
        output [31:0] data;
        begin
            @(posedge clk_50);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b0;
            haddr  <= addr;
            @(posedge clk_50);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            #1;
            data = hrdata;
            @(posedge clk_50);
        end
    endtask

    reg [31:0] st, rxlen, r0, r1, drops;
    integer k;

    initial begin
        #100;
        rst_n = 1'b1;
        #400;

        // 1. Test 1000M GMII mode (REG_ETH_CTRL = 0x13: GMII | TX_EN | RX_EN)
        gmii_loop = 1'b1;
        ahb_write(32'h1000_5000, 32'h0000_0013);
        #400;

        // Write 60-byte test frame into TX buffer (15 words)
        ahb_write(32'h1000_5800, 32'hAABB_CCDD);
        ahb_write(32'h1000_5804, 32'h1122_3344);
        for (k = 2; k < 15; k = k + 1)
            ahb_write(32'h1000_5800 + (k * 4), 32'h1000_0000 + k);

        ahb_write(32'h1000_5010, 32'd60); // TX_PUSH
        #2500;

        ahb_read(32'h1000_5004, st);
        if (!st[0]) begin
            $display("FAIL: GMII RX frame not available (status=%08x)", st);
            $fatal(1);
        end
        ahb_read(32'h1000_5008, rxlen);
        ahb_read(32'h1000_5800, r0);
        ahb_read(32'h1000_5804, r1);
        if (rxlen[10:0] !== 11'd60 || r0 !== 32'hAABB_CCDD || r1 !== 32'h1122_3344) begin
            $display("FAIL: GMII loopback mismatch len=%0d r0=%08x r1=%08x", rxlen[10:0], r0, r1);
            $fatal(1);
        end
        ahb_write(32'h1000_500C, 32'd1); // RX_POP

        // Bad FCS drop check in GMII mode (corrupt payload/FCS after SFD)
        ahb_write(32'h1000_5010, 32'd60);
        #160;
        bad_fcs = 1'b1;
        #2400;
        bad_fcs = 1'b0;
        ahb_read(32'h1000_5004, st);
        ahb_read(32'h1000_501C, drops);
        if (st[0] || drops !== 32'd1) begin
            $display("FAIL: GMII bad FCS check st=%08x drops=%0d", st, drops);
            $fatal(1);
        end

        // 2. Dynamically switch to 100M MII mode (REG_ETH_CTRL = 0x03)
        gmii_loop = 1'b0;
        ahb_write(32'h1000_5000, 32'h0000_0003);
        #500;
        ahb_write(32'h1000_5800, 32'h5566_7788);
        ahb_write(32'h1000_5010, 32'd60);
        #8000;
        ahb_read(32'h1000_5004, st);
        ahb_read(32'h1000_5800, r0);
        if (!st[0] || r0 !== 32'h5566_7788) begin
            $display("FAIL: MII dynamic switch mismatch st=%08x r0=%08x", st, r0);
            $fatal(1);
        end

        $display("ALL G2 GMII (1000M) + MII (100M) MAC CHECKS PASSED");
        $finish;
    end

endmodule
