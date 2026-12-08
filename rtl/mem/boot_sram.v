// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune 8 KB Dual-Port Boot ROM / Scratchpad SRAM (4x RAMB16)
// Port A: Instruction fetch (AHB-Lite read-only)
// Port B: Data read/write (AHB-Lite byte-enabled with write-to-read forwarding)

`timescale 1ns / 1ps

module boot_sram #(
    parameter INIT_HEX = "build/boot.hex",
    parameter integer ADDR_BITS = 11,
    parameter integer PORTB_SHARED_RW = 0
) (
    input  wire        clk,
    input  wire        rst_n,

    // Port A (Instruction AHB-Lite Slave)
    input  wire        ia_hsel,
    input  wire [1:0]  ia_htrans,
    input  wire [31:0] ia_haddr,
    input  wire        ia_hready_in,
    output wire [31:0] ia_hrdata,
    output wire        ia_hreadyout,
    output wire        ia_hresp,

    // Port B (Data AHB-Lite Slave)
    input  wire        db_hsel,
    input  wire [1:0]  db_htrans,
    input  wire        db_hwrite,
    input  wire [2:0]  db_hsize,
    input  wire [31:0] db_haddr,
    input  wire [31:0] db_hwdata,
    input  wire        db_hready_in,
    output wire [31:0] db_hrdata,
    output wire        db_hreadyout,
    output wire        db_hresp
);

    localparam integer DEPTH = (1 << ADDR_BITS);

    (* ram_style = "block" *) reg [31:0] mem [0:DEPTH-1];

    initial begin
        if (INIT_HEX != "")
            $readmemh(INIT_HEX, mem);
    end

    // -------------------------------------------------------------------------
    // Port A (Instruction Read)
    // -------------------------------------------------------------------------
    wire ia_req = ia_hsel && ia_htrans[1] && ia_hready_in;
    reg [31:0] ia_rdata_reg = 32'd0;

    always @(posedge clk) begin
        if (ia_req)
            ia_rdata_reg <= mem[ia_haddr[ADDR_BITS+1:2]];
    end

    assign ia_hrdata    = ia_rdata_reg;
    assign ia_hreadyout = 1'b1;
    assign ia_hresp     = 1'b0;

    // -------------------------------------------------------------------------
    // Port B (Data Read/Write + Same-Cycle Write-to-Read Bypass)
    // -------------------------------------------------------------------------
    wire db_req = db_hsel && db_htrans[1] && db_hready_in;

    reg                 db_dph_valid = 1'b0;
    reg                 db_dph_write = 1'b0;
    reg [ADDR_BITS-1:0] db_dph_waddr = {ADDR_BITS{1'b0}};
    reg [3:0]           db_dph_wstrb = 4'b0000;
    reg [ADDR_BITS-1:0] db_last_raddr = {ADDR_BITS{1'b0}};

    reg        fwd_valid = 1'b0;
    reg [3:0]  fwd_wstrb = 4'b0000;
    reg [31:0] fwd_wdata = 32'd0;

    function [3:0] calc_wstrb;
        input [2:0] hsize;
        input [1:0] addr_lo;
        begin
            case (hsize)
                3'b000:  calc_wstrb = 4'b0001 << addr_lo;
                3'b001:  calc_wstrb = addr_lo[1] ? 4'b1100 : 4'b0011;
                default: calc_wstrb = 4'b1111;
            endcase
        end
    endfunction

    wire [3:0]           next_wstrb = calc_wstrb(db_hsize, db_haddr[1:0]);
    wire [ADDR_BITS-1:0] raddr_next = db_haddr[ADDR_BITS+1:2];
    wire do_write = db_dph_valid && db_dph_write;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            db_dph_valid  <= 1'b0;
            db_dph_write  <= 1'b0;
            db_dph_waddr  <= {ADDR_BITS{1'b0}};
            db_dph_wstrb  <= 4'b0000;
            db_last_raddr <= {ADDR_BITS{1'b0}};
            fwd_valid     <= 1'b0;
            fwd_wstrb     <= 4'b0000;
            fwd_wdata     <= 32'd0;
        end else begin
            if (db_hready_in) begin
                db_dph_valid <= db_hsel && db_htrans[1];
                db_dph_write <= db_hwrite;
                db_dph_waddr <= db_haddr[ADDR_BITS+1:2];
                db_dph_wstrb <= next_wstrb;
            end
            if (PORTB_SHARED_RW == 0 && db_req && !db_hwrite) begin
                db_last_raddr <= raddr_next;
                fwd_valid     <= do_write && (db_dph_waddr == raddr_next);
                fwd_wstrb     <= db_dph_wstrb;
                fwd_wdata     <= db_hwdata;
            end else begin
                fwd_valid <= 1'b0;
            end
        end
    end

    reg [31:0] db_rdata_raw = 32'd0;

    generate
        if (PORTB_SHARED_RW != 0) begin : gen_shared_portb
            reg                 rd_pend      = 1'b0;
            reg [ADDR_BITS-1:0] rd_pend_addr = {ADDR_BITS{1'b0}};
            wire [ADDR_BITS-1:0] portb_addr = do_write ? db_dph_waddr
                                                       : (rd_pend ? rd_pend_addr : raddr_next);

            always @(posedge clk or negedge rst_n) begin
                if (!rst_n) begin
                    rd_pend      <= 1'b0;
                    rd_pend_addr <= {ADDR_BITS{1'b0}};
                end else if (rd_pend) begin
                    rd_pend <= 1'b0;
                end else if (do_write && db_req && !db_hwrite) begin
                    rd_pend      <= 1'b1;
                    rd_pend_addr <= raddr_next;
                end
            end

            always @(posedge clk) begin
                if (do_write) begin
                    if (db_dph_wstrb[0]) mem[portb_addr][7:0]   <= db_hwdata[7:0];
                    if (db_dph_wstrb[1]) mem[portb_addr][15:8]  <= db_hwdata[15:8];
                    if (db_dph_wstrb[2]) mem[portb_addr][23:16] <= db_hwdata[23:16];
                    if (db_dph_wstrb[3]) mem[portb_addr][31:24] <= db_hwdata[31:24];
                end else if (rd_pend || (db_req && !db_hwrite)) begin
                    db_rdata_raw <= mem[portb_addr];
                end
            end

            assign db_hrdata    = db_rdata_raw;
            assign db_hreadyout = !rd_pend;
        end else begin : gen_split_portb
            always @(posedge clk) begin
                if (do_write) begin
                    if (db_dph_wstrb[0]) mem[db_dph_waddr][7:0]   <= db_hwdata[7:0];
                    if (db_dph_wstrb[1]) mem[db_dph_waddr][15:8]  <= db_hwdata[15:8];
                    if (db_dph_wstrb[2]) mem[db_dph_waddr][23:16] <= db_hwdata[23:16];
                    if (db_dph_wstrb[3]) mem[db_dph_waddr][31:24] <= db_hwdata[31:24];
                end
                if (db_req && !db_hwrite) begin
                    db_rdata_raw <= mem[raddr_next];
                end
            end

            assign db_hrdata[7:0]   = (fwd_valid && fwd_wstrb[0]) ? fwd_wdata[7:0]   : db_rdata_raw[7:0];
            assign db_hrdata[15:8]  = (fwd_valid && fwd_wstrb[1]) ? fwd_wdata[15:8]  : db_rdata_raw[15:8];
            assign db_hrdata[23:16] = (fwd_valid && fwd_wstrb[2]) ? fwd_wdata[23:16] : db_rdata_raw[23:16];
            assign db_hrdata[31:24] = (fwd_valid && fwd_wstrb[3]) ? fwd_wdata[31:24] : db_rdata_raw[31:24];
            assign db_hreadyout     = 1'b1;
        end
    endgenerate

    assign db_hresp         = 1'b0;

endmodule
