// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room 10/100 MII Ethernet MAC + MDIO + Dual-Port BRAM Rings (0x1000_5000)
// 4 x 2 KB RX Ring + 2 x 2 KB TX Ring (6 x RAMB16_S9_S36), Hardware CRC-32, Async Gray CDC

`timescale 1ns / 1ps

module eth_mac (
    input  wire        clk,        // 25 MHz SoC bus clock
    input  wire        rst_n,

    // AHB-Lite Slave (4 KB @ 0x1000_5000)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    output wire        eth_irq,

    // Micrel KSZ8721BL MII & MDIO Pads
    inout  wire        eth_mdio,
    output wire        eth_mdc,
    input  wire [3:0]  eth_rxd,
    input  wire        eth_rxdv,
    input  wire        eth_rxc,
    input  wire        eth_rxer,
    output wire        eth_txer,
    input  wire        eth_txc,
    output wire        eth_txen,
    output wire [3:0]  eth_txd,
    input  wire        eth_col,
    input  wire        eth_crs,
    input  wire        eth_int_n,
    input  wire        eth_link
`ifdef VERILATOR
    ,
    input  wire        sim_mdio_i,
    output wire        sim_mdio_o,
    output wire        sim_mdio_oe
`endif
);

    localparam [31:0] CRC_RESIDUE = 32'hDEBB20E3;

    assign hreadyout = 1'b1;
    assign hresp     = 1'b0;
    assign eth_txer  = 1'b0;

    // -------------------------------------------------------------------------
    // MII Clock Buffers & MDIO Tristate Pad Buffer
    // -------------------------------------------------------------------------
    wire rx_clk;
    wire tx_clk;
    wire mdio_o;
    wire mdio_oe;
    wire mdio_i;

`ifdef SIMULATION
    assign rx_clk   = eth_rxc;
    assign tx_clk   = eth_txc;
`ifdef VERILATOR
    assign eth_mdio    = 1'b0;
    assign sim_mdio_o  = mdio_o;
    assign sim_mdio_oe = mdio_oe;
    assign mdio_i      = sim_mdio_i;
`else
    assign eth_mdio = mdio_oe ? mdio_o : 1'bz;
    assign mdio_i   = eth_mdio;
`endif
`else
    wire rxc_ibuf;
    wire txc_ibuf;
    IBUF u_ibuf_rxc (.I(eth_rxc), .O(rxc_ibuf));
    BUFG u_bufg_rxc (.I(rxc_ibuf), .O(rx_clk));
    IBUF u_ibuf_txc (.I(eth_txc), .O(txc_ibuf));
    BUFG u_bufg_txc (.I(txc_ibuf), .O(tx_clk));

    IOBUF u_iobuf_mdio (
        .I  (mdio_o),
        .O  (mdio_i),
        .T  (!mdio_oe),
        .IO (eth_mdio)
    );
`endif

    // -------------------------------------------------------------------------
    // Helper Functions for 3-bit and 2-bit Gray Codes
    // -------------------------------------------------------------------------
    function [2:0] bin2gray3;
        input [2:0] b;
        begin
            bin2gray3 = b ^ {1'b0, b[2:1]};
        end
    endfunction

    function [2:0] gray2bin3;
        input [2:0] g;
        begin
            gray2bin3 = {g[2], g[2] ^ g[1], g[2] ^ g[1] ^ g[0]};
        end
    endfunction

    function [1:0] bin2gray2;
        input [1:0] b;
        begin
            bin2gray2 = {b[1], b[1] ^ b[0]};
        end
    endfunction

    function [1:0] gray2bin2;
        input [1:0] g;
        begin
            gray2bin2 = {g[1], g[1] ^ g[0]};
        end
    endfunction

    // -------------------------------------------------------------------------
    // Control, Status & MDIO Registers (clk_25 Domain)
    // -------------------------------------------------------------------------
    reg        ctrl_rx_en    = 1'b0;
    reg        ctrl_tx_en    = 1'b0;
    reg        ctrl_irq_rx   = 1'b0;
    reg        ctrl_irq_tx   = 1'b0;
    reg [4:0]  soft_rst_cnt  = 5'd0;
    wire       soft_rst_req  = (soft_rst_cnt != 5'd0);
    wire       mac_rst_n     = rst_n && !soft_rst_req;

    reg        mdio_start    = 1'b0;
    reg        mdio_rw_r     = 1'b0;
    reg [4:0]  mdio_phy_r    = 5'd0;
    reg [4:0]  mdio_reg_r    = 5'd0;
    reg [15:0] mdio_wdata_r  = 16'd0;
    wire       mdio_busy;
    wire       mdio_busy_eff = mdio_busy || mdio_start;
    wire [15:0] mdio_rdata;

    eth_mdio u_mdio (
        .clk      (clk),
        .rst_n    (rst_n),
        .start    (mdio_start),
        .rw       (mdio_rw_r),
        .phy_addr (mdio_phy_r),
        .reg_addr (mdio_reg_r),
        .wdata    (mdio_wdata_r),
        .busy     (mdio_busy),
        .rdata    (mdio_rdata),
        .mdc      (eth_mdc),
        .mdio_o   (mdio_o),
        .mdio_oe  (mdio_oe),
        .mdio_i   (mdio_i)
    );

    // Status input synchronizers (clk_25)
    reg [1:0] phy_link_sync = 2'b00;
    reg [1:0] phy_intn_sync = 2'b11;

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            phy_link_sync <= 2'b00;
            phy_intn_sync <= 2'b11;
        end else begin
            phy_link_sync <= {phy_link_sync[0], eth_link};
            phy_intn_sync <= {phy_intn_sync[0], eth_int_n};
        end
    end

    // Reset synchronizers into rx_clk & tx_clk domains (held >= 20 clk_25 = 800 ns)
    (* ASYNC_REG = "TRUE" *) reg [1:0] rx_rst_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] tx_rst_sync = 2'b00;
    always @(posedge rx_clk or negedge mac_rst_n) begin
        if (!mac_rst_n) rx_rst_sync <= 2'b00;
        else            rx_rst_sync <= {rx_rst_sync[0], 1'b1};
    end
    always @(posedge tx_clk or negedge mac_rst_n) begin
        if (!mac_rst_n) tx_rst_sync <= 2'b00;
        else            tx_rst_sync <= {tx_rst_sync[0], 1'b1};
    end
    wire rx_rst_n = rx_rst_sync[1];
    wire tx_rst_n = tx_rst_sync[1];

    // Control enable synchronizers
    (* ASYNC_REG = "TRUE" *) reg [1:0] rx_en_sync = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] tx_en_sync = 2'b00;
    always @(posedge rx_clk or negedge rx_rst_n) begin
        if (!rx_rst_n) rx_en_sync <= 2'b00;
        else           rx_en_sync <= {rx_en_sync[0], ctrl_rx_en};
    end
    always @(posedge tx_clk or negedge tx_rst_n) begin
        if (!tx_rst_n) tx_en_sync <= 2'b00;
        else           tx_en_sync <= {tx_en_sync[0], ctrl_tx_en};
    end

    // -------------------------------------------------------------------------
    // RX Ring (4 x 2 KB BRAMs, rx_clk write byte -> clk_25 read 32-bit word)
    // -------------------------------------------------------------------------
    reg [2:0]  rx_wr_ptr_rx     = 3'd0;
    reg [2:0]  rx_wr_gray_rx    = 3'd0;
    reg [2:0]  rx_rd_ptr_sys    = 3'd0;
    reg [2:0]  rx_rd_gray_sys   = 3'd0;
    (* ASYNC_REG = "TRUE" *) reg [2:0] rx_rd_gray_s1 = 3'd0, rx_rd_gray_s2 = 3'd0;
    (* ASYNC_REG = "TRUE" *) reg [2:0] rx_wr_gray_s1 = 3'd0, rx_wr_gray_s2 = 3'd0;

    wire [2:0] rx_rd_ptr_rx     = gray2bin3(rx_rd_gray_s2);
    wire [2:0] rx_wr_ptr_sys    = gray2bin3(rx_wr_gray_s2);

    wire       rx_full_rx       = (rx_wr_ptr_rx[2] != rx_rd_ptr_rx[2]) &&
                                  (rx_wr_ptr_rx[1:0] == rx_rd_ptr_rx[1:0]);
    wire [2:0] rx_fill_cnt_sys  = rx_wr_ptr_sys - rx_rd_ptr_sys;
    wire       rx_avail_sys     = (rx_wr_ptr_sys != rx_rd_ptr_sys);
    wire       rx_full_sys      = (rx_wr_ptr_sys[2] != rx_rd_ptr_sys[2]) &&
                                  (rx_wr_ptr_sys[1:0] == rx_rd_ptr_sys[1:0]);

    reg [10:0] rx_slot_len [0:3];
    initial begin
        rx_slot_len[0] = 11'd0; rx_slot_len[1] = 11'd0;
        rx_slot_len[2] = 11'd0; rx_slot_len[3] = 11'd0;
    end

    // RX MII Engine (rx_clk)
    (* IOB = "TRUE" *) reg [3:0] mii_rxd_r  = 4'd0;
    (* IOB = "TRUE" *) reg       mii_rxdv_r = 1'b0;
    (* IOB = "TRUE" *) reg       mii_rxer_r = 1'b0;

    localparam [1:0]
        RX_IDLE = 2'd0,
        RX_DATA = 2'd1,
        RX_DROP = 2'd2;

    reg [1:0]  rx_state      = RX_IDLE;
    reg        rx_hi_nib     = 1'b0;
    reg [3:0]  rx_lo_nib     = 4'd0;
    reg [10:0] rx_byte_cnt   = 11'd0;
    reg        rx_err_flag   = 1'b0;
    reg [31:0] rx_crc_reg    = 32'hFFFF_FFFF;
    wire [31:0] rx_crc_next;
    reg        rx_we_pulse   = 1'b0;
    reg [10:0] rx_we_addr    = 11'd0;
    reg [7:0]  rx_we_data    = 8'd0;

    reg        rx_ok_tog_rx  = 1'b0;
    reg        rx_drop_tog_rx = 1'b0;

    eth_crc32 u_rx_crc (
        .crc_in  (rx_crc_reg),
        .nib_in  (mii_rxd_r),
        .crc_out (rx_crc_next)
    );

    always @(posedge rx_clk or negedge rx_rst_n) begin
        if (!rx_rst_n) begin
            mii_rxd_r      <= 4'd0;
            mii_rxdv_r     <= 1'b0;
            mii_rxer_r     <= 1'b0;
            rx_state       <= RX_IDLE;
            rx_hi_nib      <= 1'b0;
            rx_lo_nib      <= 4'd0;
            rx_byte_cnt    <= 11'd0;
            rx_err_flag    <= 1'b0;
            rx_crc_reg     <= 32'hFFFF_FFFF;
            rx_we_pulse    <= 1'b0;
            rx_we_addr     <= 11'd0;
            rx_we_data     <= 8'd0;
            rx_wr_ptr_rx   <= 3'd0;
            rx_wr_gray_rx  <= 3'd0;
            rx_rd_gray_s1  <= 3'd0;
            rx_rd_gray_s2  <= 3'd0;
            rx_ok_tog_rx   <= 1'b0;
            rx_drop_tog_rx <= 1'b0;
        end else begin
            rx_rd_gray_s1 <= rx_rd_gray_sys;
            rx_rd_gray_s2 <= rx_rd_gray_s1;
            mii_rxd_r     <= eth_rxd;
            mii_rxdv_r    <= eth_rxdv;
            mii_rxer_r    <= eth_rxer;
            rx_we_pulse   <= 1'b0;

            case (rx_state)
                RX_IDLE: begin
                    if (rx_en_sync[1] && mii_rxdv_r) begin
                        if (mii_rxer_r) begin
                            rx_state <= RX_DROP;
                        end else if (mii_rxd_r == 4'hD) begin
                            if (rx_full_rx) begin
                                rx_state <= RX_DROP;
                            end else begin
                                rx_state    <= RX_DATA;
                                rx_hi_nib   <= 1'b0;
                                rx_byte_cnt <= 11'd0;
                                rx_err_flag <= 1'b0;
                                rx_crc_reg  <= 32'hFFFF_FFFF;
                            end
                        end
                    end
                end

                RX_DATA: begin
                    if (!mii_rxdv_r) begin
                        // Frame end: check min/max length, no rxer, odd nibble, valid FCS
                        if (!rx_err_flag && !rx_hi_nib &&
                            (rx_byte_cnt >= 11'd64) && (rx_byte_cnt <= 11'd1540) &&
                            (rx_crc_reg == CRC_RESIDUE)) begin
                            rx_slot_len[rx_wr_ptr_rx[1:0]] <= rx_byte_cnt - 11'd4;
                            rx_wr_ptr_rx  <= rx_wr_ptr_rx + 3'd1;
                            rx_wr_gray_rx <= bin2gray3(rx_wr_ptr_rx + 3'd1);
                            rx_ok_tog_rx  <= ~rx_ok_tog_rx;
                        end else begin
                            rx_drop_tog_rx <= ~rx_drop_tog_rx;
                        end
                        rx_state <= RX_IDLE;
                    end else begin
                        if (mii_rxer_r)
                            rx_err_flag <= 1'b1;
                        rx_crc_reg <= rx_crc_next;
                        if (!rx_hi_nib) begin
                            rx_lo_nib <= mii_rxd_r;
                            rx_hi_nib <= 1'b1;
                        end else begin
                            rx_hi_nib <= 1'b0;
                            if (rx_byte_cnt < 11'd1540) begin
                                rx_we_pulse <= 1'b1;
                                rx_we_addr  <= rx_byte_cnt;
                                rx_we_data  <= {mii_rxd_r, rx_lo_nib};
                                rx_byte_cnt <= rx_byte_cnt + 11'd1;
                            end else begin
                                rx_err_flag <= 1'b1;
                            end
                        end
                    end
                end

                RX_DROP: begin
                    if (!mii_rxdv_r) begin
                        rx_drop_tog_rx <= ~rx_drop_tog_rx;
                        rx_state       <= RX_IDLE;
                    end
                end

                default: rx_state <= RX_IDLE;
            endcase
        end
    end

    // Instantiate 4 x 2 KB RX Dual-Port BRAMs
    wire [8:0]  cpu_buf_waddr = (hsel && htrans[1] && hready_in) ? haddr[10:2] : 9'd0;
    wire [31:0] rx_slot_dout [0:3];
    genvar r;
    generate
        for (r = 0; r < 4; r = r + 1) begin : gen_rx_bram
            localparam [1:0] R_IDX = r;
            wire       rx_slot_we = rx_we_pulse && (rx_wr_ptr_rx[1:0] == R_IDX);
            wire [7:0] rx_doa_unused;
            dp_bram_8x32 u_rx_bram (
                .clk_a  (rx_clk),
                .en_a   (rx_slot_we),
                .we_a   (rx_slot_we),
                .addr_a (rx_we_addr),
                .din_a  (rx_we_data),
                .dout_a (rx_doa_unused),
                .clk_b  (clk),
                .en_b   (1'b1),
                .we_b   (1'b0),
                .addr_b (cpu_buf_waddr),
                .din_b  (32'd0),
                .dout_b (rx_slot_dout[r])
            );
        end
    endgenerate

    // -------------------------------------------------------------------------
    // TX Ring (2 x 2 KB BRAMs, clk_25 write 32-bit word -> tx_clk read byte)
    // -------------------------------------------------------------------------
    reg [1:0]  tx_wr_ptr_sys    = 2'd0;
    reg [1:0]  tx_wr_gray_sys   = 2'd0;
    reg [1:0]  tx_rd_ptr_tx     = 2'd0;
    reg [1:0]  tx_rd_gray_tx    = 2'd0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] tx_wr_gray_s1 = 2'd0, tx_wr_gray_s2 = 2'd0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] tx_rd_gray_s1 = 2'd0, tx_rd_gray_s2 = 2'd0;

    wire [1:0] tx_wr_ptr_tx     = gray2bin2(tx_wr_gray_s2);
    wire [1:0] tx_rd_ptr_sys    = gray2bin2(tx_rd_gray_s2);

    wire       tx_ready_sys     = !((tx_wr_ptr_sys[1] != tx_rd_ptr_sys[1]) &&
                                    (tx_wr_ptr_sys[0] == tx_rd_ptr_sys[0]));
    wire       tx_busy_sys      = (tx_wr_ptr_sys != tx_rd_ptr_sys);
    wire [1:0] tx_fill_cnt_sys  = tx_wr_ptr_sys - tx_rd_ptr_sys;

    reg [10:0] tx_slot_len [0:1];
    initial begin
        tx_slot_len[0] = 11'd0;
        tx_slot_len[1] = 11'd0;
    end

    // TX MII Engine (tx_clk)
    localparam [2:0]
        TX_IDLE = 3'd0,
        TX_PRE  = 3'd1,
        TX_DATA = 3'd2,
        TX_FCS  = 3'd3,
        TX_IFG  = 3'd4;

    reg [2:0]  tx_state      = TX_IDLE;
    reg [4:0]  tx_cnt        = 5'd0;
    reg [10:0] tx_len        = 11'd0;
    reg [10:0] tx_pad_len    = 11'd0;
    reg [10:0] tx_byte_idx   = 11'd0;
    reg        tx_hi_nib     = 1'b0;
    reg [7:0]  tx_cur_byte   = 8'd0;
    reg [31:0] tx_crc_reg    = 32'hFFFF_FFFF;
    reg [31:0] tx_fcs_shift  = 32'd0;
    wire [31:0] tx_crc_next;
    reg        tx_done_tog_tx = 1'b0;

    (* IOB = "TRUE" *) reg       mii_txen_r = 1'b0;
    (* IOB = "TRUE" *) reg [3:0] mii_txd_r  = 4'd0;
    assign eth_txen = mii_txen_r;
    assign eth_txd  = mii_txd_r;

    wire [7:0]  tx_slot_doa [0:1];
    reg  [10:0] tx_bram_addr_a = 11'd0;
    wire [7:0]  tx_bram_dout_a = tx_slot_doa[tx_rd_ptr_tx[0]];
    wire [7:0]  tx_next_byte   = (tx_byte_idx < tx_len) ? tx_bram_dout_a : 8'h00;
    wire [3:0]  tx_crc_nib     = tx_hi_nib ? tx_cur_byte[7:4] : tx_next_byte[3:0];

    eth_crc32 u_tx_crc (
        .crc_in  (tx_crc_reg),
        .nib_in  (tx_crc_nib),
        .crc_out (tx_crc_next)
    );

    always @(posedge tx_clk or negedge tx_rst_n) begin
        if (!tx_rst_n) begin
            tx_state       <= TX_IDLE;
            tx_cnt         <= 5'd0;
            tx_len         <= 11'd0;
            tx_pad_len     <= 11'd0;
            tx_byte_idx    <= 11'd0;
            tx_hi_nib      <= 1'b0;
            tx_cur_byte    <= 8'd0;
            tx_crc_reg     <= 32'hFFFF_FFFF;
            tx_fcs_shift   <= 32'd0;
            tx_bram_addr_a <= 11'd0;
            tx_rd_ptr_tx   <= 2'd0;
            tx_rd_gray_tx  <= 2'd0;
            tx_wr_gray_s1  <= 2'd0;
            tx_wr_gray_s2  <= 2'd0;
            tx_done_tog_tx <= 1'b0;
            mii_txen_r     <= 1'b0;
            mii_txd_r      <= 4'd0;
        end else begin
            tx_wr_gray_s1 <= tx_wr_gray_sys;
            tx_wr_gray_s2 <= tx_wr_gray_s1;

            case (tx_state)
                TX_IDLE: begin
                    mii_txen_r     <= 1'b0;
                    mii_txd_r      <= 4'd0;
                    tx_bram_addr_a <= 11'd0;
                    if (tx_en_sync[1] && (tx_wr_ptr_tx != tx_rd_ptr_tx)) begin
                        tx_len      <= tx_slot_len[tx_rd_ptr_tx[0]];
                        tx_pad_len  <= (tx_slot_len[tx_rd_ptr_tx[0]] < 11'd60) ?
                                       11'd60 : tx_slot_len[tx_rd_ptr_tx[0]];
                        tx_state    <= TX_PRE;
                        tx_cnt      <= 5'd0;
                        tx_crc_reg  <= 32'hFFFF_FFFF;
                        tx_byte_idx <= 11'd0;
                        tx_hi_nib   <= 1'b0;
                    end
                end

                TX_PRE: begin
                    mii_txen_r <= 1'b1;
                    if (tx_cnt == 5'd14) begin
                        mii_txd_r      <= 4'h5;
                        tx_bram_addr_a <= 11'd0; // Fetch byte 0 in cycle 15 (SFD)
                        tx_cnt         <= 5'd15;
                    end else if (tx_cnt == 5'd15) begin
                        mii_txd_r      <= 4'hD; // SFD
                        tx_state       <= TX_DATA;
                        tx_byte_idx    <= 11'd0;
                        tx_hi_nib      <= 1'b0;
                    end else begin
                        mii_txd_r      <= 4'h5;
                        tx_cnt         <= tx_cnt + 5'd1;
                    end
                end

                TX_DATA: begin
                    mii_txen_r <= 1'b1;
                    tx_crc_reg <= tx_crc_next;
                    if (!tx_hi_nib) begin
                        // Low nibble: tx_bram_dout_a is valid for tx_byte_idx
                        tx_cur_byte    <= tx_next_byte;
                        mii_txd_r      <= tx_next_byte[3:0];
                        tx_hi_nib      <= 1'b1;
                        tx_bram_addr_a <= tx_byte_idx + 11'd1; // Pre-fetch next byte
                    end else begin
                        // High nibble of tx_cur_byte
                        mii_txd_r  <= tx_cur_byte[7:4];
                        tx_hi_nib  <= 1'b0;
                        if ((tx_byte_idx + 11'd1) >= tx_pad_len) begin
                            tx_fcs_shift <= ~tx_crc_next;
                            tx_state     <= TX_FCS;
                            tx_cnt       <= 5'd0;
                        end else begin
                            tx_byte_idx  <= tx_byte_idx + 11'd1;
                        end
                    end
                end

                TX_FCS: begin
                    mii_txen_r   <= 1'b1;
                    mii_txd_r    <= tx_fcs_shift[3:0];
                    tx_fcs_shift <= {4'd0, tx_fcs_shift[31:4]};
                    if (tx_cnt == 5'd7) begin
                        tx_state <= TX_IFG;
                        tx_cnt   <= 5'd0;
                    end else begin
                        tx_cnt   <= tx_cnt + 5'd1;
                    end
                end

                TX_IFG: begin
                    mii_txen_r <= 1'b0;
                    mii_txd_r  <= 4'd0;
                    if (tx_cnt == 5'd23) begin
                        tx_rd_ptr_tx   <= tx_rd_ptr_tx + 2'd1;
                        tx_rd_gray_tx  <= bin2gray2(tx_rd_ptr_tx + 2'd1);
                        tx_done_tog_tx <= ~tx_done_tog_tx;
                        tx_state       <= TX_IDLE;
                    end else begin
                        tx_cnt <= tx_cnt + 5'd1;
                    end
                end

                default: tx_state <= TX_IDLE;
            endcase
        end
    end

    // CPU Data Phase State & 2 x 2 KB TX Dual-Port BRAMs
    reg        dph_active = 1'b0;
    reg        dph_write  = 1'b0;
    reg [9:0]  dph_addr   = 10'd0; // haddr[11:2]
    reg [31:0] reg_rdata  = 32'd0;

    wire       cpu_tx_we_now = dph_active && dph_write && dph_addr[9];
    genvar t;
    generate
        for (t = 0; t < 2; t = t + 1) begin : gen_tx_bram
            localparam [0:0] T_IDX = t;
            wire        tx_slot_we  = cpu_tx_we_now && (tx_wr_ptr_sys[0] == T_IDX);
            wire [31:0] tx_dob_unused;
            dp_bram_8x32 u_tx_bram (
                .clk_a  (tx_clk),
                .en_a   (1'b1),
                .we_a   (1'b0),
                .addr_a (tx_bram_addr_a),
                .din_a  (8'd0),
                .dout_a (tx_slot_doa[t]),
                .clk_b  (clk),
                .en_b   (tx_slot_we),
                .we_b   (tx_slot_we),
                .addr_b (dph_addr[8:0]),
                .din_b  (hwdata),
                .dout_b (tx_dob_unused)
            );
        end
    endgenerate

    // -------------------------------------------------------------------------
    // Statistics & CDC Edge Counters (clk_25)
    // -------------------------------------------------------------------------
    (* ASYNC_REG = "TRUE" *) reg [2:0] rx_ok_sync   = 3'd0;
    (* ASYNC_REG = "TRUE" *) reg [2:0] rx_drop_sync = 3'd0;
    (* ASYNC_REG = "TRUE" *) reg [2:0] tx_done_sync = 3'd0;

    reg [31:0] rx_ok_cnt   = 32'd0;
    reg [31:0] rx_drop_cnt = 32'd0;
    reg [31:0] tx_ok_cnt   = 32'd0;

    wire rx_irq_pend = ctrl_irq_rx && rx_avail_sys;
    wire tx_irq_pend = ctrl_irq_tx && tx_ready_sys;
    assign eth_irq   = rx_irq_pend || tx_irq_pend;

    wire [10:0] head_rx_len = rx_avail_sys ? rx_slot_len[rx_rd_ptr_sys[1:0]] : 11'd0;

    wire [31:0] status_word = {
        14'd0,
        tx_irq_pend,
        rx_irq_pend,
        2'd0,
        tx_fill_cnt_sys,
        1'b0,
        rx_fill_cnt_sys,
        1'b0,
        tx_busy_sys,
        rx_full_sys,
        !phy_intn_sync[1],
        phy_link_sync[1],
        mdio_busy_eff,
        tx_ready_sys,
        rx_avail_sys
    };

    wire [31:0] rx_dout_0 = rx_slot_dout[0];
    wire [31:0] rx_dout_1 = rx_slot_dout[1];
    wire [31:0] rx_dout_2 = rx_slot_dout[2];
    wire [31:0] rx_dout_3 = rx_slot_dout[3];

    always @(*) begin
        if (dph_addr[9]) begin
            case (rx_rd_ptr_sys[1:0])
                2'd0: hrdata = rx_dout_0;
                2'd1: hrdata = rx_dout_1;
                2'd2: hrdata = rx_dout_2;
                2'd3: hrdata = rx_dout_3;
            endcase
        end else begin
            hrdata = reg_rdata;
        end
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            ctrl_rx_en     <= 1'b0;
            ctrl_tx_en     <= 1'b0;
            ctrl_irq_rx    <= 1'b0;
            ctrl_irq_tx    <= 1'b0;
            soft_rst_cnt   <= 5'd0;
            mdio_start     <= 1'b0;
            mdio_rw_r      <= 1'b0;
            mdio_phy_r     <= 5'd0;
            mdio_reg_r     <= 5'd0;
            mdio_wdata_r   <= 16'd0;
            dph_active     <= 1'b0;
            dph_write      <= 1'b0;
            dph_addr       <= 10'd0;
            reg_rdata      <= 32'd0;

            rx_wr_gray_s1  <= 3'd0;
            rx_wr_gray_s2  <= 3'd0;
            rx_rd_ptr_sys  <= 3'd0;
            rx_rd_gray_sys <= 3'd0;

            tx_rd_gray_s1  <= 2'd0;
            tx_rd_gray_s2  <= 2'd0;
            tx_wr_ptr_sys  <= 2'd0;
            tx_wr_gray_sys <= 2'd0;

            rx_ok_sync     <= 3'd0;
            rx_drop_sync   <= 3'd0;
            tx_done_sync   <= 3'd0;
            rx_ok_cnt      <= 32'd0;
            rx_drop_cnt    <= 32'd0;
            tx_ok_cnt      <= 32'd0;
        end else begin
            mdio_start <= 1'b0;

            if (soft_rst_cnt != 5'd0)
                soft_rst_cnt <= soft_rst_cnt - 5'd1;

            // Sync ring pointers & counters
            rx_wr_gray_s1 <= rx_wr_gray_rx;
            rx_wr_gray_s2 <= rx_wr_gray_s1;
            tx_rd_gray_s1 <= tx_rd_gray_tx;
            tx_rd_gray_s2 <= tx_rd_gray_s1;

            rx_ok_sync    <= {rx_ok_sync[1:0], rx_ok_tog_rx};
            rx_drop_sync  <= {rx_drop_sync[1:0], rx_drop_tog_rx};
            tx_done_sync  <= {tx_done_sync[1:0], tx_done_tog_tx};

            if (rx_ok_sync[2] != rx_ok_sync[1])
                rx_ok_cnt <= rx_ok_cnt + 32'd1;
            if (rx_drop_sync[2] != rx_drop_sync[1])
                rx_drop_cnt <= rx_drop_cnt + 32'd1;
            if (tx_done_sync[2] != tx_done_sync[1])
                tx_ok_cnt <= tx_ok_cnt + 32'd1;

            if (soft_rst_req) begin
                rx_rd_ptr_sys  <= 3'd0;
                rx_rd_gray_sys <= 3'd0;
                tx_wr_ptr_sys  <= 2'd0;
                tx_wr_gray_sys <= 2'd0;
            end

            // AHB-Lite Data Phase Writes (Registers 0x000..0x024)
            if (dph_active && dph_write && !dph_addr[9]) begin
                case (dph_addr[4:0])
                    5'h00: begin // ETH_CTRL
                        ctrl_rx_en  <= hwdata[0];
                        ctrl_tx_en  <= hwdata[1];
                        ctrl_irq_rx <= hwdata[2];
                        ctrl_irq_tx <= hwdata[3];
                        if (hwdata[31]) begin
                            ctrl_rx_en   <= 1'b0;
                            ctrl_tx_en   <= 1'b0;
                            soft_rst_cnt <= 5'd20;
                            rx_ok_cnt    <= 32'd0;
                            rx_drop_cnt  <= 32'd0;
                            tx_ok_cnt    <= 32'd0;
                        end
                    end
                    5'h03: begin // ETH_RX_POP
                        if (rx_avail_sys) begin
                            rx_rd_ptr_sys  <= rx_rd_ptr_sys + 3'd1;
                            rx_rd_gray_sys <= bin2gray3(rx_rd_ptr_sys + 3'd1);
                        end
                    end
                    5'h04: begin // ETH_TX_PUSH
                        if (tx_ready_sys && (hwdata[10:0] != 11'd0)) begin
                            tx_slot_len[tx_wr_ptr_sys[0]] <= (hwdata[10:0] > 11'd1536) ?
                                                             11'd1536 : hwdata[10:0];
                            tx_wr_ptr_sys  <= tx_wr_ptr_sys + 2'd1;
                            tx_wr_gray_sys <= bin2gray2(tx_wr_ptr_sys + 2'd1);
                        end
                    end
                    5'h05: begin // ETH_MDIO_CMD
                        if (!mdio_busy_eff) begin
                            mdio_reg_r   <= hwdata[4:0];
                            mdio_phy_r   <= hwdata[9:5];
                            mdio_rw_r    <= hwdata[10];
                            mdio_wdata_r <= hwdata[31:16];
                            mdio_start   <= 1'b1;
                        end
                    end
                    default: ;
                endcase
            end

            // AHB-Lite Address Phase Latch & Register Read Pre-Fetch
            if (hready_in) begin
                dph_active <= hsel && htrans[1];
                dph_write  <= hwrite;
                dph_addr   <= haddr[11:2];

                if (hsel && htrans[1] && !hwrite && !haddr[11]) begin
                    case (haddr[6:2])
                        5'h00: reg_rdata <= {28'd0, ctrl_irq_tx, ctrl_irq_rx, ctrl_tx_en, ctrl_rx_en};
                        5'h01: reg_rdata <= status_word;
                        5'h02: reg_rdata <= {rx_avail_sys, 20'd0, head_rx_len};
                        5'h05: reg_rdata <= {mdio_wdata_r, 5'd0, mdio_rw_r, mdio_phy_r, mdio_reg_r};
                        5'h06: reg_rdata <= {15'd0, mdio_busy_eff, mdio_rdata};
                        5'h07: reg_rdata <= rx_drop_cnt;
                        5'h08: reg_rdata <= tx_ok_cnt;
                        5'h09: reg_rdata <= rx_ok_cnt;
                        default: reg_rdata <= 32'd0;
                    endcase
                end
            end
        end
    end

endmodule
