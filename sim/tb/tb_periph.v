// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Unit Testbench for timer_irq, gpio_ctrl+uart_dbg, and spi_master+m25p80.

`timescale 1ns / 1ps

module tb_periph;

    reg clk = 1'b0;
    always #20 clk = ~clk; // 25 MHz

    reg rst_n = 1'b0;

    // Shared test AHB-Lite bus
    reg         tim_hsel = 1'b0, gpio_hsel = 1'b0, spi_hsel = 1'b0;
    reg  [1:0]  htrans = 2'b00;
    reg         hwrite = 1'b0;
    reg  [31:0] haddr  = 32'd0;
    reg  [31:0] hwdata = 32'd0;
    wire [31:0] tim_hrdata, gpio_hrdata, spi_hrdata;
    wire        tim_hready, gpio_hready, spi_hready;
    wire        tim_hresp, gpio_hresp, spi_hresp;

    wire flush_i, flush_d, soft_reset_req;
    wire [15:0] irq_out;
    wire timer_irq_out;

    reg  button = 1'b0;
    wire led_red, led_green, led_blue, usb_rst_n, uhub_rst_n, eth_rst_n;
    wire gpio_btn_irq;
    wire uart_txd;

    wire spi_cs_n, spi_clk, spi_mosi, spi_miso;

    timer_irq #(.CLK_MHZ(8'd25)) u_tim (
        .clk(clk), .rst_n(rst_n),
        .hsel(tim_hsel), .htrans(htrans), .hwrite(hwrite), .haddr(haddr),
        .hwdata(hwdata), .hready_in(1'b1), .hrdata(tim_hrdata),
        .hreadyout(tim_hready), .hresp(tim_hresp),
        .dcm_locked(1'b1), .mem_init_done(1'b1),
        .flush_i(flush_i), .flush_d(flush_d), .soft_reset_req(soft_reset_req), .lpddr_rd_tap(),
        .irq_in({15'd0, gpio_btn_irq}), .irq_out(irq_out), .timer_irq_out(timer_irq_out)
    );

    gpio_ctrl u_gpio (
        .clk(clk), .rst_n(rst_n),
        .hsel(gpio_hsel), .htrans(htrans), .hwrite(hwrite), .haddr(haddr),
        .hwdata(hwdata), .hready_in(1'b1), .hrdata(gpio_hrdata),
        .hreadyout(gpio_hready), .hresp(gpio_hresp),
        .button(button), .led_red(led_red), .led_green(led_green), .led_blue(led_blue),
        .usb_rst_n(usb_rst_n), .uhub_rst_n(uhub_rst_n), .eth_rst_n(eth_rst_n),
        .gpio_btn_irq(gpio_btn_irq),
        .uart_txd(uart_txd), .uart_rxd(uart_txd) // loopback!
    );

    spi_master u_spi (
        .clk(clk), .rst_n(rst_n),
        .hsel(spi_hsel), .htrans(htrans), .hwrite(hwrite), .haddr(haddr),
        .hwdata(hwdata), .hready_in(1'b1), .hrdata(spi_hrdata),
        .hreadyout(spi_hready), .hresp(spi_hresp),
        .spi_cs_n(spi_cs_n), .spi_clk(spi_clk), .spi_mosi(spi_mosi), .spi_miso(spi_miso)
    );

    m25p80_model u_flash (
        .spi_cs_n(spi_cs_n), .spi_clk(spi_clk), .spi_mosi(spi_mosi), .spi_miso(spi_miso)
    );

    task reg_write(input integer sel, input [31:0] addr, input [31:0] data);
        begin
            @(posedge clk);
            tim_hsel  <= (sel == 0);
            gpio_hsel <= (sel == 1);
            spi_hsel  <= (sel == 2);
            htrans    <= 2'b10;
            hwrite    <= 1'b1;
            haddr     <= addr;
            @(posedge clk);
            tim_hsel  <= 1'b0;
            gpio_hsel <= 1'b0;
            spi_hsel  <= 1'b0;
            htrans    <= 2'b00;
            hwrite    <= 1'b0;
            hwdata    <= data;
            @(posedge clk);
        end
    endtask

    task reg_read(input integer sel, input [31:0] addr, output [31:0] data);
        begin
            @(posedge clk);
            tim_hsel  <= (sel == 0);
            gpio_hsel <= (sel == 1);
            spi_hsel  <= (sel == 2);
            htrans    <= 2'b10;
            hwrite    <= 1'b0;
            haddr     <= addr;
            @(posedge clk);
            tim_hsel  <= 1'b0;
            gpio_hsel <= 1'b0;
            spi_hsel  <= 1'b0;
            htrans    <= 2'b00;
            @(posedge clk);
            if (sel == 0)      data = tim_hrdata;
            else if (sel == 1) data = gpio_hrdata;
            else               data = spi_hrdata;
        end
    endtask

    task spi_xfer(input [7:0] tx, output [7:0] rx);
        reg [31:0] st;
        begin
            reg_write(2, 32'h08, {24'd0, tx});
            st = 32'd1;
            while (st[0]) reg_read(2, 32'h04, st);
            reg_read(2, 32'h08, st);
            rx = st[7:0];
        end
    endtask

    reg [31:0] v;
    reg [7:0]  b0, b1, b2;

    initial begin
        repeat (4) @(posedge clk);
        rst_n <= 1'b1;
        repeat (2) @(posedge clk);

        // 1. Timer ID & MTIMECMP IRQ
        reg_read(0, 32'h00, v);
        if (v !== 32'h5054_0001) begin $display("FAIL: SYS_ID=%08x", v); $fatal(1); end
        reg_read(0, 32'h2C, v);
        if (v !== 32'h0008_0000) begin $display("FAIL: GW_VERSION=%08x", v); $fatal(1); end
        reg_read(0, 32'h30, v);
        if (v !== 32'h0000_0000) begin $display("FAIL: GW_GIT_REV=%08x", v); $fatal(1); end
        reg_write(0, 32'h18, 32'd5);
        reg_write(0, 32'h1C, 32'd0);
        if (timer_irq_out !== 1'b0) begin $display("FAIL: early timer IRQ"); $fatal(1); end
        repeat (300) @(posedge clk); // > 5 us
        if (timer_irq_out !== 1'b1) begin $display("FAIL: timer IRQ did not assert"); $fatal(1); end

        // 2. GPIO LEDs (active-low), button IRQ, and UART loopback (fast baud div=4)
        reg_write(1, 32'h00, 32'h0000_0002); // green=1
        @(posedge clk);
        if (led_green !== 1'b0 || led_red !== 1'b1 || led_blue !== 1'b1) begin
            $display("FAIL: LED polarity mismatch r=%b g=%b b=%b", led_red, led_green, led_blue); $fatal(1);
        end
        reg_write(0, 32'h24, 32'h0001); // enable IRQ0
        reg_write(1, 32'h08, 32'h0001); // enable button IRQ
        button = 1'b1;
        repeat (5) @(posedge clk);
        if (irq_out[0] !== 1'b1) begin $display("FAIL: button IRQ did not propagate"); $fatal(1); end
        reg_write(1, 32'h0C, 32'h0001); // clear W1C
        @(posedge clk);
        if (irq_out[0] !== 1'b0) begin $display("FAIL: button IRQ did not clear"); $fatal(1); end

        reg_write(1, 32'h18, 32'd4); // fast baud_div=4 for UART loopback
        reg_write(1, 32'h10, 32'h0000_00A5);
        v = 32'h04; // rx_empty bit2
        while (v[2]) reg_read(1, 32'h14, v);
        reg_read(1, 32'h10, v);
        if (v !== 32'h0000_01A5) begin $display("FAIL: UART loopback got %08x", v); $fatal(1); end

        // 2b. RGB LED Hardware PWM (REG_GPIO_LED_PWM @ 0x1C)
        reg_write(1, 32'h1C, 32'h0180_00FF); // en=1, B=128, G=0, R=255
        reg_read(1, 32'h1C, v);
        if (v !== 32'h0180_00FF) begin $display("FAIL: LED_PWM readback %08x", v); $fatal(1); end
        begin : pwm_blk
            integer k, b_on;
            b_on = 0;
            for (k = 0; k < 4096; k = k + 1) begin
                @(posedge clk);
                if (led_red !== 1'b0) begin $display("FAIL: PWM R=255 not solid on"); $fatal(1); end
                if (led_green !== 1'b1) begin $display("FAIL: PWM G=0 not solid off"); $fatal(1); end
                if (led_blue === 1'b0) b_on = b_on + 1;
            end
            if (b_on !== 2048) begin $display("FAIL: PWM B=128 duty %0d != 2048", b_on); $fatal(1); end
        end
        reg_write(1, 32'h1C, 32'h0000_0000); // disable PWM -> restores gpio_out mode
        @(posedge clk);
        if (led_green !== 1'b0) begin $display("FAIL: PWM disable did not restore gpio_out"); $fatal(1); end

        // 3. SPI Master -> M25P80 RDID (0x9F -> 20 20 14)
        reg_write(2, 32'h00, 32'h0000_0101); // clk_div=1, cs_assert=1
        spi_xfer(8'h9F, b0);
        spi_xfer(8'hFF, b0);
        spi_xfer(8'hFF, b1);
        spi_xfer(8'hFF, b2);
        reg_write(2, 32'h00, 32'h0000_0100); // deassert CS
        if ({b0, b1, b2} !== 24'h202014) begin
            $display("FAIL: M25P80 RDID=%02x %02x %02x", b0, b1, b2); $fatal(1);
        end

        // 4. SPI Master -> M25P80 0x03 READ at 0x0C0000
        u_flash.mem[20'hC0000] = 8'h50;
        u_flash.mem[20'hC0001] = 8'h54;
        u_flash.mem[20'hC0002] = 8'h46;
        u_flash.mem[20'hC0003] = 8'h57;
        reg_write(2, 32'h00, 32'h0000_0101); // clk_div=1, cs_assert=1
        spi_xfer(8'h03, b0);
        spi_xfer(8'h0C, b0);
        spi_xfer(8'h00, b0);
        spi_xfer(8'h00, b0);
        spi_xfer(8'hFF, b0);
        spi_xfer(8'hFF, b1);
        spi_xfer(8'hFF, b2);
        reg_write(2, 32'h00, 32'h0000_0100);
        if ({b0, b1, b2} !== 24'h505446) begin
            $display("FAIL: M25P80 READ=%02x %02x %02x", b0, b1, b2); $fatal(1);
        end

        $display("PASS: tb_periph verified timer_irq, gpio_ctrl, uart_dbg loopback, and spi_master RDID.");
        $finish;
    end

endmodule
