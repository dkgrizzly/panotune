// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Unit Testbench for PanoTune Optional Text-Only VGA Controller

`timescale 1ns / 1ps

module tb_vga_text;

    reg clk = 1'b0;
    always #20 clk = ~clk; // 25.000 MHz pixel/SoC clock

    reg rst_n = 1'b0;

    // AHB-Lite Master Signals
    reg         hsel      = 1'b0;
    reg  [1:0]  htrans    = 2'b00;
    reg         hwrite    = 1'b0;
    reg  [31:0] haddr     = 32'd0;
    reg  [31:0] hwdata    = 32'd0;
    wire        hreadyout;
    wire        hresp;
    wire [31:0] hrdata;

    // Memory DMA Responder (32 KB backing RAM mapped at 0x00F8_0000 - 0x00F8_7FFF)
    wire        vga_mem_req, vga_mem_we, vga_mem_burst;
    wire [24:2] vga_mem_addr;
    wire [31:0] vga_mem_wdata;
    wire [3:0]  vga_mem_wstrb;
    reg  [31:0] vga_mem_rdata  = 32'd0;
    reg         vga_mem_rvalid = 1'b0;
    reg         vga_mem_ready  = 1'b1;

    wire        vga_irq;
    wire        vga_hsync, vga_vsync, vga_blank_n;
    wire [7:0]  vga_r, vga_g, vga_b;

    tri1 vga_scl;
    tri1 vga_sda;

    vga_text_ctrl dut (
        .clk            (clk),
        .rst_n          (rst_n),
        .hsel           (hsel),
        .htrans         (htrans),
        .hwrite         (hwrite),
        .haddr          (haddr),
        .hwdata         (hwdata),
        .hready_in      (hreadyout),
        .hrdata         (hrdata),
        .hreadyout      (hreadyout),
        .hresp          (hresp),
        .vga_mem_req    (vga_mem_req),
        .vga_mem_we     (vga_mem_we),
        .vga_mem_burst  (vga_mem_burst),
        .vga_mem_addr   (vga_mem_addr),
        .vga_mem_wdata  (vga_mem_wdata),
        .vga_mem_wstrb  (vga_mem_wstrb),
        .vga_mem_rdata  (vga_mem_rdata),
        .vga_mem_rvalid (vga_mem_rvalid),
        .vga_mem_ready  (vga_mem_ready),
        .vga_irq        (vga_irq),
        .vga_hsync      (vga_hsync),
        .vga_vsync      (vga_vsync),
        .vga_blank_n    (vga_blank_n),
        .vga_r          (vga_r),
        .vga_g          (vga_g),
        .vga_b          (vga_b),
        .vga_scl        (vga_scl),
        .vga_sda        (vga_sda)
    );

    // 8192 x 32-bit backing RAM (32 KB for Text Page 0 + Page 1 at 0x00F8_0000)
    // Plus procedural RGB565 sprite backing memory at 0x00FA_0000 - 0x00FB_FFFF
    reg [31:0] dram [0:8191];
    integer    k;

    reg [1:0]  mem_cnt  = 2'd0;
    reg [2:0]  mem_wait = 3'd0;
    reg        mem_act  = 1'b0;
    reg [24:2] mem_base = 23'd0;

    function [15:0] spr_px_val;
        input [15:0] pix_idx;
        reg [4:0] r5;
        reg [5:0] g6;
        reg [4:0] b5;
        begin
            r5 = pix_idx[4:0];
            g6 = pix_idx[13:8];
            b5 = pix_idx[4:0] ^ 5'h1F;
            spr_px_val = {r5, g6, b5};
        end
    endfunction

    function [31:0] read_mem_word;
        input [24:2] waddr;
        reg [14:0] spr_woff;
        reg [15:0] p0, p1;
        begin
            if (waddr >= 23'h3E_8000) begin
                spr_woff = waddr[16:2] - 15'd0;
                spr_woff = waddr[16:2]; // 0x00FA_0000 >> 2 = 0x3E_8000 (aligned 32768 words)
                p0 = spr_px_val({waddr[16:2], 1'b0});
                p1 = spr_px_val({waddr[16:2], 1'b1});
                read_mem_word = {p1, p0};
            end else begin
                read_mem_word = dram[waddr - 23'h3E_0000];
            end
        end
    endfunction

    always @(posedge clk) begin
        if (!rst_n) begin
            vga_mem_rvalid <= 1'b0;
            vga_mem_ready  <= 1'b1;
            mem_act        <= 1'b0;
            mem_cnt        <= 2'd0;
            mem_wait       <= 3'd0;
        end else begin
            vga_mem_rvalid <= 1'b0;
            if (!mem_act) begin
                if (vga_mem_req && vga_mem_ready) begin
                    mem_act       <= 1'b1;
                    mem_base      <= vga_mem_addr;
                    mem_cnt       <= 2'd0;
                    mem_wait      <= 3'd2; // realistic LPDDR read latency
                    vga_mem_ready <= 1'b0;
                end
            end else if (mem_wait != 3'd0) begin
                mem_wait <= mem_wait - 3'd1;
            end else begin
                vga_mem_rvalid <= 1'b1;
                vga_mem_rdata  <= read_mem_word(mem_base + {21'd0, mem_cnt});
                if (mem_cnt == 2'd3) begin
                    mem_act       <= 1'b0;
                    vga_mem_ready <= 1'b1;
                end else begin
                    mem_cnt <= mem_cnt + 2'd1;
                end
            end
        end
    end

    task ahb_write;
        input [31:0] addr;
        input [31:0] data;
        begin
            @(negedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b1;
            haddr  <= addr;
            @(posedge clk);
            @(negedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            hwdata <= data;
            while (!hreadyout) @(posedge clk);
            @(posedge clk);
        end
    endtask

    task ahb_read;
        input  [31:0] addr;
        output [31:0] data;
        begin
            @(negedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b0;
            haddr  <= addr;
            @(posedge clk);
            @(negedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            @(posedge clk);
            while (!hreadyout) @(posedge clk);
            data = hrdata;
        end
    endtask

    function [31:0] make_cell;
        input [11:0] bg;
        input [11:0] fg;
        input        inv;
        input [6:0]  glyph;
        begin
            make_cell = {bg, fg, inv, glyph};
        end
    endfunction

    reg [31:0] rd_val;
    integer    cyc;
    integer    hsync_low, vsync_low, active_px, active_lines;
    integer    seen_bar_white, seen_bar_blue;
    reg        prev_blank;
    integer    x_px, y_px;
    reg [23:0] corner00, corner79_0, corner0_29, corner79_29, page1_c00;
    reg [23:0] spr_tl, spr_tr, spr_bl, spr_br, spr_out_l, spr_out_r;

    function [23:0] rgb565_to_888;
        input [15:0] c;
        begin
            rgb565_to_888 = {c[15:11], c[15:13], c[10:5], c[10:9], c[4:0], c[4:2]};
        end
    endfunction

    initial begin
        for (k = 0; k < 8192; k = k + 1)
            dram[k] = make_cell(12'h000, 12'h000, 1'b0, 7'h20);

        // Page 0 corners (offset 0 words)
        // (0,0): glyph 0x01 (top half solid 0xFF, bottom half 0x00), FG=0xF23, BG=0x111
        dram[0]         = make_cell(12'h111, 12'hF23, 1'b0, 7'h01);
        // (79,0): glyph 0x02 (all 0xFF), FG=0x4E5, BG=0x222
        dram[79]        = make_cell(12'h222, 12'h4E5, 1'b0, 7'h02);
        // (0,29): row 29 * 80 = 2320, glyph 0x02, FG=0x37F, BG=0x000
        dram[29 * 80]   = make_cell(12'h000, 12'h37F, 1'b0, 7'h02);
        // (79,29): row 29 * 80 + 79 = 2399, glyph 0x02, inv=1 -> BG=0xABC appears on pixel 1!
        dram[2399]      = make_cell(12'hABC, 12'h123, 1'b1, 7'h02);

        // Page 1 corner (offset 0x4000 bytes = 4096 words)
        dram[4096]      = make_cell(12'h111, 12'h9A5, 1'b0, 7'h02);

        rst_n = 1'b0;
        repeat (5) @(posedge clk);
        rst_n = 1'b1;
        repeat (4) @(posedge clk);

        // 1. Verify headless default sleep
        if (vga_hsync !== 1'b0 || vga_vsync !== 1'b0 || vga_blank_n !== 1'b0 ||
            vga_r !== 8'd0 || vga_g !== 8'd0 || vga_b !== 8'd0 || vga_mem_req !== 1'b0) begin
            $display("FAIL: Headless sleep outputs not zero at reset");
            $finish(1);
        end

        // 2. DDC open-drain check
        ahb_read(32'h1000_6010, rd_val);
        if (rd_val[9:8] !== 2'b11) begin
            $display("FAIL: DDC pullup read expected 2'b11 got %b", rd_val[9:8]);
            $finish(1);
        end
        ahb_write(32'h1000_6010, 32'h0000_0001); // SCL=1, SDA=0 (pull SDA low)
        repeat (4) @(posedge clk);
        ahb_read(32'h1000_6010, rd_val);
        if (rd_val[9:8] !== 2'b01) begin
            $display("FAIL: DDC SDA pull low failed got %b", rd_val[9:8]);
            $finish(1);
        end
        ahb_write(32'h1000_6010, 32'h0000_0003); // Release both

        // 3. Font BRAM R/W verification (glyph 0x01: 0xFFFFFFFF top rows, 0x02: all 0xFFFFFFFF)
        ahb_write(32'h1000_7000 + 7'h01 * 16 + 0,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h01 * 16 + 4,  32'h0000_0000);
        ahb_write(32'h1000_7000 + 7'h02 * 16 + 0,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h02 * 16 + 4,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h02 * 16 + 8,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h02 * 16 + 12, 32'hFFFF_FFFF);
        ahb_read(32'h1000_7000 + 7'h01 * 16 + 0, rd_val);
        if (rd_val !== 32'hFFFF_FFFF) begin
            $display("FAIL: Font BRAM readback mismatch got 0x%08x", rd_val);
            $finish(1);
        end

        // 4. Enable Color Bar Test Pattern + VSYNC IRQ and run 1 full frame
        ahb_write(32'h1000_6000, 32'h0000_000D); // EN | TEST_PAT | VSYNC_IRQ_EN
        hsync_low = 0; vsync_low = 0; active_px = 0; active_lines = 0;
        seen_bar_white = 0; seen_bar_blue = 0;
        prev_blank = 1'b0;
        for (cyc = 0; cyc < 425000; cyc = cyc + 1) begin
            @(posedge clk);
            if (!vga_hsync) hsync_low = hsync_low + 1;
            if (!vga_vsync) vsync_low = vsync_low + 1;
            if (vga_blank_n) begin
                active_px = active_px + 1;
                if (vga_r == 8'hFF && vga_g == 8'hFF && vga_b == 8'hFF) seen_bar_white = 1;
                if (vga_r == 8'h00 && vga_g == 8'h00 && vga_b == 8'hFF) seen_bar_blue  = 1;
            end
            if (prev_blank && !vga_blank_n) active_lines = active_lines + 1;
            prev_blank = vga_blank_n;
        end
        // Verify VBLANK IRQ fired and clears on W1C
        ahb_read(32'h1000_6004, rd_val);
        if (!rd_val[0] || !vga_irq || rd_val[31:24] == 8'd0) begin
            $display("FAIL: Color bar status/irq mismatch 0x%08x irq=%b", rd_val, vga_irq);
            $finish(1);
        end
        ahb_write(32'h1000_6004, 32'h0000_0001);
        @(posedge clk);
        if (vga_irq !== 1'b0 || !seen_bar_white || !seen_bar_blue || active_lines < 480) begin
            $display("FAIL: Color bar verification failed lines=%0d white=%0d blue=%0d",
                     active_lines, seen_bar_white, seen_bar_blue);
            $finish(1);
        end
        $display("[TB_VGA] Color-bar frame PASS lines=%0d hsync_low=%0d vsync_low=%0d px=%0d",
                 active_lines, hsync_low, vsync_low, active_px);

        // 5. Switch to Text Mode (Page 0) & measure corner RGB444 pixels
        ahb_write(32'h1000_6000, 32'h0000_0000); // reset frame counter & counters cleanly
        ahb_write(32'h1000_6008, 32'h00F8_0000); // Page 0
        ahb_write(32'h1000_6000, 32'h0000_0001); // EN=1 (Text mode)

        x_px = 0; y_px = 0; prev_blank = 1'b0;
        corner00 = 24'd0; corner79_0 = 24'd0; corner0_29 = 24'd0; corner79_29 = 24'd0;
        while (y_px < 480) begin
            @(posedge clk);
            if (vga_blank_n) begin
                if (x_px == 0   && y_px == 0)   corner00    = {vga_r, vga_g, vga_b};
                if (x_px == 632 && y_px == 0)   corner79_0  = {vga_r, vga_g, vga_b};
                if (x_px == 0   && y_px == 464) corner0_29  = {vga_r, vga_g, vga_b};
                if (x_px == 632 && y_px == 464) corner79_29 = {vga_r, vga_g, vga_b};
                x_px = x_px + 1;
            end else if (prev_blank) begin
                x_px = 0;
                y_px = y_px + 1;
            end
            prev_blank = vga_blank_n;
        end
        ahb_read(32'h1000_6004, rd_val);
        $display("[TB_VGA] Text corners c00=%06x c79_0=%06x c0_29=%06x c79_29=%06x status=0x%08x",
                 corner00, corner79_0, corner0_29, corner79_29, rd_val);
        if (corner00    !== 24'hFF2233 ||
            corner79_0  !== 24'h44EE55 ||
            corner0_29  !== 24'h3377FF ||
            corner79_29 !== 24'hAABBCC ||
            rd_val[3]   !== 1'b0) begin
            $display("FAIL: Text corner pixels or DMA overrun mismatch!");
            $finish(1);
        end

        // 6. Test Double-Buffer Page Flip to Page 1 (0x00F8_4000)
        ahb_write(32'h1000_6008, 32'h00F8_4000);
        // Wait for next frame active start
        repeat (525 * 800) @(posedge clk);
        x_px = 0; y_px = 0; prev_blank = 1'b0; page1_c00 = 24'd0;
        while (y_px < 1) begin
            @(posedge clk);
            if (vga_blank_n) begin
                if (x_px == 0 && y_px == 0) page1_c00 = {vga_r, vga_g, vga_b};
                x_px = x_px + 1;
            end else if (prev_blank) begin
                x_px = 0;
                y_px = y_px + 1;
            end
            prev_blank = vga_blank_n;
        end
        if (page1_c00 !== 24'h99AA55) begin
            $display("FAIL: Page 1 flip corner mismatch got %06x expected 99aa55", page1_c00);
            $finish(1);
        end

        // 6b. Test 256x256 RGB565 Sprite (1x native @ x=24, y=80, Page 0 text underneath)
        dram[5 * 80 + 2]  = make_cell(12'h112, 12'hFFF, 1'b0, 7'h02); // left of sprite (x=16..23)
        dram[5 * 80 + 35] = make_cell(12'h334, 12'hABC, 1'b0, 7'h02); // right of sprite (x=280..287)
        ahb_write(32'h1000_6000, 32'h0000_0000);
        ahb_write(32'h1000_6008, 32'h00F8_0000); // Page 0
        ahb_write(32'h1000_6020, 32'h00FA_0000); // Sprite base 0x00FA_0000
        ahb_write(32'h1000_601C, (10'd80 << 16) | 10'd24);
        ahb_write(32'h1000_6018, 32'h0000_0001); // spr_en=1, spr_2x=0
        ahb_write(32'h1000_6000, 32'h0000_0001); // EN=1

        x_px = 0; y_px = 0; prev_blank = 1'b0;
        spr_tl = 0; spr_tr = 0; spr_bl = 0; spr_br = 0; spr_out_l = 0; spr_out_r = 0;
        while (y_px < 480) begin
            @(posedge clk);
            if (vga_blank_n) begin
                if (x_px == 23  && y_px == 80)  spr_out_l = {vga_r, vga_g, vga_b};
                if (x_px == 24  && y_px == 80)  spr_tl    = {vga_r, vga_g, vga_b};
                if (x_px == 279 && y_px == 80)  spr_tr    = {vga_r, vga_g, vga_b};
                if (x_px == 280 && y_px == 80)  spr_out_r = {vga_r, vga_g, vga_b};
                if (x_px == 24  && y_px == 335) spr_bl    = {vga_r, vga_g, vga_b};
                if (x_px == 279 && y_px == 335) spr_br    = {vga_r, vga_g, vga_b};
                x_px = x_px + 1;
            end else if (prev_blank) begin
                x_px = 0;
                y_px = y_px + 1;
            end
            prev_blank = vga_blank_n;
        end
        ahb_read(32'h1000_6004, rd_val);
        $display("[TB_VGA] Sprite 1x: tl=%06x tr=%06x bl=%06x br=%06x out_l=%06x out_r=%06x status=0x%08x",
                 spr_tl, spr_tr, spr_bl, spr_br, spr_out_l, spr_out_r, rd_val);
        if (spr_tl    !== rgb565_to_888(spr_px_val(16'd0)) ||
            spr_tr    !== rgb565_to_888(spr_px_val(16'd255)) ||
            spr_bl    !== rgb565_to_888(spr_px_val(16'd255 * 16'd256)) ||
            spr_br    !== rgb565_to_888(spr_px_val(16'd255 * 16'd256 + 16'd255)) ||
            spr_out_l !== 24'hFFFFFF ||
            spr_out_r !== 24'hAABBCC ||
            rd_val[3] !== 1'b0) begin
            $display("FAIL: Sprite 1x corners or overrun mismatch!");
            $finish(1);
        end

        // 6c. Test 128x128 2x scaled sprite (spr_en=1, spr_2x=1)
        ahb_write(32'h1000_6000, 32'h0000_0000);
        ahb_write(32'h1000_6018, 32'h0000_0003); // spr_en=1, spr_2x=1
        ahb_write(32'h1000_6000, 32'h0000_0001);
        x_px = 0; y_px = 0; prev_blank = 1'b0;
        spr_tl = 0; spr_tr = 0; spr_bl = 0; spr_br = 0;
        while (y_px < 480) begin
            @(posedge clk);
            if (vga_blank_n) begin
                if (x_px == 24  && y_px == 80)  spr_tl = {vga_r, vga_g, vga_b};
                if (x_px == 279 && y_px == 80)  spr_tr = {vga_r, vga_g, vga_b};
                if (x_px == 24  && y_px == 335) spr_bl = {vga_r, vga_g, vga_b};
                if (x_px == 279 && y_px == 335) spr_br = {vga_r, vga_g, vga_b};
                x_px = x_px + 1;
            end else if (prev_blank) begin
                x_px = 0;
                y_px = y_px + 1;
            end
            prev_blank = vga_blank_n;
        end
        ahb_read(32'h1000_6004, rd_val);
        $display("[TB_VGA] Sprite 2x: tl=%06x tr=%06x bl=%06x br=%06x status=0x%08x",
                 spr_tl, spr_tr, spr_bl, spr_br, rd_val);
        if (spr_tl    !== rgb565_to_888(spr_px_val(16'd0)) ||
            spr_tr    !== rgb565_to_888(spr_px_val(16'd127)) ||
            spr_bl    !== rgb565_to_888(spr_px_val(16'd127 * 16'd128)) ||
            spr_br    !== rgb565_to_888(spr_px_val(16'd127 * 16'd128 + 16'd127)) ||
            rd_val[3] !== 1'b0) begin
            $display("FAIL: Sprite 2x corners or overrun mismatch!");
            $finish(1);
        end

        // 6d. Test 256-entry RGB888 hardware palette (PAL_EN = 1)
        ahb_write(32'h1000_6400 + 8'h00 * 4, 32'h0005172B);
        ahb_write(32'h1000_6400 + 8'h01 * 4, 32'h00FFD24C);
        ahb_write(32'h1000_6400 + 8'h80 * 4, 32'h003A9BD5);
        ahb_write(32'h1000_6400 + 8'hFF * 4, 32'h00E14789);
        ahb_read(32'h1000_6400 + 8'h00 * 4, rd_val);
        if (rd_val !== 32'h0005172B) begin $display("FAIL: pal[0] got %08x", rd_val); $finish(1); end
        ahb_read(32'h1000_6400 + 8'h01 * 4, rd_val);
        if (rd_val !== 32'h00FFD24C) begin $display("FAIL: pal[1] got %08x", rd_val); $finish(1); end
        ahb_read(32'h1000_6400 + 8'h80 * 4, rd_val);
        if (rd_val !== 32'h003A9BD5) begin $display("FAIL: pal[128] got %08x", rd_val); $finish(1); end
        ahb_read(32'h1000_6400 + 8'hFF * 4, rd_val);
        if (rd_val !== 32'h00E14789) begin $display("FAIL: pal[255] got %08x", rd_val); $finish(1); end

        dram[0]       = make_cell(12'h000, 12'h001, 1'b0, 7'h01); // fg=1 -> #FFD24C
        dram[79]      = make_cell(12'h000, 12'h080, 1'b0, 7'h02); // fg=128 -> #3A9BD5
        dram[29 * 80] = make_cell(12'h001, 12'h000, 1'b0, 7'h02); // fg=0 -> #05172B
        dram[2399]    = make_cell(12'h0FF, 12'h001, 1'b1, 7'h02); // inv=1 -> bg=255 -> #E14789

        ahb_write(32'h1000_6000, 32'h0000_0000);
        ahb_write(32'h1000_6018, 32'h0000_0000); // spr_en=0
        ahb_write(32'h1000_6000, 32'h0000_0011); // EN=1 | PAL_EN=1

        x_px = 0; y_px = 0; prev_blank = 1'b0;
        corner00 = 24'd0; corner79_0 = 24'd0; corner0_29 = 24'd0; corner79_29 = 24'd0;
        while (y_px < 480) begin
            @(posedge clk);
            if (vga_blank_n) begin
                if (x_px == 0   && y_px == 0)   corner00    = {vga_r, vga_g, vga_b};
                if (x_px == 632 && y_px == 0)   corner79_0  = {vga_r, vga_g, vga_b};
                if (x_px == 0   && y_px == 464) corner0_29  = {vga_r, vga_g, vga_b};
                if (x_px == 632 && y_px == 464) corner79_29 = {vga_r, vga_g, vga_b};
                x_px = x_px + 1;
            end else if (prev_blank) begin
                x_px = 0;
                y_px = y_px + 1;
            end
            prev_blank = vga_blank_n;
        end
        ahb_read(32'h1000_6004, rd_val);
        $display("[TB_VGA] RGB888 pal256 corners c00=%06x c79_0=%06x c0_29=%06x c79_29=%06x status=0x%08x",
                 corner00, corner79_0, corner0_29, corner79_29, rd_val);
        if (corner00    !== 24'hFFD24C ||
            corner79_0  !== 24'h3A9BD5 ||
            corner0_29  !== 24'h05172B ||
            corner79_29 !== 24'hE14789 ||
            rd_val[3]   !== 1'b0) begin
            $display("FAIL: RGB888 palette corners or overrun mismatch!");
            $finish(1);
        end

        // 6e. Test hardware VU glyph render modes 0..3 (REG_VGA_VU_STYLE 0x1000_6024)
        ahb_write(32'h1000_7000 + 7'h08 * 16 + 0,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h08 * 16 + 4,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h0D * 16 + 0,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h0D * 16 + 4,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h21 * 16 + 0,  32'hFFFF_FFFF);
        ahb_write(32'h1000_7000 + 7'h21 * 16 + 4,  32'hFFFF_FFFF);

        ahb_write(32'h1000_6400 + 8'h00 * 4, 32'h0005172B);
        ahb_write(32'h1000_6400 + 8'h01 * 4, 32'h00112233);
        ahb_write(32'h1000_6400 + 8'h20 * 4, 32'h0022EE66);

        dram[0] = make_cell(12'h001, 12'h020, 1'b0, 7'h08); // VU bar 0x08
        dram[1] = make_cell(12'h001, 12'h020, 1'b0, 7'h0D); // Mirrored VU bar 0x0D
        dram[2] = make_cell(12'h001, 12'h020, 1'b0, 7'h21); // Non-VU solid glyph 0x21

        for (k = 0; k < 4; k = k + 1) begin
            ahb_write(32'h1000_6000, 32'h0000_0000);
            ahb_write(32'h1000_6024, k);
            ahb_read(32'h1000_6024, rd_val);
            if (rd_val !== k) begin
                $display("FAIL: REG_VGA_VU_STYLE readback %0d got %08x", k, rd_val);
                $finish(1);
            end
            ahb_write(32'h1000_6000, 32'h0000_0011); // EN=1 | PAL_EN=1

            x_px = 0; y_px = 0; prev_blank = 1'b0;
            while (y_px < 8) begin
                @(posedge clk);
                if (vga_blank_n) begin
                    if (k == 0) begin
                        if ((x_px == 0 || x_px == 1 || x_px == 8 || x_px == 16) && y_px == 0 &&
                            {vga_r, vga_g, vga_b} !== 24'h22EE66) begin
                            $display("FAIL: VU mode 0 px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                    end else if (k == 1 && y_px == 0) begin
                        if ((x_px == 0 || x_px == 3 || x_px == 4 || x_px == 7 || x_px == 8 || x_px == 11) &&
                            {vga_r, vga_g, vga_b} !== 24'h05172B) begin
                            $display("FAIL: VU mode 1 gap px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                        if ((x_px == 1 || x_px == 2 || x_px == 5 || x_px == 6 || x_px == 9 || x_px == 16) &&
                            {vga_r, vga_g, vga_b} !== 24'h22EE66) begin
                            $display("FAIL: VU mode 1 bar px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                    end else if (k == 2) begin
                        if (x_px == 1 && (y_px == 0 || y_px == 3 || y_px == 4 || y_px == 7) &&
                            {vga_r, vga_g, vga_b} !== 24'h05172B) begin
                            $display("FAIL: VU mode 2 row gap px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                        if (x_px == 0 && y_px == 5 && {vga_r, vga_g, vga_b} !== 24'h05172B) begin
                            $display("FAIL: VU mode 2 col gap px(0,5) got %06x", {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                        if (((x_px == 1 && y_px == 5) || (x_px == 16 && y_px == 0)) &&
                            {vga_r, vga_g, vga_b} !== 24'h22EE66) begin
                            $display("FAIL: VU mode 2 dot px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                    end else if (k == 3) begin
                        if (x_px == 0 && (y_px == 0 || y_px == 1 || y_px == 6 || y_px == 7) &&
                            {vga_r, vga_g, vga_b} !== 24'h05172B) begin
                            $display("FAIL: VU mode 3 gap px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                        if ((x_px == 0 && (y_px >= 2 && y_px <= 5)) &&
                            {vga_r, vga_g, vga_b} !== 24'h22EE66) begin
                            $display("FAIL: VU mode 3 stripe px(%0d,%0d) got %06x", x_px, y_px, {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                        if (x_px == 16 && y_px == 0 && {vga_r, vga_g, vga_b} !== 24'h22EE66) begin
                            $display("FAIL: VU mode 3 non-VU px(16,0) got %06x", {vga_r, vga_g, vga_b});
                            $finish(1);
                        end
                    end
                    x_px = x_px + 1;
                end else if (prev_blank) begin
                    x_px = 0;
                    y_px = y_px + 1;
                end
                prev_blank = vga_blank_n;
            end
        end
        ahb_write(32'h1000_6024, 32'd0);
        $display("[TB_VGA] VU glyph render modes 0..3 PASS");

        // 7. Disable back to headless sleep and verify zero outputs
        ahb_write(32'h1000_6000, 32'h0000_0000);
        repeat (4) @(posedge clk);
        if (vga_hsync !== 1'b0 || vga_vsync !== 1'b0 || vga_blank_n !== 1'b0) begin
            $display("FAIL: Disable did not return to sleep");
            $finish(1);
        end

        $display("ALL M7 VGA TEXT CONTROLLER RTL CHECKS PASSED");
        $finish(0);
    end

endmodule
