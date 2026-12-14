// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune G2 ULPI USB Host Testbench (USB3300 Reg R/W, SOF, SETUP/IN/OUT, CRC16, LS PRE)

`timescale 1ns / 1ps

module tb_ulpi_usb;

    reg clk_50   = 1'b0;
    reg ulpi_clk = 1'b0;
    reg rst_n    = 1'b0;

    always #10.0  clk_50   = ~clk_50;
    always #8.333 ulpi_clk = ~ulpi_clk;

    reg        hsel = 1'b0;
    reg [1:0]  htrans = 2'b00;
    reg        hwrite = 1'b0;
    reg [31:0] haddr = 32'd0;
    reg [31:0] hwdata = 32'd0;
    wire [31:0] hrdata;
    wire       hreadyout, hresp, usb_irq;

    reg        phy_dir = 1'b0;
    reg        phy_nxt = 1'b0;
    reg  [7:0] phy_do  = 8'h00;
    wire       ulpi_stp, usb_rst_n;
    wire [7:0] ulpi_data;

    assign ulpi_data = phy_dir ? phy_do : 8'hzz;

    ulpi_usb_host dut (
        .clk       (clk_50),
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
        .usb_irq   (usb_irq),
        .ulpi_clk  (ulpi_clk),
        .ulpi_dir  (phy_dir),
        .ulpi_nxt  (phy_nxt),
        .ulpi_stp  (ulpi_stp),
        .ulpi_data (ulpi_data),
        .usb_rst_n (usb_rst_n)
    );

    // Minimal Behavioral USB3300 ULPI PHY + USB Device Responder
    reg [7:0] phy_regs [0:63];
    reg [7:0] last_tx_bytes [0:79];
    reg [7:0] rx_queue [0:79];
    integer   tx_n = 0;
    integer   rx_n = 0;
    integer   rx_i = 0;
    integer   pre_seen = 0;

    localparam [3:0]
        P_IDLE   = 4'd0,
        P_REGW0  = 4'd1,
        P_REGW1  = 4'd2,
        P_REGR1  = 4'd3,
        P_REGR2  = 4'd4,
        P_REGR3  = 4'd5,
        P_TX0    = 4'd6,
        P_TX     = 4'd7,
        P_RX_TA  = 4'd8,
        P_RX     = 4'd9;

    reg [3:0] pst = P_IDLE;
    reg [5:0] reg_a = 6'd0;
    reg [3:0] tx_pid = 4'd0;
    reg [3:0] last_tok_pid = 4'd0;
    reg       sched_rx = 1'b0;
    reg [4:0] rx_delay = 5'd0;

    function [15:0] crc16_calc;
        input integer len;
        integer ii, bb;
        reg [15:0] c;
        reg fb;
        begin
            c = 16'hFFFF;
            for (ii = 1; ii < len; ii = ii + 1) begin
                for (bb = 0; bb < 8; bb = bb + 1) begin
                    fb = rx_queue[ii][bb] ^ c[0];
                    c  = {1'b0, c[15:1]} ^ (fb ? 16'hA001 : 16'h0000);
                end
            end
            crc16_calc = ~c;
        end
    endfunction

    reg [15:0] tmp_fcs;
    integer k;

    initial begin
        for (k = 0; k < 64; k = k + 1) phy_regs[k] = 8'h00;
        phy_regs[4] = 8'h41; // FunctionControl reset default
    end

    always @(posedge ulpi_clk) begin
        if (!usb_rst_n) begin
            pst <= P_IDLE;
            phy_dir <= 1'b0;
            phy_nxt <= 1'b0;
            sched_rx <= 1'b0;
        end else begin
            case (pst)
                P_IDLE: begin
                    phy_dir <= 1'b0;
                    phy_nxt <= 1'b0;
                    if (sched_rx) begin
                        if (rx_delay == 0) begin
                            sched_rx <= 1'b0;
                            phy_dir  <= 1'b1;
                            phy_nxt  <= 1'b0;
                            phy_do   <= 8'h00; // 0->1 turnaround cycle
                            rx_i     <= 0;
                            pst      <= P_RX_TA;
                        end else begin
                            rx_delay <= rx_delay - 1;
                        end
                    end else if (!phy_dir && ulpi_data[7:6] == 2'b10) begin
                        reg_a   <= ulpi_data[5:0];
                        phy_nxt <= 1'b1;
                        pst     <= P_REGW0;
                    end else if (!phy_dir && ulpi_data[7:6] == 2'b11) begin
                        reg_a   <= ulpi_data[5:0];
                        phy_nxt <= 1'b1;
                        pst     <= P_REGR1;
                    end else if (!phy_dir && ulpi_data[7:6] == 2'b01) begin
                        tx_pid  <= ulpi_data[3:0];
                        tx_n    <= 0;
                        phy_nxt <= 1'b1;
                        pst     <= P_TX0;
                    end
                end

                P_REGW0: begin
                    // Host sees phy_nxt=1 at this edge and launches wdata
                    phy_nxt <= 1'b1;
                    pst     <= P_REGW1;
                end

                P_REGW1: begin
                    if (ulpi_stp) begin
                        phy_nxt <= 1'b0;
                        pst     <= P_IDLE;
                    end else begin
                        phy_regs[reg_a] <= ulpi_data;
                        phy_nxt         <= 1'b1;
                    end
                end

                P_REGR1: begin
                    // 0->1 ULPI bus turnaround cycle (DIR=1, NXT=0)
                    phy_nxt <= 1'b0;
                    phy_dir <= 1'b1;
                    phy_do  <= 8'h00;
                    pst     <= P_REGR2;
                end

                P_REGR2: begin
                    phy_do  <= phy_regs[reg_a];
                    pst     <= P_REGR3;
                end

                P_REGR3: begin
                    phy_dir <= 1'b0;
                    pst     <= P_IDLE;
                end

                P_TX0: begin
                    // Host sees phy_nxt=1 at this edge and launches payload[0]
                    phy_nxt <= 1'b1;
                    pst     <= P_TX;
                end

                P_TX: begin
                    if (ulpi_stp) begin
                        phy_nxt <= 1'b0;
                        pst     <= P_IDLE;
                        if (tx_pid == 4'hC) begin
                            pre_seen <= pre_seen + 1;
                        end else if (tx_pid == 4'h9) begin // IN -> reply DATA1 "PANO" (4 bytes)
                            rx_queue[0] <= 8'h4B; // DATA1
                            rx_queue[1] <= "P";
                            rx_queue[2] <= "A";
                            rx_queue[3] <= "N";
                            rx_queue[4] <= "O";
                            rx_n        <= 7;
                            sched_rx    <= 1'b1;
                            rx_delay    <= 5'd6;
                        end else if (tx_pid == 4'h1 || tx_pid == 4'hD) begin
                            last_tok_pid <= tx_pid;
                        end else if (tx_pid == 4'h3 || tx_pid == 4'hB) begin
                            // SETUP/OUT DATA -> reply ACK
                            rx_queue[0] <= 8'hD2; // ACK
                            rx_n        <= 1;
                            sched_rx    <= 1'b1;
                            rx_delay    <= 5'd6;
                        end
                    end else begin
                        last_tx_bytes[tx_n] <= ulpi_data;
                        tx_n                <= tx_n + 1;
                        phy_nxt             <= 1'b1;
                    end
                end

                P_RX_TA: begin
                    phy_nxt <= 1'b0;
                    phy_do  <= 8'h19; // RXCMD: VBUS valid + LineState=01 (FS-J) + RxEvent=01
                    pst     <= P_RX;
                end

                P_RX: begin
                    if (rx_i < rx_n) begin
                        if (rx_i == 1 && rx_n == 7) begin
                            tmp_fcs = crc16_calc(5);
                            rx_queue[5] = tmp_fcs[7:0];
                            rx_queue[6] = tmp_fcs[15:8];
                        end
                        phy_nxt <= 1'b1;
                        phy_do  <= rx_queue[rx_i];
                        rx_i    <= rx_i + 1;
                    end else begin
                        phy_nxt <= 1'b0;
                        phy_dir <= 1'b0;
                        pst     <= P_IDLE;
                    end
                end

                default: pst <= P_IDLE;
            endcase
        end
    end

    task ahb_write;
        input [31:0] addr, data;
        begin
            @(posedge clk_50);
            hsel <= 1'b1; htrans <= 2'b10; hwrite <= 1'b1; haddr <= addr;
            @(posedge clk_50);
            hsel <= 1'b0; htrans <= 2'b00; hwdata <= data;
            @(posedge clk_50);
        end
    endtask

    task ahb_read;
        input  [31:0] addr;
        output [31:0] data;
        begin
            @(posedge clk_50);
            hsel <= 1'b1; htrans <= 2'b10; hwrite <= 1'b0; haddr <= addr;
            @(posedge clk_50);
            hsel <= 1'b0; htrans <= 2'b00;
            #1;
            data = hrdata;
            @(posedge clk_50);
        end
    endtask

    task wait_idle;
        output [31:0] st;
        begin
            st = 32'd1;
            while (st[0]) ahb_read(32'h2000_0008, st);
        end
    endtask

    reg [31:0] v, rx0;

    initial begin
        #100;
        rst_n = 1'b1;
        #200;

        ahb_read(32'h2000_0000, v);
        if (v !== 32'h554C_5049) begin
            $display("FAIL: bad ULPI ID %08x", v);
            $fatal(1);
        end

        // Release USB3300 reset + enable SOF
        ahb_write(32'h2000_0004, 32'h0000_0005);
        #500;

        // Read USB3300 FunctionControl (reg 0x04)
        ahb_write(32'h2000_000C, 32'h0000_4400);
        wait_idle(v);
        ahb_read(32'h2000_000C, v);
        if (v[7:0] !== 8'h41) begin
            $display("FAIL: ULPI reg read got %02x expect 41", v[7:0]);
            $fatal(1);
        end

        // Write USB3300 FunctionControl = 0x45 (Full Speed)
        ahb_write(32'h2000_000C, 32'h0000_0445);
        wait_idle(v);
        if (phy_regs[4] !== 8'h45) begin
            $display("FAIL: ULPI reg write got %02x", phy_regs[4]);
            $fatal(1);
        end

        // SETUP 8-byte GetDescriptor with LS PRE disabled -> expect ACK
        ahb_write(32'h2000_0040, 32'h0100_0680);
        ahb_write(32'h2000_0044, 32'h0008_0000);
        // tx_len=8, ep=0, addr=0, pid=D(SETUP), data1=0, has_data=1
        ahb_write(32'h2000_0010, (1<<23) | (4'hD<<18) | 32'd8);
        wait_idle(v);
        if (!v[4] || v[11:8] !== 4'h2) begin
            $display("FAIL: SETUP xfer st=%08x", v);
            $fatal(1);
        end

        // IN packet with LS PRE enabled -> expect DATA1 "PANO", CRC valid, and PRE seen
        ahb_write(32'h2000_0004, 32'h0000_000D); // phy_rst_n | sof_en | ls_pre
        ahb_write(32'h2000_0010, (1<<24) | (4'h9<<18) | (7'd1<<11) | (4'h1<<7)); // IN addr=1 ep=1 send_ack=1
        wait_idle(v);
        ahb_read(32'h2000_0080, rx0);
        if (!v[4] || v[18:12] !== 7'd4 || rx0 !== 32'h4F4E4150 || pre_seen < 1) begin
            $display("FAIL: IN DATA1 st=%08x rx0=%08x pre=%0d", v, rx0, pre_seen);
            $fatal(1);
        end

        $display("ALL G2 ULPI USB HOST CHECKS PASSED (st=%08x rx=%08x pre=%0d)", v, rx0, pre_seen);
        $finish;
    end

endmodule
