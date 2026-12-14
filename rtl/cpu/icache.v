// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune 16 KB Direct-Mapped Instruction Cache (1024 lines x 16 B, 9x RAMB16)
// AHB-Lite read-only slave on CPU side; 4-word burst master on Memory Bus side.

`timescale 1ns / 1ps

module icache #(
    parameter integer MEM_ADDR_W = 25
) (
    input  wire                  clk,
    input  wire                  rst_n,

    // AHB-Lite Slave (Instruction Fetch)
    input  wire                  hsel,
    input  wire [1:0]            htrans,
    input  wire [31:0]           haddr,
    input  wire                  hready_in,
    output reg  [31:0]           hrdata,
    output reg                   hreadyout,
    output wire                  hresp,

    // Cache Invalidate
    input  wire                  flush,

    // PanoTune Memory Bus Master
    output reg                   mem_req,
    output wire                  mem_we,
    output wire                  mem_burst,
    output wire [MEM_ADDR_W-1:2] mem_addr,
    output wire [31:0]           mem_wdata,
    output wire [3:0]            mem_wstrb,
    input  wire [31:0]           mem_rdata,
    input  wire                  mem_rvalid,
    input  wire                  mem_ready
);

    localparam integer TAG_W = MEM_ADDR_W - 14;

    localparam [2:0]
        ST_IDLE      = 3'd0,
        ST_FILL_REQ  = 3'd1,
        ST_FILL_WAIT = 3'd2,
        ST_MISS_DONE = 3'd3;

    (* ram_style = "block" *) reg [31:0]      data_mem [0:4095];
    (* ram_style = "block" *) reg [TAG_W-1:0] tag_mem  [0:1023];
    reg [1023:0] valid_vec = 1024'd0;

    reg [2:0]            state = ST_IDLE;
    reg                  dph_active = 1'b0;
    reg [MEM_ADDR_W-1:2] req_addr   = {(MEM_ADDR_W-2){1'b0}};
    reg [1:0]            beat_cnt   = 2'd0;
    reg [31:0]           miss_word  = 32'd0;
    reg                  flush_pend = 1'b0;

    wire [9:0]        ahb_idx  = haddr[13:4];
    wire [11:0]       ahb_didx = haddr[13:2];
    wire [9:0]        req_idx  = req_addr[13:4];
    wire [TAG_W-1:0]  req_tag  = req_addr[MEM_ADDR_W-1:14];
    wire [1:0]        req_off  = req_addr[3:2];

    reg [31:0]      data_ram_q = 32'd0;
    reg [TAG_W-1:0] tag_ram_q  = {TAG_W{1'b0}};

    wire hit_now = (state == ST_IDLE) && dph_active && !flush && !flush_pend
                   && valid_vec[req_idx] && (tag_ram_q == req_tag);

    wire ram_we_fill = (state == ST_FILL_REQ || state == ST_FILL_WAIT) && mem_rvalid;

    always @(posedge clk) begin
        if (ram_we_fill) begin
            data_mem[{req_idx, beat_cnt}] <= mem_rdata;
            if (beat_cnt == 2'd3)
                tag_mem[req_idx] <= req_tag;
        end else if ((state == ST_IDLE || state == ST_MISS_DONE) && hsel && htrans[1] && hready_in) begin
            data_ram_q <= data_mem[ahb_didx];
            tag_ram_q  <= tag_mem[ahb_idx];
        end
    end

    always @(*) begin
        if (state == ST_MISS_DONE) begin
            hrdata    = miss_word;
            hreadyout = 1'b1;
        end else if (state == ST_IDLE) begin
            if (dph_active) begin
                hrdata    = data_ram_q;
                hreadyout = hit_now;
            end else begin
                hrdata    = 32'd0;
                hreadyout = 1'b1;
            end
        end else begin
            hrdata    = 32'd0;
            hreadyout = 1'b0;
        end
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state      <= ST_IDLE;
            dph_active <= 1'b0;
            req_addr   <= {(MEM_ADDR_W-2){1'b0}};
            beat_cnt   <= 2'd0;
            miss_word  <= 32'd0;
            valid_vec  <= 1024'd0;
            mem_req    <= 1'b0;
            flush_pend <= 1'b0;
        end else begin
            if (flush) begin
                valid_vec <= 1024'd0;
                if (state != ST_IDLE)
                    flush_pend <= 1'b1;
            end

            case (state)
                ST_IDLE: begin
                    if (dph_active && !hit_now) begin
                        // Cache miss (or flush invalidated line)
                        state      <= ST_FILL_REQ;
                        mem_req    <= 1'b1;
                        beat_cnt   <= 2'd0;
                        flush_pend <= 1'b0;
                    end else if (hready_in) begin
                        dph_active <= hsel && htrans[1];
                        req_addr   <= haddr[MEM_ADDR_W-1:2];
                        flush_pend <= 1'b0;
                    end
                end

                ST_FILL_REQ: begin
                    if (mem_ready) begin
                        mem_req <= 1'b0;
                        state   <= ST_FILL_WAIT;
                    end
                    if (mem_rvalid) begin
                        if (beat_cnt == req_off)
                            miss_word <= mem_rdata;
                        if (beat_cnt == 2'd3) begin
                            if (!flush && !flush_pend)
                                valid_vec[req_idx] <= 1'b1;
                            mem_req <= 1'b0;
                            state   <= ST_MISS_DONE;
                        end else begin
                            beat_cnt <= beat_cnt + 2'd1;
                        end
                    end
                end

                ST_FILL_WAIT: begin
                    if (mem_rvalid) begin
                        if (beat_cnt == req_off)
                            miss_word <= mem_rdata;
                        if (beat_cnt == 2'd3) begin
                            if (!flush && !flush_pend)
                                valid_vec[req_idx] <= 1'b1;
                            state <= ST_MISS_DONE;
                        end else begin
                            beat_cnt <= beat_cnt + 2'd1;
                        end
                    end
                end

                ST_MISS_DONE: begin
                    if (hready_in) begin
                        dph_active <= hsel && htrans[1];
                        req_addr   <= haddr[MEM_ADDR_W-1:2];
                    end else begin
                        dph_active <= 1'b0;
                    end
                    state      <= ST_IDLE;
                    flush_pend <= 1'b0;
                end

                default: state <= ST_IDLE;
            endcase
        end
    end

    assign mem_we    = 1'b0;
    assign mem_burst = 1'b1;
    assign mem_addr  = {req_addr[MEM_ADDR_W-1:4], 2'b00};
    assign mem_wdata = 32'd0;
    assign mem_wstrb = 4'b0000;
    assign hresp     = 1'b0;

endmodule
