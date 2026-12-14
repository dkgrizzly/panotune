// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune System Control, Cache Flush, 1 us Monotonic Timer & IRQ Controller (0x1000_0000)

`timescale 1ns / 1ps

`ifndef GW_VER_MAJOR
`define GW_VER_MAJOR 8'd0
`endif
`ifndef GW_VER_MINOR
`define GW_VER_MINOR 8'd8
`endif
`ifndef GW_VER_PATCH
`define GW_VER_PATCH 8'd0
`endif
`ifndef GW_VER_FLAGS
`define GW_VER_FLAGS 8'd0
`endif
`ifndef GW_GIT_REV
`define GW_GIT_REV 32'h0000_0000
`endif

module timer_irq #(
    parameter [31:0] SYS_ID_VAL = 32'h5054_0001,
    parameter [7:0]  CLK_MHZ    = 8'd25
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

    // System status & controls
    input  wire        dcm_locked,
    input  wire        mem_init_done,
    output reg         flush_i,
    output reg         flush_d,
    output reg         soft_reset_req,
    output reg  [2:0]  lpddr_rd_tap,

    // Interrupt interface
    input  wire [15:0] irq_in,
    output wire [15:0] irq_out,
    output wire        timer_irq_out
);

    localparam [31:0] GW_VER_VAL = {`GW_VER_MAJOR, `GW_VER_MINOR, `GW_VER_PATCH, `GW_VER_FLAGS};
    localparam [31:0] GW_GIT_VAL = `GW_GIT_REV;

    reg [7:0]  us_prescale = 8'd0;
    reg [63:0] time_us     = 64'd0;
    reg [31:0] time_hi_snap = 32'd0;
    reg [63:0] mtimecmp    = 64'hFFFF_FFFF_FFFF_FFFF;
    reg [15:0] irq_enable  = 16'd0;

    reg        dph_active = 1'b0;
    reg        dph_write  = 1'b0;
    reg [7:0]  dph_addr   = 8'd0;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            us_prescale    <= 8'd0;
            time_us        <= 64'd0;
            time_hi_snap   <= 32'd0;
            mtimecmp       <= 64'hFFFF_FFFF_FFFF_FFFF;
            irq_enable     <= 16'd0;
            flush_i        <= 1'b0;
            flush_d        <= 1'b0;
            soft_reset_req <= 1'b0;
            lpddr_rd_tap   <= 3'd4;
            dph_active     <= 1'b0;
            dph_write      <= 1'b0;
            dph_addr       <= 8'd0;
            hrdata         <= 32'd0;
        end else begin
            flush_i        <= 1'b0;
            flush_d        <= 1'b0;
            soft_reset_req <= 1'b0;

            // 1 us monotonic tick
            if (us_prescale == (CLK_MHZ - 8'd1)) begin
                us_prescale <= 8'd0;
                time_us     <= time_us + 64'd1;
            end else begin
                us_prescale <= us_prescale + 8'd1;
            end

            // AHB-Lite write data phase
            if (dph_active && dph_write) begin
                case (dph_addr[5:2])
                    4'h2: begin // CACHE_CTRL
                        flush_i <= hwdata[0];
                        flush_d <= hwdata[1];
                    end
                    4'h3: begin // SOFT_RESET
                        if (hwdata == 32'h5253_5401)
                            soft_reset_req <= 1'b1;
                    end
                    4'h6: mtimecmp[31:0]  <= hwdata;
                    4'h7: mtimecmp[63:32] <= hwdata;
                    4'h9: irq_enable      <= hwdata[15:0];
                    4'hA: lpddr_rd_tap    <= hwdata[2:0];
                    default: ;
                endcase
            end

            // AHB-Lite address phase
            if (hready_in) begin
                dph_active <= hsel && htrans[1];
                dph_write  <= hwrite;
                dph_addr   <= haddr[7:0];

                if (hsel && htrans[1] && !hwrite) begin
                    case (haddr[5:2])
                        4'h0: hrdata <= SYS_ID_VAL;
                        4'h1: hrdata <= {16'd0, CLK_MHZ, 5'd0, 1'b1, mem_init_done, dcm_locked};
                        4'h4: begin
                            hrdata       <= time_us[31:0];
                            time_hi_snap <= time_us[63:32];
                        end
                        4'h5: hrdata <= time_hi_snap;
                        4'h6: hrdata <= mtimecmp[31:0];
                        4'h7: hrdata <= mtimecmp[63:32];
                        4'h8: hrdata <= {16'd0, irq_in};
                        4'h9: hrdata <= {16'd0, irq_enable};
                        4'hA: hrdata <= {29'd0, lpddr_rd_tap};
                        4'hB: hrdata <= GW_VER_VAL;
                        4'hC: hrdata <= GW_GIT_VAL;
                        default: hrdata <= 32'd0;
                    endcase
                end
            end
        end
    end

    assign timer_irq_out = (time_us >= mtimecmp);
    assign irq_out       = irq_in & irq_enable;
    assign hreadyout     = 1'b1;
    assign hresp         = 1'b0;

endmodule
