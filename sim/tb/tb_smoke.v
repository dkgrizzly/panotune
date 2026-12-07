// SPDX-License-Identifier: GPL-3.0-or-later
// Self-checking testbench for PanoTune Milestone 0 smoke_top.

`timescale 1ns / 1ps

module tb_smoke;

    reg  osc_clk = 1'b0;
    reg  button  = 1'b0;
    wire led_green;
    wire led_blue;
    wire led_red;

    // 100 MHz oscillator (10 ns period)
    always #5 osc_clk = ~osc_clk;

    smoke_top #(
        .BLINK_BIT(5)
    ) dut (
        .osc_clk   (osc_clk),
        .button    (button),
        .led_green (led_green),
        .led_blue  (led_blue),
        .led_red   (led_red)
    );

    integer i;
    integer saw_green_on  = 0;
    integer saw_green_off = 0;

    initial begin
        // Wait for DCM lock + POR + BRAM/MULT self-test + blink cycles
        for (i = 0; i < 600; i = i + 1) begin
            @(posedge osc_clk);
            if (i > 300) begin
                if (led_red !== 1'b1) begin
                    $display("FAIL: led_red asserted active (0) at cycle %0d", i);
                    $fatal(1);
                end
                if (led_green === 1'b0) saw_green_on  = saw_green_on + 1;
                if (led_green === 1'b1) saw_green_off = saw_green_off + 1;
            end
        end

        if (saw_green_on == 0 || saw_green_off == 0) begin
            $display("FAIL: led_green did not blink (on=%0d off=%0d)", saw_green_on, saw_green_off);
            $fatal(1);
        end

        // Check button -> blue LED (active-low)
        if (led_blue !== 1'b1) begin
            $display("FAIL: led_blue should be off when button=0");
            $fatal(1);
        end

        button = 1'b1;
        repeat (10) @(posedge osc_clk);
        if (led_blue !== 1'b0) begin
            $display("FAIL: led_blue should be on (0) when button=1");
            $fatal(1);
        end

        button = 1'b0;
        repeat (10) @(posedge osc_clk);
        if (led_blue !== 1'b1) begin
            $display("FAIL: led_blue should turn off when button=0");
            $fatal(1);
        end

        $display("PASS: tb_smoke verified DCM/BRAM/MULT self-test, green blink, and button->blue LED.");
        $finish;
    end

endmodule
