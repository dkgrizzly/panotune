// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Unit Testbench for ISP1760BE 16-bit Async Bridge & USB2513 Open-Drain I2C

`timescale 1ns / 1ps

module tb_isp1760_bridge;

    reg clk = 1'b0;
    always #20 clk = ~clk; // 25 MHz (40 ns period)

    reg         rst_n          = 1'b0;
    reg         usb_dcm_locked = 1'b0;
    reg         hsel           = 1'b0;
    reg  [1:0]  htrans         = 2'b00;
    reg         hwrite         = 1'b0;
    reg  [2:0]  hsize          = 3'b010;
    reg  [31:0] haddr          = 32'd0;
    reg  [31:0] hwdata         = 32'd0;
    wire [31:0] hrdata;
    wire        hreadyout;
    wire        hresp;
    wire        usb_irq_out;

    wire        usb_cs_n;
    wire        usb_rd_n;
    wire        usb_wr_n;
    reg         usb_irq        = 1'b1;
    wire [17:1] usb_a;
    wire [15:0] usb_d;
    reg         uhub_hs_ind    = 1'b0;
    wire        uhub_scl;
    wire        uhub_sda;

    pullup (uhub_scl);
    pullup (uhub_sda);

    isp1760_bridge u_dut (
        .clk            (clk),
        .rst_n          (rst_n),
        .usb_dcm_locked (usb_dcm_locked),
        .hsel           (hsel),
        .htrans         (htrans),
        .hwrite         (hwrite),
        .hsize          (hsize),
        .haddr          (haddr),
        .hwdata         (hwdata),
        .hready_in      (1'b1),
        .hrdata         (hrdata),
        .hreadyout      (hreadyout),
        .hresp          (hresp),
        .usb_irq_out    (usb_irq_out),
        .usb_cs_n       (usb_cs_n),
        .usb_rd_n       (usb_rd_n),
        .usb_wr_n       (usb_wr_n),
        .usb_irq        (usb_irq),
        .usb_a          (usb_a),
        .usb_d          (usb_d),
        .uhub_hs_ind    (uhub_hs_ind),
        .uhub_scl       (uhub_scl),
        .uhub_sda       (uhub_sda)
    );

    // -------------------------------------------------------------------------
    // Behavioral 16-bit Async ISP1760 Model with Timing Checks
    // -------------------------------------------------------------------------
    reg [15:0] isp_mem [0:4095]; // Covers byte offsets 0x0000..0x1FFF (word idx = usb_a)
    reg [15:0] isp_drv = 16'd0;
    reg        isp_oe  = 1'b0;
    assign usb_d = isp_oe ? isp_drv : 16'hZZZZ;

    integer    err_cnt     = 0;
    integer    mem_rd_cnt  = 0;
    integer    reg_rd_cnt  = 0;
    integer    wr_cnt      = 0;
    real       t_rd_fall   = 0.0;
    real       t_wr_fall   = 0.0;
    real       t_wr_rise   = 0.0;
    reg [17:1] latched_a   = 17'd0;
    reg [15:0] latched_d   = 16'd0;

    integer k;
    initial begin
        for (k = 0; k < 4096; k = k + 1)
            isp_mem[k] = 16'h0000;
        // CHIP_ID at byte 0x0304 -> word index 0x0182 (lo), 0x0183 (hi)
        isp_mem[12'h182] = 16'h1760;
        isp_mem[12'h183] = 16'h0001;
    end

    always @(negedge usb_rd_n) begin
        if (usb_cs_n !== 1'b0) begin
            $display("FAIL: usb_rd_n asserted while usb_cs_n=%b", usb_cs_n);
            err_cnt = err_cnt + 1;
        end
        t_rd_fall = $realtime;
        if (usb_a >= 17'h0200)
            #90; // Simulate 90 ns ISP1760 internal SRAM read prefetch latency
        else
            #25;
        if (!usb_rd_n && !usb_cs_n) begin
            isp_drv = isp_mem[usb_a[12:1]];
            isp_oe  = 1'b1;
        end
    end

    always @(posedge usb_rd_n) begin : chk_rd
        real pw;
        pw = $realtime - t_rd_fall;
        isp_oe = 1'b0;
        if (usb_a >= 17'h0200) begin
            mem_rd_cnt = mem_rd_cnt + 1;
            if (pw < 119.0) begin
                $display("FAIL: SRAM tRL=%0t ns < 120 ns at usb_a=0x%05x", pw, usb_a);
                err_cnt = err_cnt + 1;
            end
        end else begin
            reg_rd_cnt = reg_rd_cnt + 1;
            if (pw < 79.0) begin
                $display("FAIL: REG tRL=%0t ns < 80 ns at usb_a=0x%05x", pw, usb_a);
                err_cnt = err_cnt + 1;
            end
        end
    end

    always @(negedge usb_wr_n) begin
        if (usb_cs_n !== 1'b0) begin
            $display("FAIL: usb_wr_n asserted while usb_cs_n=%b", usb_cs_n);
            err_cnt = err_cnt + 1;
        end
        t_wr_fall = $realtime;
        latched_a = usb_a;
    end

    always @(posedge usb_wr_n) begin : chk_wr
        real pw;
        pw = $realtime - t_wr_fall;
        t_wr_rise = $realtime;
        wr_cnt = wr_cnt + 1;
        if (pw < 79.0) begin
            $display("FAIL: tWL=%0t ns < 80 ns at usb_a=0x%05x", pw, usb_a);
            err_cnt = err_cnt + 1;
        end
        latched_d = usb_d;
        isp_mem[usb_a[12:1]] = usb_d;
    end

    always @(posedge usb_cs_n) begin : chk_hold
        real dh;
        if (t_wr_rise > 0.0 && $realtime > t_wr_rise) begin
            dh = $realtime - t_wr_rise;
            if (wr_cnt > 0 && (t_wr_rise >= t_wr_fall) && (t_wr_rise > t_rd_fall) && dh < 39.0) begin
                $display("FAIL: write CS hold=%0t ns < 40 ns", dh);
                err_cnt = err_cnt + 1;
            end
        end
    end

    // -------------------------------------------------------------------------
    // AHB-Lite Bus Master Tasks
    // -------------------------------------------------------------------------
    task ahb_write;
        input [31:0] addr;
        input [2:0]  sz;
        input [31:0] data;
        begin
            @(posedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b1;
            hsize  <= sz;
            haddr  <= addr;
            @(posedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            hwdata <= data;
            #1;
            while (!hreadyout) begin
                @(posedge clk);
                #1;
            end
            @(posedge clk);
        end
    endtask

    task ahb_read;
        input  [31:0] addr;
        input  [2:0]  sz;
        output [31:0] data;
        begin
            @(posedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b0;
            hsize  <= sz;
            haddr  <= addr;
            @(posedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            #1;
            while (!hreadyout) begin
                @(posedge clk);
                #1;
            end
            data = hrdata;
            @(posedge clk);
        end
    endtask

    reg [31:0] rval;

    initial begin
        #100;
        rst_n          = 1'b1;
        usb_dcm_locked = 1'b1;
        uhub_hs_ind    = 1'b1;
        #80;

        // 1. Verify USB_BRIDGE_STATUS & defaults
        ahb_read(32'h2004_0004, 3'b010, rval);
        if (rval !== 32'h0000_001F) begin
            $display("FAIL: initial USB_BRIDGE_STATUS=0x%08x exp 0x0000001F", rval);
            err_cnt = err_cnt + 1;
        end

        // 2. Verify 32-bit CHIP_ID read at 0x2000_0304
        ahb_read(32'h2000_0304, 3'b010, rval);
        if (rval !== 32'h0001_1760) begin
            $display("FAIL: CHIP_ID=0x%08x exp 0x00011760", rval);
            err_cnt = err_cnt + 1;
        end

        // 3. Verify 32-bit SCRATCH write & read at 0x2000_0308
        ahb_write(32'h2000_0308, 3'b010, 32'hA55A_C33C);
        ahb_read (32'h2000_0308, 3'b010, rval);
        if (rval !== 32'hA55A_C33C) begin
            $display("FAIL: SCRATCH 32-bit=0x%08x exp 0xA55AC33C", rval);
            err_cnt = err_cnt + 1;
        end

        // 4. Verify 16-bit halfword writes & reads (low & high halfwords)
        ahb_write(32'h2000_0308, 3'b001, 32'h0000_1122);
        ahb_write(32'h2000_030A, 3'b001, 32'h3344_0000);
        ahb_read (32'h2000_0308, 3'b001, rval);
        if (rval[15:0] !== 16'h1122) begin
            $display("FAIL: halfword lo=0x%04x exp 0x1122", rval[15:0]);
            err_cnt = err_cnt + 1;
        end
        ahb_read (32'h2000_030A, 3'b001, rval);
        if (rval[31:16] !== 16'h3344) begin
            $display("FAIL: halfword hi=0x%04x exp 0x3344", rval[31:16]);
            err_cnt = err_cnt + 1;
        end

        // 5. Verify 32-bit internal SRAM write & read at 0x2000_1000 (>= 0x0400 -> 120 ns read)
        ahb_write(32'h2000_1000, 3'b010, 32'h1234_5678);
        ahb_read (32'h2000_1000, 3'b010, rval);
        if (rval !== 32'h1234_5678) begin
            $display("FAIL: SRAM 0x1000=0x%08x exp 0x12345678", rval);
            err_cnt = err_cnt + 1;
        end
        if (mem_rd_cnt != 2 || reg_rd_cnt != 6) begin
            $display("FAIL: unexpected strobe counts mem_rd=%0d reg_rd=%0d", mem_rd_cnt, reg_rd_cnt);
            err_cnt = err_cnt + 1;
        end

        // 6. Verify IRQ enable + active-low/active-high polarity
        ahb_write(32'h2004_0000, 3'b010, 32'h0000_229A); // irq_en=1, irq_active_high=0
        usb_irq = 1'b0;
        #120;
        if (usb_irq_out !== 1'b1) begin
            $display("FAIL: usb_irq_out did not assert on active-low usb_irq");
            err_cnt = err_cnt + 1;
        end
        ahb_write(32'h2004_0000, 3'b010, 32'h0000_329A); // irq_active_high=1
        #40;
        if (usb_irq_out !== 1'b0) begin
            $display("FAIL: usb_irq_out did not clear on active-high polarity");
            err_cnt = err_cnt + 1;
        end

        // 7. Verify open-drain UHUB_I2C_OUT toggling
        ahb_write(32'h2004_0008, 3'b010, 32'h0000_0002); // scl=0 (drive low), sda=1 (Hi-Z)
        #100;
        if (uhub_scl !== 1'b0 || uhub_sda !== 1'b1) begin
            $display("FAIL: open-drain I2C scl=%b sda=%b exp 0/1", uhub_scl, uhub_sda);
            err_cnt = err_cnt + 1;
        end
        ahb_read(32'h2004_0004, 3'b010, rval);
        if (rval[4:3] !== 2'b10) begin
            $display("FAIL: USB_BRIDGE_STATUS sda/scl=%b exp 10", rval[4:3]);
            err_cnt = err_cnt + 1;
        end

        if (err_cnt == 0) begin
            $display("PASS: tb_isp1760_bridge verified 16/32-bit AHB-to-ISP1760 timing, SRAM reads, IRQ, and USB2513 open-drain I2C.");
        end else begin
            $display("FAIL: tb_isp1760_bridge failed with %0d error(s).", err_cnt);
            $fatal(1);
        end
        $finish;
    end

endmodule
