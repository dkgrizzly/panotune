// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune 8 KB Direct-Mapped Write-Through Data Cache (512 lines x 16 B, 5x RAMB16)
// Supports cached region (0x4000_0000, addr[29]==0) and uncached alias (0x6000_0000, addr[29]==1)
// with write-invalidate/update coherency.

`timescale 1ns / 1ps

module dcache #(
    parameter integer MEM_ADDR_W = 25
) (
    input  wire                  clk,
    input  wire                  rst_n,

    // AHB-Lite Slave (Data Load/Store)
    input  wire                  hsel,
    input  wire [1:0]            htrans,
    input  wire                  hwrite,
    input  wire [2:0]            hsize,
    input  wire [31:0]           haddr,
    input  wire [31:0]           hwdata,
    input  wire                  hready_in,
    output reg  [31:0]           hrdata,
    output reg                   hreadyout,
    output wire                  hresp,

    // Cache Invalidate
    input  wire                  flush,

    // PanoTune Memory Bus Master
    output reg                   mem_req,
    output reg                   mem_we,
    output reg                   mem_burst,
    output reg  [MEM_ADDR_W-1:2] mem_addr,
    output reg  [31:0]           mem_wdata,
    output reg  [3:0]            mem_wstrb,
    input  wire [31:0]           mem_rdata,
    input  wire                  mem_rvalid,
    input  wire                  mem_ready
);

    localparam integer TAG_W = MEM_ADDR_W - 13;

    localparam [2:0]
        ST_IDLE      = 3'd0,
        ST_FILL_REQ  = 3'd1,
        ST_FILL_WAIT = 3'd2,
        ST_UNC_REQ   = 3'd3,
        ST_UNC_WAIT  = 3'd4,
        ST_DONE      = 3'd5;

    (* ram_style = "block" *) reg [31:0]      data_mem [0:2047];
    (* ram_style = "block" *) reg [TAG_W-1:0] tag_mem  [0:511];
    reg [511:0] valid_vec = 512'd0;

    reg [2:0]            state = ST_IDLE;
    reg                  wb_active    = 1'b0;
    reg                  dph_active   = 1'b0;
    reg                  dph_write    = 1'b0;
    reg                  dph_uncached = 1'b0;
    reg [MEM_ADDR_W-1:2] req_addr     = {(MEM_ADDR_W-2){1'b0}};
    reg [3:0]            req_wstrb    = 4'b0000;
    reg [1:0]            beat_cnt     = 2'd0;
    reg [31:0]           resp_word    = 32'd0;
    reg                  flush_pend   = 1'b0;

    function [3:0] calc_wstrb;
        input [2:0] sz;
        input [1:0] lo;
        begin
            case (sz)
                3'b000:  calc_wstrb = 4'b0001 << lo;
                3'b001:  calc_wstrb = lo[1] ? 4'b1100 : 4'b0011;
                default: calc_wstrb = 4'b1111;
            endcase
        end
    endfunction

    wire [8:0]       ahb_idx  = haddr[12:4];
    wire [10:0]      ahb_didx = haddr[12:2];
    wire [8:0]       req_idx  = req_addr[12:4];
    wire [TAG_W-1:0] req_tag  = req_addr[MEM_ADDR_W-1:13];
    wire [1:0]       req_off  = req_addr[3:2];

    reg [31:0]      data_ram_q = 32'd0;
    reg [TAG_W-1:0] tag_ram_q  = {TAG_W{1'b0}};
    reg             valid_q    = 1'b0;

    wire tag_match = valid_q && (tag_ram_q == req_tag);
    wire rd_hit_now = (state == ST_IDLE) && dph_active && !dph_write && !dph_uncached
                      && !flush && !flush_pend && tag_match;

    wire wr_capture_now = (state == ST_IDLE) && dph_active && dph_write && !wb_active;

    always @(posedge clk) begin
        if ((state == ST_FILL_REQ || state == ST_FILL_WAIT) && mem_rvalid) begin
            data_mem[{req_idx, beat_cnt}] <= mem_rdata;
            if (beat_cnt == 2'd3)
                tag_mem[req_idx] <= req_tag;
        end else if (wr_capture_now && !dph_uncached && tag_match) begin
            if (req_wstrb[0]) data_mem[{req_idx, req_off}][7:0]   <= hwdata[7:0];
            if (req_wstrb[1]) data_mem[{req_idx, req_off}][15:8]  <= hwdata[15:8];
            if (req_wstrb[2]) data_mem[{req_idx, req_off}][23:16] <= hwdata[23:16];
            if (req_wstrb[3]) data_mem[{req_idx, req_off}][31:24] <= hwdata[31:24];
        end else if ((state == ST_IDLE || state == ST_DONE) && hsel && htrans[1] && hready_in) begin
            data_ram_q <= data_mem[ahb_didx];
            tag_ram_q  <= tag_mem[ahb_idx];
        end
    end

    always @(*) begin
        if (state == ST_DONE) begin
            hrdata    = resp_word;
            hreadyout = 1'b1;
        end else if (state == ST_IDLE) begin
            if (dph_active) begin
                hrdata    = data_ram_q;
                hreadyout = rd_hit_now;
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
            state        <= ST_IDLE;
            wb_active    <= 1'b0;
            dph_active   <= 1'b0;
            dph_write    <= 1'b0;
            dph_uncached <= 1'b0;
            req_addr     <= {(MEM_ADDR_W-2){1'b0}};
            req_wstrb    <= 4'b0000;
            beat_cnt     <= 2'd0;
            resp_word    <= 32'd0;
            valid_vec    <= 512'd0;
            valid_q      <= 1'b0;
            mem_req      <= 1'b0;
            mem_we       <= 1'b0;
            mem_burst    <= 1'b0;
            mem_addr     <= {(MEM_ADDR_W-2){1'b0}};
            mem_wdata    <= 32'd0;
            mem_wstrb    <= 4'b0000;
            flush_pend   <= 1'b0;
        end else begin
            if (wb_active && mem_ready) begin
                wb_active <= 1'b0;
                mem_req   <= 1'b0;
                mem_we    <= 1'b0;
            end
            if (flush) begin
                valid_vec <= 512'd0;
                valid_q   <= 1'b0;
                if (state != ST_IDLE)
                    flush_pend <= 1'b1;
            end

            case (state)
                ST_IDLE: begin
                    if (dph_active) begin
                        if (dph_write) begin
                            if (!wb_active) begin
                                // Posted write-through (cached) or uncached write-invalidate
                                if (dph_uncached && tag_match)
                                    valid_vec[req_idx] <= 1'b0;
                                wb_active  <= 1'b1;
                                mem_req    <= 1'b1;
                                mem_we     <= 1'b1;
                                mem_burst  <= 1'b0;
                                mem_addr   <= req_addr;
                                mem_wdata  <= hwdata;
                                mem_wstrb  <= req_wstrb;
                                resp_word  <= 32'd0;
                                state      <= ST_DONE;
                                flush_pend <= 1'b0;
                            end
                        end else if (dph_uncached) begin
                            if (!wb_active) begin
                                // Uncached single-word read
                                mem_req   <= 1'b1;
                                mem_we    <= 1'b0;
                                mem_burst <= 1'b0;
                                mem_addr  <= req_addr;
                                mem_wstrb <= 4'b0000;
                                state     <= ST_UNC_REQ;
                                flush_pend <= 1'b0;
                            end
                        end else if (!rd_hit_now) begin
                            if (!wb_active) begin
                                // Cached read miss -> 4-word burst fill
                                mem_req   <= 1'b1;
                                mem_we    <= 1'b0;
                                mem_burst <= 1'b1;
                                mem_addr  <= {req_addr[MEM_ADDR_W-1:4], 2'b00};
                                mem_wstrb <= 4'b0000;
                                beat_cnt  <= 2'd0;
                                state     <= ST_FILL_REQ;
                                flush_pend <= 1'b0;
                            end
                        end else if (hready_in) begin
                            dph_active   <= hsel && htrans[1];
                            dph_write    <= hwrite;
                            dph_uncached <= haddr[29];
                            req_addr     <= haddr[MEM_ADDR_W-1:2];
                            req_wstrb    <= calc_wstrb(hsize, haddr[1:0]);
                            valid_q      <= flush ? 1'b0 : valid_vec[ahb_idx];
                            flush_pend   <= 1'b0;
                        end
                    end else if (hready_in) begin
                        dph_active   <= hsel && htrans[1];
                        dph_write    <= hwrite;
                        dph_uncached <= haddr[29];
                        req_addr     <= haddr[MEM_ADDR_W-1:2];
                        req_wstrb    <= calc_wstrb(hsize, haddr[1:0]);
                        valid_q      <= flush ? 1'b0 : valid_vec[ahb_idx];
                        flush_pend   <= 1'b0;
                    end
                end

                ST_FILL_REQ: begin
                    if (mem_ready) begin
                        mem_req <= 1'b0;
                        state   <= ST_FILL_WAIT;
                    end
                    if (mem_rvalid) begin
                        if (beat_cnt == req_off)
                            resp_word <= mem_rdata;
                        if (beat_cnt == 2'd3) begin
                            if (!flush && !flush_pend)
                                valid_vec[req_idx] <= 1'b1;
                            mem_req <= 1'b0;
                            state   <= ST_DONE;
                        end else begin
                            beat_cnt <= beat_cnt + 2'd1;
                        end
                    end
                end

                ST_FILL_WAIT: begin
                    if (mem_rvalid) begin
                        if (beat_cnt == req_off)
                            resp_word <= mem_rdata;
                        if (beat_cnt == 2'd3) begin
                            if (!flush && !flush_pend)
                                valid_vec[req_idx] <= 1'b1;
                            state <= ST_DONE;
                        end else begin
                            beat_cnt <= beat_cnt + 2'd1;
                        end
                    end
                end

                ST_UNC_REQ: begin
                    if (mem_ready) begin
                        mem_req <= 1'b0;
                        state   <= ST_UNC_WAIT;
                    end
                    if (mem_rvalid) begin
                        resp_word <= mem_rdata;
                        mem_req   <= 1'b0;
                        state     <= ST_DONE;
                    end
                end

                ST_UNC_WAIT: begin
                    if (mem_rvalid) begin
                        resp_word <= mem_rdata;
                        state     <= ST_DONE;
                    end
                end

                ST_DONE: begin
                    if (hready_in) begin
                        dph_active   <= hsel && htrans[1];
                        dph_write    <= hwrite;
                        dph_uncached <= haddr[29];
                        req_addr     <= haddr[MEM_ADDR_W-1:2];
                        req_wstrb    <= calc_wstrb(hsize, haddr[1:0]);
                        valid_q      <= flush ? 1'b0 : valid_vec[ahb_idx];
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

    assign hresp = 1'b0;

endmodule
