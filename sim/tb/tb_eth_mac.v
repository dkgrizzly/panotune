// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Testbench for eth_mac (MDIO, TX auto-pad/CRC32, RX ring, 100M & 10M MII)

`timescale 1ns / 1ps

module tb_eth_mac;

    reg clk = 1'b0;
    always #20 clk = ~clk; // 25 MHz SoC bus

    reg mii_slow = 1'b0;
    reg eth_rxc = 1'b0;
    reg eth_txc = 1'b0;
    always begin
        if (mii_slow) #200 eth_rxc = ~eth_rxc; // 2.5 MHz (10M)
        else          #20  eth_rxc = ~eth_rxc; // 25 MHz (100M)
    end
    always begin
        if (mii_slow) #200 eth_txc = ~eth_txc;
        else          #20  eth_txc = ~eth_txc;
    end

    reg        rst_n = 1'b0;
    reg        hsel = 1'b0;
    reg [1:0]  htrans = 2'b00;
    reg        hwrite = 1'b0;
    reg [31:0] haddr = 32'd0;
    reg [31:0] hwdata = 32'd0;
    wire [31:0] hrdata;
    wire       hreadyout, hresp, eth_irq;

    wire       eth_mdio;
    wire       eth_mdc;
    reg [3:0]  eth_rxd = 4'd0;
    reg        eth_rxdv = 1'b0;
    reg        eth_rxer = 1'b0;
    wire       eth_txer, eth_txen;
    wire [3:0] eth_txd;

    eth_mac dut (
        .clk       (clk),
        .rst_n     (rst_n),
        .hsel      (hsel),
        .htrans    (htrans),
        .hwrite    (hwrite),
        .haddr     (haddr),
        .hwdata    (hwdata),
        .hready_in (1'b1),
        .hrdata    (hrdata),
        .hreadyout (hreadyout),
        .hresp     (hresp),
        .eth_irq   (eth_irq),
        .eth_mdio        (eth_mdio),
        .eth_mdc         (eth_mdc),
        .eth_rxd         (eth_rxd),
        .eth_rxd_hi      (4'd0),
        .eth_rxdv        (eth_rxdv),
        .eth_rxc         (eth_rxc),
        .eth_rxer        (eth_rxer),
        .eth_txer        (eth_txer),
        .eth_txc         (eth_txc),
        .eth_txen        (eth_txen),
        .eth_txd         (eth_txd),
        .eth_txd_hi      (),
        .eth_gtx_clk_in  (1'b0),
        .eth_gtx_clk_out (),
        .eth_col         (1'b0),
        .eth_crs   (1'b0),
        .eth_int_n (1'b1),
        .eth_link  (1'b1)
    );

    // Behavioral MDIO Slave (PHYAD = 1)
    reg        phy_mdio_oe  = 1'b0;
    reg        phy_mdio_o   = 1'b1;
    reg        mdio_reading = 1'b0;
    assign eth_mdio = phy_mdio_oe ? phy_mdio_o : 1'bz;

    reg [15:0] phy_regs [0:31];
    reg [6:0]  mdio_bit = 7'd0;
    reg [31:0] mdio_shift = 32'd0;
    reg [15:0] mdio_tx_data = 16'd0;
    reg        mdio_in_frame = 1'b0;
    reg [5:0]  mdio_ones = 6'd0;

    integer m_idx;
    initial begin
        for (m_idx = 0; m_idx < 32; m_idx = m_idx + 1)
            phy_regs[m_idx] = 16'h0000;
        phy_regs[1] = 16'h786D;
        phy_regs[2] = 16'h0022;
        phy_regs[3] = 16'h1619;
    end

    always @(posedge eth_mdc) begin
        if (!mdio_in_frame) begin
            if (eth_mdio === 1'b1) begin
                if (mdio_ones < 6'd32) mdio_ones <= mdio_ones + 6'd1;
            end else begin
                if (mdio_ones >= 6'd20 && eth_mdio === 1'b0) begin
                    mdio_in_frame <= 1'b1;
                    mdio_reading  <= 1'b0;
                    mdio_bit      <= 7'd1;
                    mdio_shift    <= 32'd0;
                end
                mdio_ones <= 6'd0;
            end
        end else begin
            mdio_shift <= {mdio_shift[30:0], (eth_mdio === 1'b1)};
            if (mdio_bit == 7'd13) begin
                // Captured ST(1) + OP(2) + PHYAD(5) + REGAD(5, with bit0 on eth_mdio now)
                if (mdio_shift[10:9] == 2'b10 && mdio_shift[8:4] == 5'd1) begin
                    mdio_tx_data <= phy_regs[{mdio_shift[3:0], (eth_mdio === 1'b1)}];
                    mdio_reading <= 1'b1;
                end
            end
            if (mdio_bit == 7'd14 && mdio_reading) begin
                phy_mdio_oe <= 1'b1;
                phy_mdio_o  <= 1'b0; // TA0 driven after TA1 posedge -> sampled at bit_idx==15
            end else if (mdio_bit >= 7'd15 && mdio_bit <= 7'd30 && mdio_reading) begin
                phy_mdio_o <= mdio_tx_data[30 - mdio_bit];
            end
            if (mdio_bit == 7'd31) begin
                if (!mdio_reading && mdio_shift[28:27] == 2'b01 && mdio_shift[26:22] == 5'd1) begin
                    phy_regs[mdio_shift[21:17]] <= {mdio_shift[14:0], (eth_mdio === 1'b1)};
                end
                phy_mdio_oe   <= 1'b0;
                phy_mdio_o    <= 1'b1;
                mdio_reading  <= 1'b0;
                mdio_in_frame <= 1'b0;
            end else begin
                mdio_bit <= mdio_bit + 7'd1;
            end
        end
    end

    // AHB-Lite Tasks
    task ahb_write;
        input [31:0] addr;
        input [31:0] data;
        begin
            @(posedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b1;
            haddr  <= addr;
            @(posedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            hwdata <= data;
            @(posedge clk);
        end
    endtask

    task ahb_read;
        input  [31:0] addr;
        output [31:0] data;
        begin
            @(posedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b0;
            haddr  <= addr;
            @(posedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            @(negedge clk);
            data = hrdata;
        end
    endtask

    function [31:0] crc_byte;
        input [31:0] c;
        input [7:0]  b;
        integer j;
        reg [31:0] tmp;
        reg fb;
        begin
            tmp = c;
            for (j = 0; j < 8; j = j + 1) begin
                fb = b[j] ^ tmp[0];
                tmp = {1'b0, tmp[31:1]} ^ (fb ? 32'hEDB88320 : 32'd0);
            end
            crc_byte = tmp;
        end
    endfunction

    // Task to feed an Ethernet frame into eth_rxd/rxdv with optional corrupted FCS
    task send_rx_frame;
        input integer plen;
        input [7:0]   seed;
        input         bad_crc;
        integer i;
        reg [31:0] crc;
        reg [7:0]  bval;
        begin
            @(negedge eth_rxc);
            // 7 bytes 0x55 preamble + 1 byte 0xD5 SFD
            eth_rxdv <= 1'b1;
            eth_rxer <= 1'b0;
            for (i = 0; i < 15; i = i + 1) begin
                eth_rxd <= 4'h5;
                @(negedge eth_rxc);
            end
            eth_rxd <= 4'hD;
            @(negedge eth_rxc);

            crc = 32'hFFFF_FFFF;
            for (i = 0; i < plen; i = i + 1) begin
                bval = seed + i[7:0];
                crc = crc_byte(crc, bval);
                eth_rxd <= bval[3:0];
                @(negedge eth_rxc);
                eth_rxd <= bval[7:4];
                @(negedge eth_rxc);
            end
            crc = ~crc;
            if (bad_crc)
                crc = crc ^ 32'h0000_0001;

            for (i = 0; i < 4; i = i + 1) begin
                bval = crc[i*8 +: 8];
                eth_rxd <= bval[3:0];
                @(negedge eth_rxc);
                eth_rxd <= bval[7:4];
                @(negedge eth_rxc);
            end
            eth_rxdv <= 1'b0;
            eth_rxd  <= 4'd0;
            repeat (12) @(negedge eth_rxc);
        end
    endtask

    // Capture transmitted TX wire bytes
    reg [7:0] tx_cap [0:2047];
    integer   tx_cap_len = 0;
    reg       tx_cap_active = 1'b0;
    reg       tx_cap_sfd = 1'b0;
    reg       tx_cap_hi = 1'b0;
    reg [3:0] tx_cap_lo = 4'd0;
    reg       tx_cap_done = 1'b0;

    always @(posedge eth_txc) begin
        if (eth_txen) begin
            if (!tx_cap_active) begin
                tx_cap_active <= 1'b1;
                tx_cap_sfd    <= 1'b0;
                tx_cap_len    <= 0;
                tx_cap_hi     <= 1'b0;
                tx_cap_done   <= 1'b0;
            end else if (!tx_cap_sfd) begin
                if (eth_txd == 4'hD)
                    tx_cap_sfd <= 1'b1;
            end else begin
                if (!tx_cap_hi) begin
                    tx_cap_lo <= eth_txd;
                    tx_cap_hi <= 1'b1;
                end else begin
                    tx_cap[tx_cap_len] <= {eth_txd, tx_cap_lo};
                    tx_cap_len <= tx_cap_len + 1;
                    tx_cap_hi  <= 1'b0;
                end
            end
        end else if (tx_cap_active) begin
            tx_cap_active <= 1'b0;
            tx_cap_done   <= 1'b1;
        end
    end

    // Watchdog timer (supports 10M slow test)
    initial begin
        #2000000;
        $display("FAIL: tb_eth_mac watchdog timeout");
        $fatal(1);
    end

    reg [31:0] rval;
    reg [31:0] crc_chk;
    integer    k;

    initial begin
        repeat (5) @(posedge clk);
        rst_n = 1'b1;
        repeat (5) @(posedge clk);

        // 1. MDIO Read REG 2 (expect 0x0022)
        ahb_write(32'h1000_5014, (5'd1 << 5) | 5'd2 | (1 << 10));
        rval = 32'h4;
        while (rval & 32'h4) ahb_read(32'h1000_5004, rval);
        ahb_read(32'h1000_5018, rval);
        if (rval[15:0] !== 16'h0022) begin
            $display("FAIL: MDIO read reg2 got 0x%04x", rval[15:0]);
            $fatal(1);
        end

        // MDIO Write REG 4 = 0xA55A then read back
        ahb_write(32'h1000_5014, (32'hA55A << 16) | (5'd1 << 5) | 5'd4);
        rval = 32'h4;
        while (rval & 32'h4) ahb_read(32'h1000_5004, rval);
        ahb_write(32'h1000_5014, (5'd1 << 5) | 5'd4 | (1 << 10));
        rval = 32'h4;
        while (rval & 32'h4) ahb_read(32'h1000_5004, rval);
        ahb_read(32'h1000_5018, rval);
        if (rval[15:0] !== 16'hA55A) begin
            $display("FAIL: MDIO write/read reg4 got 0x%04x", rval[15:0]);
            $fatal(1);
        end

        // Enable RX + TX + IRQ
        ahb_write(32'h1000_5000, 32'h0000_0007);

        // 2. TX 14-byte short frame -> auto-pad to 60B + 4B FCS = 64B on wire
        ahb_write(32'h1000_5800, 32'h44332211);
        ahb_write(32'h1000_5804, 32'h88776655);
        ahb_write(32'h1000_5808, 32'hCCBBAA99);
        ahb_write(32'h1000_580C, 32'h0000EEDD);
        ahb_write(32'h1000_5010, 32'd14);

        while (!tx_cap_done) @(posedge clk);
        if (tx_cap_len !== 64) begin
            $display("FAIL: TX wire len=%0d expected 64", tx_cap_len);
            $fatal(1);
        end
        crc_chk = 32'hFFFF_FFFF;
        for (k = 0; k < 64; k = k + 1)
            crc_chk = crc_byte(crc_chk, tx_cap[k]);
        if (crc_chk !== 32'hDEBB20E3) begin
            $display("FAIL: TX wire CRC residue=0x%08x", crc_chk);
            $fatal(1);
        end

        // 3. RX Bad CRC frame -> dropped
        send_rx_frame(60, 8'h10, 1'b1);
        repeat (6) @(posedge clk);
        ahb_read(32'h1000_501C, rval);
        if (rval !== 32'd1) begin
            $display("FAIL: expected 1 rx_drop, got %0d", rval);
            $fatal(1);
        end
        ahb_read(32'h1000_5004, rval);
        if (rval[0] !== 1'b0) begin
            $display("FAIL: rx_avail should be 0 after bad CRC");
            $fatal(1);
        end

        // 4. RX 4 valid frames + 5th overflow frame
        send_rx_frame(60, 8'h20, 1'b0);
        send_rx_frame(64, 8'h30, 1'b0);
        send_rx_frame(68, 8'h40, 1'b0);
        send_rx_frame(72, 8'h50, 1'b0);
        send_rx_frame(60, 8'h60, 1'b0);
        repeat (8) @(posedge clk);

        ahb_read(32'h1000_501C, rval);
        if (rval !== 32'd2) begin
            $display("FAIL: overflow drop count=%0d expected 2", rval);
            $fatal(1);
        end

        ahb_read(32'h1000_5008, rval);
        if (rval[10:0] !== 11'd60) begin
            $display("FAIL: rx0 len=%0d", rval[10:0]);
            $fatal(1);
        end
        ahb_read(32'h1000_5800, rval);
        if (rval !== 32'h23222120) begin
            $display("FAIL: rx0 word0=0x%08x", rval);
            $fatal(1);
        end
        ahb_write(32'h1000_500C, 32'd1); // pop 0
        ahb_write(32'h1000_500C, 32'd1); // pop 1
        ahb_write(32'h1000_500C, 32'd1); // pop 2
        ahb_read(32'h1000_5008, rval);
        if (rval[10:0] !== 11'd72) begin
            $display("FAIL: rx3 len=%0d expected 72", rval[10:0]);
            $fatal(1);
        end
        ahb_write(32'h1000_500C, 32'd1); // pop 3

        // 5. Switch to 10 Mbps MII clocks (2.5 MHz) & verify TX + RX
        mii_slow = 1'b1;
        repeat (2) @(posedge eth_rxc);
        tx_cap_done = 1'b0;
        ahb_write(32'h1000_5800, 32'hCAFEBABE);
        ahb_write(32'h1000_5010, 32'd60);
        while (!tx_cap_done) @(posedge clk);
        if (tx_cap_len !== 64) begin
            $display("FAIL: 10M TX wire len=%0d", tx_cap_len);
            $fatal(1);
        end
        send_rx_frame(64, 8'hA0, 1'b0);
        rval = 32'd0;
        while ((rval & 32'h1) == 0) ahb_read(32'h1000_5004, rval);
        ahb_read(32'h1000_5800, rval);
        if (rval !== 32'hA3A2A1A0) begin
            $display("FAIL: 10M RX word0=0x%08x", rval);
            $fatal(1);
        end

        $display("PASS: tb_eth_mac verified MDIO, TX auto-pad/CRC32, 4x RX ring, bad-CRC/overflow drops, and 100M/10M MII.");
        $finish;
    end

endmodule
