// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Debug UART (8N1 TX/RX with 16-entry FIFOs and programmable baud divider)

`timescale 1ns / 1ps

module uart_dbg #(
    parameter [15:0] DEFAULT_BAUD_DIV = 16'd216 // 25 MHz / 115200 - 1
) (
    input  wire        clk,
    input  wire        rst_n,

    input  wire [15:0] baud_div,
    input  wire        tx_push,
    input  wire [7:0]  tx_data,
    output wire        tx_full,
    output wire        tx_empty,

    input  wire        rx_pop,
    output wire [7:0]  rx_data,
    output wire        rx_empty,
    output wire        rx_full,

    output reg         uart_txd,
    input  wire        uart_rxd
);

    // -------------------------------------------------------------------------
    // TX 16-entry FIFO & Serializer
    // -------------------------------------------------------------------------
    reg [7:0] tx_fifo [0:15];
    reg [3:0] tx_wptr = 4'd0;
    reg [3:0] tx_rptr = 4'd0;
    reg [4:0] tx_cnt  = 5'd0;

    assign tx_full  = (tx_cnt == 5'd16);
    assign tx_empty = (tx_cnt == 5'd0);

    reg        tx_busy = 1'b0;
    reg [3:0]  tx_bit_idx = 4'd0;
    reg [9:0]  tx_shift = 10'h3FF;
    reg [15:0] tx_baud_cnt = 16'd0;

    wire tx_fifo_pop = !tx_busy && !tx_empty;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            tx_wptr     <= 4'd0;
            tx_rptr     <= 4'd0;
            tx_cnt      <= 5'd0;
            tx_busy     <= 1'b0;
            tx_bit_idx  <= 4'd0;
            tx_shift    <= 10'h3FF;
            tx_baud_cnt <= 16'd0;
            uart_txd    <= 1'b1;
        end else begin
            if (tx_push && !tx_full) begin
                tx_fifo[tx_wptr] <= tx_data;
                tx_wptr <= tx_wptr + 4'd1;
            end
            if (tx_fifo_pop) begin
                tx_rptr <= tx_rptr + 4'd1;
            end
            tx_cnt <= tx_cnt + ((tx_push && !tx_full) ? 5'd1 : 5'd0)
                             - (tx_fifo_pop ? 5'd1 : 5'd0);

            if (!tx_busy) begin
                uart_txd <= 1'b1;
                if (!tx_empty) begin
                    tx_shift    <= {1'b1, tx_fifo[tx_rptr], 1'b0};
                    tx_bit_idx  <= 4'd0;
                    tx_baud_cnt <= baud_div;
                    tx_busy     <= 1'b1;
                    uart_txd    <= 1'b0; // start bit immediately
                end
            end else begin
                if (tx_baud_cnt == 16'd0) begin
                    tx_baud_cnt <= baud_div;
                    if (tx_bit_idx == 4'd9) begin
                        tx_busy  <= 1'b0;
                        uart_txd <= 1'b1;
                    end else begin
                        tx_bit_idx <= tx_bit_idx + 4'd1;
                        tx_shift   <= {1'b1, tx_shift[9:1]};
                        uart_txd   <= tx_shift[1];
                    end
                end else begin
                    tx_baud_cnt <= tx_baud_cnt - 16'd1;
                end
            end
        end
    end

    // -------------------------------------------------------------------------
    // RX Synchronizer, Deserializer & 16-entry FIFO
    // -------------------------------------------------------------------------
    reg [2:0] rxd_sync = 3'b111;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n)
            rxd_sync <= 3'b111;
        else
            rxd_sync <= {rxd_sync[1:0], uart_rxd};
    end
    wire rxd_s = rxd_sync[2];

    reg [7:0] rx_fifo [0:15];
    reg [3:0] rx_wptr = 4'd0;
    reg [3:0] rx_rptr = 4'd0;
    reg [4:0] rx_cnt  = 5'd0;

    assign rx_empty = (rx_cnt == 5'd0);
    assign rx_full  = (rx_cnt == 5'd16);
    assign rx_data  = rx_empty ? 8'd0 : rx_fifo[rx_rptr];

    reg        rx_busy = 1'b0;
    reg [3:0]  rx_bit_idx = 4'd0;
    reg [7:0]  rx_shift = 8'd0;
    reg [15:0] rx_baud_cnt = 16'd0;
    reg        rx_push = 1'b0;
    reg [7:0]  rx_push_byte = 8'd0;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            rx_wptr      <= 4'd0;
            rx_rptr      <= 4'd0;
            rx_cnt       <= 5'd0;
            rx_busy      <= 1'b0;
            rx_bit_idx   <= 4'd0;
            rx_shift     <= 8'd0;
            rx_baud_cnt  <= 16'd0;
            rx_push      <= 1'b0;
            rx_push_byte <= 8'd0;
        end else begin
            rx_push <= 1'b0;
            if (!rx_busy) begin
                if (!rxd_s) begin
                    rx_busy     <= 1'b1;
                    rx_bit_idx  <= 4'd0;
                    rx_baud_cnt <= {1'b0, baud_div[15:1]}; // sample mid-start bit
                end
            end else begin
                if (rx_baud_cnt == 16'd0) begin
                    rx_baud_cnt <= baud_div;
                    if (rx_bit_idx == 4'd0) begin
                        if (!rxd_s) begin
                            rx_bit_idx <= 4'd1;
                        end else begin
                            rx_busy <= 1'b0; // false start glitch
                        end
                    end else if (rx_bit_idx <= 4'd8) begin
                        rx_shift   <= {rxd_s, rx_shift[7:1]};
                        rx_bit_idx <= rx_bit_idx + 4'd1;
                    end else begin
                        // Stop bit
                        rx_busy <= 1'b0;
                        if (rxd_s && !rx_full) begin
                            rx_push      <= 1'b1;
                            rx_push_byte <= rx_shift;
                        end
                    end
                end else begin
                    rx_baud_cnt <= rx_baud_cnt - 16'd1;
                end
            end

            if (rx_push && !rx_full) begin
                rx_fifo[rx_wptr] <= rx_push_byte;
                rx_wptr <= rx_wptr + 4'd1;
            end
            if (rx_pop && !rx_empty) begin
                rx_rptr <= rx_rptr + 4'd1;
            end
            rx_cnt <= rx_cnt + ((rx_push && !rx_full) ? 5'd1 : 5'd0)
                             - ((rx_pop && !rx_empty) ? 5'd1 : 5'd0);
        end
    end

endmodule
