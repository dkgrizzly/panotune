// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune GPIO + Debug UART AHB-Lite Peripheral (0x1000_1000)

`timescale 1ns / 1ps

module gpio_ctrl #(
    parameter integer CLK_MHZ        = 25,
    parameter integer BTN_ACTIVE_LOW = 0,
    parameter integer LED_ACTIVE_LOW = 1
) (
    input  wire        clk,
    input  wire        rst_n,

    // AHB-Lite Slave
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    // External Pads & Interrupts
    input  wire        button,
    output wire        led_red,
    output wire        led_green,
    output wire        led_blue,
    output wire        usb_rst_n,
    output wire        uhub_rst_n,
    output wire        eth_rst_n,
    output wire        gpio_btn_irq,

    output wire        uart_txd,
    input  wire        uart_rxd
);

    localparam [15:0] DEFAULT_BAUD_DIV = (CLK_MHZ >= 50) ? 16'd433 : 16'd216;

    reg [6:0]  gpio_out = 7'b000_0000;
    reg        gpio_irq_en = 1'b0;
    reg        gpio_irq_stat = 1'b0;
    reg [15:0] baud_div = DEFAULT_BAUD_DIV;
    reg [24:0] led_pwm = 25'd0;    // [24]=en, [23:16]=B, [15:8]=G, [7:0]=R
    reg [12:0] pwm_cnt = 13'd0;    // ~6.1 kHz RGB PWM @ 25 MHz & 50 MHz

    // Button synchronizer + edge detect
    reg [2:0] btn_sync = 3'b000;
    wire btn_synced = btn_sync[1];
    wire btn_rising = btn_sync[1] && !btn_sync[2];

    // AHB-Lite address phase latch
    reg        dph_active = 1'b0;
    reg        dph_write  = 1'b0;
    reg [7:0]  dph_addr   = 8'd0;

    // UART interface
    wire       tx_full, tx_empty, rx_empty, rx_full;
    wire [7:0] rx_data;
    wire       uart_tx_push = dph_active && dph_write && (dph_addr[4:2] == 3'd4);
    wire       uart_rx_pop  = dph_active && !dph_write && (dph_addr[4:2] == 3'd4);

    uart_dbg u_uart (
        .clk      (clk),
        .rst_n    (rst_n),
        .baud_div (baud_div),
        .tx_push  (uart_tx_push),
        .tx_data  (hwdata[7:0]),
        .tx_full  (tx_full),
        .tx_empty (tx_empty),
        .rx_pop   (uart_rx_pop),
        .rx_data  (rx_data),
        .rx_empty (rx_empty),
        .rx_full  (rx_full),
        .uart_txd (uart_txd),
        .uart_rxd (uart_rxd)
    );

    always @(*) begin
        case (dph_addr[4:2])
            3'd0: hrdata = {25'd0, gpio_out};
            3'd1: hrdata = {31'd0, btn_synced};
            3'd2: hrdata = {31'd0, gpio_irq_en};
            3'd3: hrdata = {31'd0, gpio_irq_stat};
            3'd4: hrdata = {23'd0, !rx_empty, rx_data};
            3'd5: hrdata = {28'd0, rx_full, rx_empty, tx_empty, tx_full};
            3'd6: hrdata = {16'd0, baud_div};
            3'd7: hrdata = {7'd0, led_pwm};
        endcase
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            btn_sync      <= 3'b000;
            gpio_out      <= 7'b000_0000;
            gpio_irq_en   <= 1'b0;
            gpio_irq_stat <= 1'b0;
            baud_div      <= DEFAULT_BAUD_DIV;
            led_pwm       <= 25'd0;
            pwm_cnt       <= 13'd0;
            dph_active    <= 1'b0;
            dph_write     <= 1'b0;
            dph_addr      <= 8'd0;
        end else begin
            btn_sync <= {btn_sync[1:0], (BTN_ACTIVE_LOW != 0) ? ~button : button};
            pwm_cnt  <= pwm_cnt + 13'd1;

            if (btn_rising)
                gpio_irq_stat <= 1'b1;

            if (dph_active && dph_write) begin
                case (dph_addr[4:2])
                    3'd0: gpio_out      <= hwdata[6:0];
                    3'd2: gpio_irq_en   <= hwdata[0];
                    3'd3: gpio_irq_stat <= gpio_irq_stat & ~hwdata[0];
                    3'd6: baud_div      <= hwdata[15:0];
                    3'd7: led_pwm       <= hwdata[24:0];
                    default: ;
                endcase
            end

            if (hready_in) begin
                dph_active <= hsel && htrans[1];
                dph_write  <= hwrite;
                if (hsel && htrans[1])
                    dph_addr <= haddr[7:0];
            end
        end
    end

    wire [7:0] pwm_cmp = (CLK_MHZ >= 50) ? pwm_cnt[12:5] : pwm_cnt[11:4];
    wire pwm_r_on = (led_pwm[7:0]   == 8'hFF) ? 1'b1 : (pwm_cmp < led_pwm[7:0]);
    wire pwm_g_on = (led_pwm[15:8]  == 8'hFF) ? 1'b1 : (pwm_cmp < led_pwm[15:8]);
    wire pwm_b_on = (led_pwm[23:16] == 8'hFF) ? 1'b1 : (pwm_cmp < led_pwm[23:16]);

    wire raw_r = led_pwm[24] ? pwm_r_on : gpio_out[0];
    wire raw_g = led_pwm[24] ? pwm_g_on : gpio_out[1];
    wire raw_b = led_pwm[24] ? pwm_b_on : gpio_out[2];

    // Active-LOW physical LEDs on G1, active-HIGH on G2
    assign led_red   = (LED_ACTIVE_LOW != 0) ? ~raw_r : raw_r;
    assign led_green = (LED_ACTIVE_LOW != 0) ? ~raw_g : raw_g;
    assign led_blue  = (LED_ACTIVE_LOW != 0) ? ~raw_b : raw_b;

    assign usb_rst_n  = gpio_out[4];
    assign uhub_rst_n = gpio_out[5];
    assign eth_rst_n  = gpio_out[6];

    assign gpio_btn_irq = gpio_irq_en && gpio_irq_stat;
    assign hreadyout    = 1'b1;
    assign hresp        = 1'b0;

endmodule
