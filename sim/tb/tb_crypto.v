// SPDX-License-Identifier: GPL-3.0-or-later
// Icarus Verilog Testbench for crypto_accel (AES-128/256, NIST GCM + GHASH, RFC 8439 ChaCha20)

`timescale 1ns / 1ps

module tb_crypto;

    reg clk = 1'b0;
    always #20 clk = ~clk; // 25 MHz

    reg        rst_n = 1'b0;
    reg        hsel = 1'b0;
    reg [1:0]  htrans = 2'b00;
    reg        hwrite = 1'b0;
    reg [31:0] haddr = 32'd0;
    reg [31:0] hwdata = 32'd0;
    wire [31:0] hrdata, full_hrdata;
    wire       hreadyout, hresp, full_hreadyout, full_hresp;
    reg        use_full = 1'b0;

    crypto_accel dut (
        .clk       (clk),
        .rst_n     (rst_n),
        .hsel      (hsel && !use_full),
        .htrans    (htrans),
        .hwrite    (hwrite),
        .haddr     (haddr),
        .hwdata    (hwdata),
        .hready_in (1'b1),
        .hrdata    (hrdata),
        .hreadyout (hreadyout),
        .hresp     (hresp)
    );

    crypto_accel #(
        .ENABLE_AES_DEC (1),
        .ENABLE_CHACHA  (1)
    ) dut_full (
        .clk       (clk),
        .rst_n     (rst_n),
        .hsel      (hsel && use_full),
        .htrans    (htrans),
        .hwrite    (hwrite),
        .haddr     (haddr),
        .hwdata    (hwdata),
        .hready_in (1'b1),
        .hrdata    (full_hrdata),
        .hreadyout (full_hreadyout),
        .hresp     (full_hresp)
    );

    task ahb_write;
        input [31:0] addr;
        input [31:0] data;
        begin
            @(posedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b1;
            haddr  <= addr;
            @(posedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            hwdata <= data;
            @(posedge clk);
        end
    endtask

    task ahb_read;
        input  [31:0] addr;
        output [31:0] data;
        begin
            @(posedge clk);
            hsel   <= 1'b1;
            htrans <= 2'b10;
            hwrite <= 1'b0;
            haddr  <= addr;
            @(posedge clk);
            hsel   <= 1'b0;
            htrans <= 2'b00;
            @(negedge clk);
            data = use_full ? full_hrdata : hrdata;
        end
    endtask

    task wait_aes_ready;
        reg [31:0] st;
        begin
            st = 32'd0;
            while ((st & 32'h1) == 0)
                ahb_read(32'h1000_8014, st);
        end
    endtask

    task wait_ghash_ready;
        reg [31:0] st;
        begin
            st = 32'd0;
            while ((st & 32'h1) == 0)
                ahb_read(32'h1000_8084, st);
        end
    endtask

    task wait_chacha_ready;
        reg [31:0] st;
        begin
            st = 32'd0;
            while ((st & 32'h1) == 0)
                ahb_read(32'h1000_8104, st);
        end
    endtask

    initial begin
        #2000000;
        $display("FAIL: tb_crypto watchdog timeout");
        $fatal(1);
    end

    reg [31:0] r0, r1, r2, r3;
    reg [31:0] h0, h1, h2, h3;
    reg [31:0] j0, j1, j2, j3;
    reg [31:0] y_save [0:3];
    reg [31:0] ct_b0 [0:3], ct_b1 [0:3];

    initial begin
        repeat (4) @(posedge clk);
        rst_n = 1'b1;
        repeat (2) @(posedge clk);

        // 0. Check default compact CRYPTO_ID & CRYPTO_CAP (AES_ENC + GHASH)
        use_full = 1'b0;
        ahb_read(32'h1000_8000, r0);
        if (r0 !== 32'h5054_4352) begin
            $display("FAIL: CRYPTO_ID=0x%08x", r0);
            $fatal(1);
        end
        ahb_read(32'h1000_8004, r0);
        if (r0 !== 32'h0000_0003) begin
            $display("FAIL: compact CRYPTO_CAP=0x%08x", r0);
            $fatal(1);
        end

        // 1. AES-128 & AES-256 Encrypt + Full AES-128-GCM on compact default DUT
        ahb_write(32'h1000_8020, 32'h00010203);
        ahb_write(32'h1000_8024, 32'h04050607);
        ahb_write(32'h1000_8028, 32'h08090a0b);
        ahb_write(32'h1000_802C, 32'h0c0d0e0f);
        ahb_write(32'h1000_8010, 32'h5); // INIT + ENCDEC=1, KEYLEN=0 (128b)
        wait_aes_ready();

        ahb_write(32'h1000_8040, 32'h00112233);
        ahb_write(32'h1000_8044, 32'h44556677);
        ahb_write(32'h1000_8048, 32'h8899aabb);
        ahb_write(32'h1000_804C, 32'hccddeeff);
        ahb_write(32'h1000_8010, 32'h6); // NEXT + ENCDEC=1
        wait_aes_ready();
        ahb_read(32'h1000_8050, r0); ahb_read(32'h1000_8054, r1);
        ahb_read(32'h1000_8058, r2); ahb_read(32'h1000_805C, r3);
        if (r0 !== 32'h69c4e0d8 || r1 !== 32'h6a7b0430 ||
            r2 !== 32'hd8cdb780 || r3 !== 32'h70b4c55a) begin
            $display("FAIL: AES-128 enc got %08x %08x %08x %08x", r0, r1, r2, r3);
            $fatal(1);
        end

        // 2. NIST FIPS-197 Appendix C.3: AES-256 Encrypt & Decrypt
        ahb_write(32'h1000_8020, 32'h00010203); ahb_write(32'h1000_8024, 32'h04050607);
        ahb_write(32'h1000_8028, 32'h08090a0b); ahb_write(32'h1000_802C, 32'h0c0d0e0f);
        ahb_write(32'h1000_8030, 32'h10111213); ahb_write(32'h1000_8034, 32'h14151617);
        ahb_write(32'h1000_8038, 32'h18191a1b); ahb_write(32'h1000_803C, 32'h1c1d1e1f);
        ahb_write(32'h1000_8010, 32'hD); // INIT + ENCDEC=1 + KEYLEN=1 (256b)
        wait_aes_ready();
        ahb_write(32'h1000_8040, 32'h00112233); ahb_write(32'h1000_8044, 32'h44556677);
        ahb_write(32'h1000_8048, 32'h8899aabb); ahb_write(32'h1000_804C, 32'hccddeeff);
        ahb_write(32'h1000_8010, 32'hE); // NEXT + ENCDEC=1 + KEYLEN=1
        wait_aes_ready();
        ahb_read(32'h1000_8050, r0); ahb_read(32'h1000_8054, r1);
        ahb_read(32'h1000_8058, r2); ahb_read(32'h1000_805C, r3);
        if (r0 !== 32'h8ea2b7ca || r1 !== 32'h516745bf ||
            r2 !== 32'heafc4990 || r3 !== 32'h4b496089) begin
            $display("FAIL: AES-256 enc got %08x %08x %08x %08x", r0, r1, r2, r3);
            $fatal(1);
        end

        // 3. Full AES-128-GCM End-to-End (H + J0 + GCTR + GHASH + LOAD_Y context restore)
        ahb_write(32'h1000_8020, 32'hfeffe992); ahb_write(32'h1000_8024, 32'h8665731c);
        ahb_write(32'h1000_8028, 32'h6d6a8f94); ahb_write(32'h1000_802C, 32'h67308308);
        ahb_write(32'h1000_8010, 32'h5);
        wait_aes_ready();

        // H = AES(0)
        ahb_write(32'h1000_8040, 32'd0); ahb_write(32'h1000_8044, 32'd0);
        ahb_write(32'h1000_8048, 32'd0); ahb_write(32'h1000_804C, 32'd0);
        ahb_write(32'h1000_8010, 32'h6); wait_aes_ready();
        ahb_read(32'h1000_8050, h0); ahb_read(32'h1000_8054, h1);
        ahb_read(32'h1000_8058, h2); ahb_read(32'h1000_805C, h3);

        // E(K, J0) with IV=cafebabefacedbaddecaf888 ctr=1
        ahb_write(32'h1000_8040, 32'hcafebabe); ahb_write(32'h1000_8044, 32'hfacedbad);
        ahb_write(32'h1000_8048, 32'hdecaf888); ahb_write(32'h1000_804C, 32'h00000001);
        ahb_write(32'h1000_8010, 32'h6); wait_aes_ready();
        ahb_read(32'h1000_8050, j0); ahb_read(32'h1000_8054, j1);
        ahb_read(32'h1000_8058, j2); ahb_read(32'h1000_805C, j3);

        // CT[0] = PT[0] ^ AES(IV||2)
        ahb_write(32'h1000_804C, 32'h00000002);
        ahb_write(32'h1000_8010, 32'h6); wait_aes_ready();
        ahb_read(32'h1000_8050, r0); ahb_read(32'h1000_8054, r1);
        ahb_read(32'h1000_8058, r2); ahb_read(32'h1000_805C, r3);
        ct_b0[0] = r0 ^ 32'hd9313225; ct_b0[1] = r1 ^ 32'hf88406e5;
        ct_b0[2] = r2 ^ 32'ha55909c5; ct_b0[3] = r3 ^ 32'haff5269a;

        // CT[1] = PT[1] ^ AES(IV||3)
        ahb_write(32'h1000_804C, 32'h00000003);
        ahb_write(32'h1000_8010, 32'h6); wait_aes_ready();
        ahb_read(32'h1000_8050, r0); ahb_read(32'h1000_8054, r1);
        ahb_read(32'h1000_8058, r2); ahb_read(32'h1000_805C, r3);
        ct_b1[0] = r0 ^ 32'h86a7a953; ct_b1[1] = r1 ^ 32'h1534f7da;
        ct_b1[2] = r2 ^ 32'h2e4c303d; ct_b1[3] = r3 ^ 32'h8a318a72;
        if (ct_b0[0] !== 32'h42831ec2 || ct_b1[3] !== 32'h29aca12e) begin
            $display("FAIL: GCM CT mismatch %08x %08x", ct_b0[0], ct_b1[3]);
            $fatal(1);
        end

        // Feed AAD + CT[0] -> save Y -> clobber Y -> restore Y -> CT[1] + Len -> check TAG
        ahb_write(32'h1000_8090, h0); ahb_write(32'h1000_8094, h1);
        ahb_write(32'h1000_8098, h2); ahb_write(32'h1000_809C, h3);
        ahb_write(32'h1000_8080, 32'h1); // CLEAR_Y

        ahb_write(32'h1000_80A0, 32'hfeedface); ahb_write(32'h1000_80A4, 32'hdeadbeef);
        ahb_write(32'h1000_80A8, 32'hfeedface); ahb_write(32'h1000_80AC, 32'hdeadbeef);
        ahb_write(32'h1000_8080, 32'h2); wait_ghash_ready();

        ahb_write(32'h1000_80A0, ct_b0[0]); ahb_write(32'h1000_80A4, ct_b0[1]);
        ahb_write(32'h1000_80A8, ct_b0[2]); ahb_write(32'h1000_80AC, ct_b0[3]);
        ahb_write(32'h1000_8080, 32'h2); wait_ghash_ready();

        // Save Y, clear, then restore Y via Y0..Y3
        ahb_read(32'h1000_80B0, y_save[0]); ahb_read(32'h1000_80B4, y_save[1]);
        ahb_read(32'h1000_80B8, y_save[2]); ahb_read(32'h1000_80BC, y_save[3]);
        ahb_write(32'h1000_8080, 32'h1);
        ahb_write(32'h1000_80B0, y_save[0]); ahb_write(32'h1000_80B4, y_save[1]);
        ahb_write(32'h1000_80B8, y_save[2]); ahb_write(32'h1000_80BC, y_save[3]);

        ahb_write(32'h1000_80A0, ct_b1[0]); ahb_write(32'h1000_80A4, ct_b1[1]);
        ahb_write(32'h1000_80A8, ct_b1[2]); ahb_write(32'h1000_80AC, ct_b1[3]);
        ahb_write(32'h1000_8080, 32'h2); wait_ghash_ready();

        ahb_write(32'h1000_80A0, 32'd0); ahb_write(32'h1000_80A4, 32'd128);
        ahb_write(32'h1000_80A8, 32'd0); ahb_write(32'h1000_80AC, 32'd256);
        ahb_write(32'h1000_8080, 32'h2); wait_ghash_ready();

        ahb_read(32'h1000_80B0, r0); ahb_read(32'h1000_80B4, r1);
        ahb_read(32'h1000_80B8, r2); ahb_read(32'h1000_80BC, r3);
        r0 = r0 ^ j0; r1 = r1 ^ j1; r2 = r2 ^ j2; r3 = r3 ^ j3;
        if (r0 !== 32'h54e45ad0 || r1 !== 32'habf971df ||
            r2 !== 32'h296870d3 || r3 !== 32'h7419759a) begin
            $display("FAIL: GCM tag got %08x %08x %08x %08x", r0, r1, r2, r3);
            $fatal(1);
        end

        // 4. Optional full DUT (ENABLE_AES_DEC=1, ENABLE_CHACHA=1): AES-128 Dec & RFC 8439 ChaCha20
        use_full = 1'b1;
        ahb_read(32'h1000_8004, r0);
        if (r0 !== 32'h0000_000F) begin
            $display("FAIL: full CRYPTO_CAP=0x%08x", r0);
            $fatal(1);
        end
        ahb_write(32'h1000_8020, 32'h00010203); ahb_write(32'h1000_8024, 32'h04050607);
        ahb_write(32'h1000_8028, 32'h08090a0b); ahb_write(32'h1000_802C, 32'h0c0d0e0f);
        ahb_write(32'h1000_8010, 32'h1); // INIT dec
        wait_aes_ready();
        ahb_write(32'h1000_8040, 32'h69c4e0d8); ahb_write(32'h1000_8044, 32'h6a7b0430);
        ahb_write(32'h1000_8048, 32'hd8cdb780); ahb_write(32'h1000_804C, 32'h70b4c55a);
        ahb_write(32'h1000_8010, 32'h2); // NEXT + ENCDEC=0
        wait_aes_ready();
        ahb_read(32'h1000_8050, r0); ahb_read(32'h1000_8054, r1);
        ahb_read(32'h1000_8058, r2); ahb_read(32'h1000_805C, r3);
        if (r0 !== 32'h00112233 || r1 !== 32'h44556677 ||
            r2 !== 32'h8899aabb || r3 !== 32'hccddeeff) begin
            $display("FAIL: AES-128 dec got %08x %08x %08x %08x", r0, r1, r2, r3);
            $fatal(1);
        end

        // RFC 8439 Section 2.3.2 ChaCha20 Block Test
        ahb_write(32'h1000_8110, 32'h03020100); ahb_write(32'h1000_8114, 32'h07060504);
        ahb_write(32'h1000_8118, 32'h0b0a0908); ahb_write(32'h1000_811C, 32'h0f0e0d0c);
        ahb_write(32'h1000_8120, 32'h13121110); ahb_write(32'h1000_8124, 32'h17161514);
        ahb_write(32'h1000_8128, 32'h1b1a1918); ahb_write(32'h1000_812C, 32'h1f1e1d1c);
        ahb_write(32'h1000_8130, 32'h09000000);
        ahb_write(32'h1000_8134, 32'h4a000000);
        ahb_write(32'h1000_8138, 32'h00000000);
        ahb_write(32'h1000_813C, 32'd1);
        ahb_write(32'h1000_8100, (5'd20 << 3) | 32'h1); // INIT 20 rounds
        wait_chacha_ready();

        ahb_read(32'h1000_8140, r0); ahb_read(32'h1000_8144, r1);
        ahb_read(32'h1000_8178, r2); ahb_read(32'h1000_817C, r3);
        if (r0 !== 32'he4e7f110 || r1 !== 32'h15593bd1 ||
            r2 !== 32'he883d0cb || r3 !== 32'h4e3c50a2) begin
            $display("FAIL: RFC 8439 ChaCha20 got %08x %08x ... %08x %08x", r0, r1, r2, r3);
            $fatal(1);
        end

        // Verify CHACHA NEXT advances ctr from 1 -> 2 matching direct INIT ctr=2
        ahb_write(32'h1000_8100, (5'd20 << 3) | 32'h2); // NEXT
        wait_chacha_ready();
        ahb_read(32'h1000_8140, r0); ahb_read(32'h1000_817C, r1);
        ahb_write(32'h1000_813C, 32'd2);
        ahb_write(32'h1000_8100, (5'd20 << 3) | 32'h1); // INIT ctr=2
        wait_chacha_ready();
        ahb_read(32'h1000_8140, r2); ahb_read(32'h1000_817C, r3);
        if (r0 !== r2 || r1 !== r3) begin
            $display("FAIL: ChaCha20 NEXT ctr=2 mismatch %08x!=%08x %08x!=%08x", r0, r2, r1, r3);
            $fatal(1);
        end

        $display("PASS: tb_crypto verified AES-128, AES-256, NIST AES-128-GCM (GCTR+GHASH), and RFC 8439 ChaCha20.");
        $finish;
    end

endmodule
