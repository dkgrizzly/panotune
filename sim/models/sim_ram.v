// SPDX-License-Identifier: GPL-3.0-or-later
// Behavioral Burst-Capable Memory Model for PanoTune Memory Bus (simulates LPDDR latency)

`timescale 1ns / 1ps

module sim_ram #(
    parameter integer ADDR_BITS = 16, // 2^16 words = 256 KB simulation window
    parameter integer LATENCY   = 4
) (
    input  wire        clk,
    input  wire        rst_n,

    input  wire        mem_req,
    input  wire        mem_we,
    input  wire        mem_burst,
    input  wire [24:2] mem_addr,
    input  wire [31:0] mem_wdata,
    input  wire [3:0]  mem_wstrb,
    output reg  [31:0] mem_rdata,
    output reg         mem_rvalid,
    output wire        mem_ready
);

    localparam integer DEPTH = (1 << ADDR_BITS);
    reg [31:0] mem [0:DEPTH-1];

    integer idx;
    initial begin
        for (idx = 0; idx < DEPTH; idx = idx + 1)
            mem[idx] = 32'd0;
    end

    localparam [1:0]
        ST_IDLE  = 2'd0,
        ST_WAIT  = 2'd1,
        ST_BURST = 2'd2;

    reg [1:0]           state = ST_IDLE;
    reg [3:0]           wait_cnt = 4'd0;
    reg [1:0]           beat_cnt = 2'd0;
    reg                 latched_burst = 1'b0;
    reg [ADDR_BITS-1:0] latched_addr = {ADDR_BITS{1'b0}};

    assign mem_ready = (state == ST_IDLE);

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state         <= ST_IDLE;
            wait_cnt      <= 4'd0;
            beat_cnt      <= 2'd0;
            latched_burst <= 1'b0;
            latched_addr  <= {ADDR_BITS{1'b0}};
            mem_rdata     <= 32'd0;
            mem_rvalid    <= 1'b0;
        end else begin
            mem_rvalid <= 1'b0;

            case (state)
                ST_IDLE: begin
                    if (mem_req) begin
                        if (mem_we) begin
                            if (mem_wstrb[0]) mem[mem_addr[ADDR_BITS+1:2]][7:0]   <= mem_wdata[7:0];
                            if (mem_wstrb[1]) mem[mem_addr[ADDR_BITS+1:2]][15:8]  <= mem_wdata[15:8];
                            if (mem_wstrb[2]) mem[mem_addr[ADDR_BITS+1:2]][23:16] <= mem_wdata[23:16];
                            if (mem_wstrb[3]) mem[mem_addr[ADDR_BITS+1:2]][31:24] <= mem_wdata[31:24];
                        end else begin
                            latched_burst <= mem_burst;
                            latched_addr  <= mem_addr[ADDR_BITS+1:2];
                            beat_cnt      <= 2'd0;
                            if (LATENCY <= 1) begin
                                mem_rdata  <= mem[mem_addr[ADDR_BITS+1:2]];
                                mem_rvalid <= 1'b1;
                                if (mem_burst) begin
                                    beat_cnt <= 2'd1;
                                    state    <= ST_BURST;
                                end
                            end else begin
                                wait_cnt <= LATENCY[3:0] - 4'd1;
                                state    <= ST_WAIT;
                            end
                        end
                    end
                end

                ST_WAIT: begin
                    if (wait_cnt == 4'd1) begin
                        mem_rdata  <= mem[latched_addr];
                        mem_rvalid <= 1'b1;
                        if (latched_burst) begin
                            beat_cnt <= 2'd1;
                            state    <= ST_BURST;
                        end else begin
                            state <= ST_IDLE;
                        end
                    end else begin
                        wait_cnt <= wait_cnt - 4'd1;
                    end
                end

                ST_BURST: begin
                    mem_rdata  <= mem[latched_addr + {{(ADDR_BITS-2){1'b0}}, beat_cnt}];
                    mem_rvalid <= 1'b1;
                    if (beat_cnt == 2'd3)
                        state <= ST_IDLE;
                    else
                        beat_cnt <= beat_cnt + 2'd1;
                end

                default: state <= ST_IDLE;
            endcase
        end
    end

endmodule
