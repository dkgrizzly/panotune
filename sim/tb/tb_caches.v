// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Unit Testbench for PanoTune I-Cache, D-Cache, and AHB Interconnect.

`timescale 1ns / 1ps

module tb_caches;

    reg clk = 1'b0;
    always #10 clk = ~clk;

    reg rst_n = 1'b0;

    // AHB I-port signals
    reg  [31:0] i_haddr = 32'd0;
    reg  [1:0]  i_htrans = 2'b00;
    wire        i_hready;
    wire        i_hresp;
    wire [31:0] i_hrdata;

    // AHB D-port signals
    reg  [31:0] d_haddr = 32'd0;
    reg         d_hwrite = 1'b0;
    reg  [1:0]  d_htrans = 2'b00;
    reg  [2:0]  d_hsize = 3'b010;
    reg  [31:0] d_hwdata = 32'd0;
    wire        d_hready;
    wire        d_hresp;
    wire [31:0] d_hrdata;

    // Slave buses
    wire ia_boot_hsel, db_boot_hsel, ic_hsel, dc_hsel, tim_hsel, gpio_hsel, spi_hsel;
    wire [31:0] ic_hrdata, dc_hrdata;
    wire ic_hreadyout, ic_hresp, dc_hreadyout, dc_hresp;

    // Memory buses
    wire        ic_mem_req, ic_mem_we, ic_mem_burst, ic_mem_rvalid, ic_mem_ready;
    wire [24:2] ic_mem_addr;
    wire [31:0] ic_mem_wdata, ic_mem_rdata;
    wire [3:0]  ic_mem_wstrb;

    wire        dc_mem_req, dc_mem_we, dc_mem_burst, dc_mem_rvalid, dc_mem_ready;
    wire [24:2] dc_mem_addr;
    wire [31:0] dc_mem_wdata, dc_mem_rdata;
    wire [3:0]  dc_mem_wstrb;

    wire        mem_req, mem_we, mem_burst, mem_rvalid, mem_ready;
    wire [24:2] mem_addr;
    wire [31:0] mem_wdata, mem_rdata;
    wire [3:0]  mem_wstrb;

    reg flush_i = 1'b0;
    reg flush_d = 1'b0;

    ahb_interconnect u_ahb (
        .clk               (clk),
        .rst_n             (rst_n),
        .i_haddr           (i_haddr),
        .i_htrans          (i_htrans),
        .i_hready          (i_hready),
        .i_hresp           (i_hresp),
        .i_hrdata          (i_hrdata),
        .d_haddr           (d_haddr),
        .d_hwrite          (d_hwrite),
        .d_htrans          (d_htrans),
        .d_hsize           (d_hsize),
        .d_hwdata          (d_hwdata),
        .d_hready          (d_hready),
        .d_hresp           (d_hresp),
        .d_hrdata          (d_hrdata),
        .ia_boot_hsel      (ia_boot_hsel),
        .ia_boot_hrdata    (32'd0),
        .ia_boot_hreadyout (1'b1),
        .ia_boot_hresp     (1'b0),
        .db_boot_hsel      (db_boot_hsel),
        .db_boot_hrdata    (32'd0),
        .db_boot_hreadyout (1'b1),
        .db_boot_hresp     (1'b0),
        .ic_hsel           (ic_hsel),
        .ic_hrdata         (ic_hrdata),
        .ic_hreadyout      (ic_hreadyout),
        .ic_hresp          (ic_hresp),
        .dc_hsel           (dc_hsel),
        .dc_hrdata         (dc_hrdata),
        .dc_hreadyout      (dc_hreadyout),
        .dc_hresp          (dc_hresp),
        .tim_hsel          (tim_hsel),
        .tim_hrdata        (32'd0),
        .tim_hreadyout     (1'b1),
        .tim_hresp         (1'b0),
        .gpio_hsel         (gpio_hsel),
        .gpio_hrdata       (32'd0),
        .gpio_hreadyout    (1'b1),
        .gpio_hresp        (1'b0),
        .spi_hsel          (spi_hsel),
        .spi_hrdata        (32'd0),
        .spi_hreadyout     (1'b1),
        .spi_hresp         (1'b0),
        .aud_ctrl_hsel      (),
        .aud_ctrl_hrdata    (32'd0),
        .aud_ctrl_hreadyout (1'b1),
        .aud_ctrl_hresp     (1'b0),
        .aud_i2s_hsel      (),
        .aud_i2s_hrdata    (32'd0),
        .aud_i2s_hreadyout (1'b1),
        .aud_i2s_hresp     (1'b0),
        .eth_hsel          (),
        .eth_hrdata        (32'd0),
        .eth_hreadyout     (1'b1),
        .eth_hresp         (1'b0),
        .usb_hsel          (),
        .usb_hrdata        (32'd0),
        .usb_hreadyout     (1'b1),
        .usb_hresp         (1'b0),
        .scratch_hsel      (),
        .scratch_hrdata    (32'd0),
        .scratch_hreadyout (1'b1),
        .scratch_hresp     (1'b0),
        .vga_hsel          (),
        .vga_hrdata        (32'd0),
        .vga_hreadyout     (1'b1),
        .vga_hresp         (1'b0),
        .aud_mem_req       (1'b0),
        .aud_mem_we        (1'b0),
        .aud_mem_burst     (1'b0),
        .aud_mem_addr      (23'd0),
        .aud_mem_wdata     (32'd0),
        .aud_mem_wstrb     (4'd0),
        .aud_mem_rdata     (),
        .aud_mem_rvalid    (),
        .aud_mem_ready     (),
        .vga_mem_req       (1'b0),
        .vga_mem_we        (1'b0),
        .vga_mem_burst     (1'b0),
        .vga_mem_addr      (23'd0),
        .vga_mem_wdata     (32'd0),
        .vga_mem_wstrb     (4'd0),
        .vga_mem_rdata     (),
        .vga_mem_rvalid    (),
        .vga_mem_ready     (),
        .ic_mem_req        (ic_mem_req),
        .ic_mem_we         (ic_mem_we),
        .ic_mem_burst      (ic_mem_burst),
        .ic_mem_addr       (ic_mem_addr),
        .ic_mem_wdata      (ic_mem_wdata),
        .ic_mem_wstrb      (ic_mem_wstrb),
        .ic_mem_rdata      (ic_mem_rdata),
        .ic_mem_rvalid     (ic_mem_rvalid),
        .ic_mem_ready      (ic_mem_ready),
        .dc_mem_req        (dc_mem_req),
        .dc_mem_we         (dc_mem_we),
        .dc_mem_burst      (dc_mem_burst),
        .dc_mem_addr       (dc_mem_addr),
        .dc_mem_wdata      (dc_mem_wdata),
        .dc_mem_wstrb      (dc_mem_wstrb),
        .dc_mem_rdata      (dc_mem_rdata),
        .dc_mem_rvalid     (dc_mem_rvalid),
        .dc_mem_ready      (dc_mem_ready),
        .mem_req           (mem_req),
        .mem_we            (mem_we),
        .mem_burst         (mem_burst),
        .mem_addr          (mem_addr),
        .mem_wdata         (mem_wdata),
        .mem_wstrb         (mem_wstrb),
        .mem_rdata         (mem_rdata),
        .mem_rvalid        (mem_rvalid),
        .mem_ready         (mem_ready)
    );

    icache u_ic (
        .clk(clk), .rst_n(rst_n),
        .hsel(ic_hsel), .htrans(i_htrans), .haddr(i_haddr), .hready_in(i_hready),
        .hrdata(ic_hrdata), .hreadyout(ic_hreadyout), .hresp(ic_hresp),
        .flush(flush_i),
        .mem_req(ic_mem_req), .mem_we(ic_mem_we), .mem_burst(ic_mem_burst),
        .mem_addr(ic_mem_addr), .mem_wdata(ic_mem_wdata), .mem_wstrb(ic_mem_wstrb),
        .mem_rdata(ic_mem_rdata), .mem_rvalid(ic_mem_rvalid), .mem_ready(ic_mem_ready)
    );

    dcache u_dc (
        .clk(clk), .rst_n(rst_n),
        .hsel(dc_hsel), .htrans(d_htrans), .hwrite(d_hwrite), .hsize(d_hsize),
        .haddr(d_haddr), .hwdata(d_hwdata), .hready_in(d_hready),
        .hrdata(dc_hrdata), .hreadyout(dc_hreadyout), .hresp(dc_hresp),
        .flush(flush_d),
        .mem_req(dc_mem_req), .mem_we(dc_mem_we), .mem_burst(dc_mem_burst),
        .mem_addr(dc_mem_addr), .mem_wdata(dc_mem_wdata), .mem_wstrb(dc_mem_wstrb),
        .mem_rdata(dc_mem_rdata), .mem_rvalid(dc_mem_rvalid), .mem_ready(dc_mem_ready)
    );

    sim_ram #(.ADDR_BITS(12), .LATENCY(3)) u_ram (
        .clk(clk), .rst_n(rst_n),
        .mem_req(mem_req), .mem_we(mem_we), .mem_burst(mem_burst),
        .mem_addr(mem_addr), .mem_wdata(mem_wdata), .mem_wstrb(mem_wstrb),
        .mem_rdata(mem_rdata), .mem_rvalid(mem_rvalid), .mem_ready(mem_ready)
    );

    task ahb_d_write(input [31:0] addr, input [2:0] size, input [31:0] data);
        begin
            @(posedge clk);
            while (!d_hready) @(posedge clk);
            d_haddr  <= addr;
            d_hwrite <= 1'b1;
            d_htrans <= 2'b10;
            d_hsize  <= size;
            @(posedge clk);
            while (!d_hready) @(posedge clk);
            d_htrans <= 2'b00;
            d_hwrite <= 1'b0;
            d_hwdata <= data;
            @(posedge clk);
            while (!d_hready) @(posedge clk);
        end
    endtask

    task ahb_d_read(input [31:0] addr, output [31:0] data, output integer cycles);
        begin
            cycles = 0;
            @(posedge clk);
            while (!d_hready) @(posedge clk);
            d_haddr  <= addr;
            d_hwrite <= 1'b0;
            d_htrans <= 2'b10;
            d_hsize  <= 3'b010;
            @(posedge clk);
            while (!d_hready) @(posedge clk);
            d_htrans <= 2'b00;
            @(posedge clk);
            cycles = 1;
            while (!d_hready) begin
                @(posedge clk);
                cycles = cycles + 1;
            end
            data = d_hrdata;
        end
    endtask

    task ahb_i_read(input [31:0] addr, output [31:0] data, output integer cycles);
        begin
            cycles = 0;
            @(posedge clk);
            while (!i_hready) @(posedge clk);
            i_haddr  <= addr;
            i_htrans <= 2'b10;
            @(posedge clk);
            while (!i_hready) @(posedge clk);
            i_htrans <= 2'b00;
            @(posedge clk);
            cycles = 1;
            while (!i_hready) begin
                @(posedge clk);
                cycles = cycles + 1;
            end
            data = i_hrdata;
        end
    endtask

    reg [31:0] rval;
    integer cyc;

    initial begin
        repeat (4) @(posedge clk);
        rst_n <= 1'b1;
        repeat (2) @(posedge clk);

        // 1. Write 4 words via D-cache (cold), verify byte write, read back (miss then hit)
        ahb_d_write(32'h4000_0100, 3'b010, 32'h11223344);
        ahb_d_write(32'h4000_0104, 3'b010, 32'h55667788);
        ahb_d_write(32'h4000_0108, 3'b010, 32'h99AABBCC);
        ahb_d_write(32'h4000_010C, 3'b010, 32'hDDEEFF00);

        ahb_d_read(32'h4000_0100, rval, cyc);
        if (rval !== 32'h11223344 || cyc <= 1) begin
            $display("FAIL: D$ miss read got %08x cyc=%0d", rval, cyc); $fatal(1);
        end
        ahb_d_read(32'h4000_0104, rval, cyc);
        if (rval !== 32'h55667788 || cyc != 1) begin
            $display("FAIL: D$ hit read got %08x cyc=%0d", rval, cyc); $fatal(1);
        end

        // 2. Byte write through D-cache while line is cached
        ahb_d_write(32'h4000_0105, 3'b000, 32'h0000_AA00);
        ahb_d_read(32'h4000_0104, rval, cyc);
        if (rval !== 32'h5566AA88 || cyc != 1) begin
            $display("FAIL: D$ byte update got %08x cyc=%0d", rval, cyc); $fatal(1);
        end

        // 3. Uncached read sees write-through, uncached write invalidates D$ line
        ahb_d_read(32'h6000_0104, rval, cyc);
        if (rval !== 32'h5566AA88) begin
            $display("FAIL: uncached read got %08x", rval); $fatal(1);
        end
        ahb_d_write(32'h6000_0104, 3'b010, 32'hCAFEBABE);
        ahb_d_read(32'h4000_0104, rval, cyc);
        if (rval !== 32'hCAFEBABE || cyc <= 1) begin
            $display("FAIL: coherency invalidate got %08x cyc=%0d", rval, cyc); $fatal(1);
        end

        // 4. I-cache fetches same line (miss -> 0-wait hit), then flush_i forces miss
        ahb_i_read(32'h4000_0100, rval, cyc);
        if (rval !== 32'h11223344 || cyc <= 1) begin
            $display("FAIL: I$ miss got %08x cyc=%0d", rval, cyc); $fatal(1);
        end
        ahb_i_read(32'h4000_0104, rval, cyc);
        if (rval !== 32'hCAFEBABE || cyc != 1) begin
            $display("FAIL: I$ hit got %08x cyc=%0d", rval, cyc); $fatal(1);
        end

        @(posedge clk);
        flush_i <= 1'b1;
        @(posedge clk);
        flush_i <= 1'b0;
        ahb_i_read(32'h4000_0100, rval, cyc);
        if (rval !== 32'h11223344 || cyc <= 1) begin
            $display("FAIL: I$ post-flush miss got %08x cyc=%0d", rval, cyc); $fatal(1);
        end

        $display("PASS: tb_caches verified I$/D$ burst fills, 0-wait hits, WT, uncached coherency, and flushes.");
        $finish;
    end

endmodule
