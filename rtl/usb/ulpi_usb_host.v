// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room ULPI Full-Speed (12 Mbps) + Low-Speed (PRE) USB Host Controller (0x2000_0000)
// Interfaces Spartan-6 SoC AHB-Lite bus to an external SMSC USB3300 ULPI PHY @ 60 MHz.

`timescale 1ns / 1ps

module ulpi_usb_host (
    input  wire        clk,         // SoC bus clock (50 MHz on G2)
    input  wire        rst_n,

    // AHB-Lite Slave (0x2000_0000 window)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output reg  [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,
    output wire        usb_irq,

    // External ULPI PHY Pads (SMSC USB3300 @ 60 MHz)
    input  wire        ulpi_clk,
    input  wire        ulpi_dir,
    input  wire        ulpi_nxt,
    (* IOB = "TRUE" *) output reg         ulpi_stp,
    inout  wire [7:0]  ulpi_data,
    output wire        usb_rst_n
`ifdef VERILATOR
    ,
    input  wire [7:0]  sim_ulpi_data_i,
    output wire [7:0]  sim_ulpi_data_o,
    output wire        sim_ulpi_data_oe
`endif
);

    assign hreadyout = 1'b1;
    assign hresp     = 1'b0;

    // -------------------------------------------------------------------------
    // USB CRC-5 (Tokens/SOF) & CRC-16 (Data Packets), LSB-First Combinational
    // -------------------------------------------------------------------------
    function [4:0] usb_crc5;
        input [10:0] d;
        reg [4:0] c;
        integer i;
        reg fb;
        begin
            c = 5'h1F;
            for (i = 0; i < 11; i = i + 1) begin
                fb = d[i] ^ c[0];
                c  = {1'b0, c[4:1]} ^ (fb ? 5'b10100 : 5'b00000);
            end
            usb_crc5 = ~c;
        end
    endfunction

    function [15:0] usb_crc16_byte;
        input [15:0] crc_in;
        input [7:0]  b;
        reg [15:0] c;
        integer i;
        reg fb;
        begin
            c = crc_in;
            for (i = 0; i < 8; i = i + 1) begin
                fb = b[i] ^ c[0];
                c  = {1'b0, c[15:1]} ^ (fb ? 16'hA001 : 16'h0000);
            end
            usb_crc16_byte = c;
        end
    endfunction

    // -------------------------------------------------------------------------
    // ULPI Tristate Data Bus
    // -------------------------------------------------------------------------
    (* IOB = "TRUE" *) reg [7:0] ulpi_tx_d = 8'h00;
    reg        ulpi_dir_q = 1'b0;
    wire [7:0] ulpi_rx_d;
    wire       ulpi_tx_en = !ulpi_dir;

`ifdef SIMULATION
`ifdef VERILATOR
    assign ulpi_data        = 8'h00;
    assign sim_ulpi_data_o  = ulpi_tx_d;
    assign sim_ulpi_data_oe = ulpi_tx_en;
    assign ulpi_rx_d        = sim_ulpi_data_i;
`else
    assign ulpi_data = ulpi_tx_en ? ulpi_tx_d : 8'hzz;
    assign ulpi_rx_d = ulpi_data;
`endif
`else
    genvar u;
    generate
        for (u = 0; u < 8; u = u + 1) begin : gen_ulpi_d
            IOBUF #(
                .DRIVE (12),
                .SLEW  ("FAST")
            ) u_ulpi_iob (
                .I  (ulpi_tx_d[u]),
                .O  (ulpi_rx_d[u]),
                .T  (ulpi_dir),
                .IO (ulpi_data[u])
            );
        end
    endgenerate
`endif

    // -------------------------------------------------------------------------
    // SoC-Domain Shared Packet Buffers & Command Registers (clk domain)
    // -------------------------------------------------------------------------
    reg        ctrl_phy_rst_n = 1'b0;
    reg        ctrl_sof_en    = 1'b0;
    reg        ctrl_ls_pre    = 1'b0;

    reg [31:0] tx_buf [0:15];
    reg [31:0] rx_buf_soc [0:15];
    reg [31:0] dbg_trace [0:15];
    reg [4:0]  dbg_wr_idx  = 5'd0;
    reg [4:0]  dbg_prev_st = 5'd0;
    reg        dbg_nxt_q   = 1'b0;
    reg        dbg_stp_q   = 1'b0;
    reg [4:0]  dbg_st_q    = 5'd0;
    reg [7:0]  dbg_tx_q    = 8'd0;
    (* IOB = "FALSE" *) reg [7:0] dbg_rx_q = 8'd0;
    reg [4:0]  dbg_idx_q   = 5'd0;
    reg        dbg_en_q    = 1'b0;
    integer bi;
    initial begin
        for (bi = 0; bi < 16; bi = bi + 1) begin
            tx_buf[bi]     = 32'd0;
            rx_buf_soc[bi] = 32'd0;
            dbg_trace[bi]  = 32'd0;
        end
    end

    function [7:0] read_tx_byte;
        input [5:0] idx;
        reg [31:0] w;
        begin
            w = tx_buf[idx[5:2]];
            case (idx[1:0])
                2'd0: read_tx_byte = w[7:0];
                2'd1: read_tx_byte = w[15:8];
                2'd2: read_tx_byte = w[23:16];
                2'd3: read_tx_byte = w[31:24];
            endcase
        end
    endfunction

    // Command Request Handshake (clk -> ulpi_clk -> clk)
    reg        cmd_req_tog  = 1'b0;
    reg        cmd_ack_tog  = 1'b0;
    reg        cmd_is_phy   = 1'b0; // 1 = ULPI PHY reg R/W, 0 = USB xfer
    reg        cmd_phy_rd   = 1'b0;
    reg [5:0]  cmd_phy_addr = 6'd0;
    reg [7:0]  cmd_phy_wdat = 8'd0;

    reg [6:0]  cmd_tx_len   = 7'd0;
    reg [3:0]  cmd_ep       = 4'd0;
    reg [6:0]  cmd_dev_addr = 7'd0;
    reg [3:0]  cmd_tok_pid  = 4'd0;
    reg        cmd_data1    = 1'b0;
    reg        cmd_has_data = 1'b0;
    reg        cmd_send_ack = 1'b0;

    // -------------------------------------------------------------------------
    // ULPI Clock Domain FSM (60 MHz)
    // -------------------------------------------------------------------------
    (* ASYNC_REG = "TRUE" *) reg [1:0] req_sync = 2'd0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] rst_sync_u = 2'd0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] sof_en_sync = 2'd0;
    (* ASYNC_REG = "TRUE" *) reg [1:0] ls_pre_sync = 2'd0;

    assign usb_rst_n = ctrl_phy_rst_n;

    wire ulpi_async_rst_n = rst_n && ctrl_phy_rst_n;
    always @(posedge ulpi_clk or negedge ulpi_async_rst_n) begin
        if (!ulpi_async_rst_n) begin
            rst_sync_u  <= 2'd0;
            sof_en_sync <= 2'd0;
            ls_pre_sync <= 2'd0;
        end else begin
            rst_sync_u  <= {rst_sync_u[0], 1'b1};
            sof_en_sync <= {sof_en_sync[0], ctrl_sof_en};
            ls_pre_sync <= {ls_pre_sync[0], ctrl_ls_pre};
        end
    end
    wire ulpi_rst_n = rst_sync_u[1];

    localparam [4:0]
        U_IDLE      = 5'd0,
        U_PHY_CMD   = 5'd1,
        U_PHY_WDAT  = 5'd2,
        U_PHY_RWAIT = 5'd3,
        U_STP_1     = 5'd4,
        U_PRE_CMD   = 5'd5,
        U_PRE_STP   = 5'd6,
        U_TOK_CMD   = 5'd7,
        U_TOK_B0    = 5'd8,
        U_TOK_B1    = 5'd9,
        U_TOK_STP   = 5'd10,
        U_IPG_GAP   = 5'd11,
        U_DAT_CMD   = 5'd12,
        U_DAT_BYTE  = 5'd13,
        U_DAT_CRC0  = 5'd14,
        U_DAT_CRC1  = 5'd15,
        U_DAT_STP   = 5'd16,
        U_WAIT_RX   = 5'd17,
        U_RX_PKT    = 5'd18,
        U_ACK_GAP   = 5'd19,
        U_ACK_CMD   = 5'd20,
        U_ACK_STP   = 5'd21,
        U_DONE      = 5'd22,
        U_RX_END    = 5'd23,
        U_POST_TX   = 5'd24;

    reg [4:0]  u_state     = U_IDLE;
    reg [4:0]  u_err_state = 5'd0;
    reg        u_err_cause = 1'b0;
    reg [15:0] u_cmd_tmo   = 16'd0;
    reg [15:0] sof_cnt     = 16'd0; // 60000 cycles @ 60 MHz = 1.000 ms
    reg [10:0] sof_frame   = 11'd0;
    reg        sof_pend    = 1'b0;
    reg        doing_sof   = 1'b0;
    reg        sof_guard_q = 1'b0;

    (* IOB = "FALSE" *) reg [7:0] u_rxcmd     = 8'd0;
    (* IOB = "FALSE" *) reg [7:0] u_phy_rdata = 8'd0;
    reg        in_phy_rwait = 1'b0;
    reg [1:0]  u_line_st    = 2'd0;
    reg        u_vbus_vld   = 1'b0;

    reg [6:0]  u_tx_idx    = 7'd0;
    reg [15:0] u_tx_crc16  = 16'hFFFF;
    reg [15:0] u_wait_tmo  = 16'd0;
    reg        u_phy_rseen = 1'b0;

    reg [6:0]  u_rx_bytes  = 7'd0;
    reg [3:0]  u_rx_pid    = 4'd0;
    reg        u_rx_got_pid = 1'b0;
    reg        u_rx_ok     = 1'b0;
    reg        u_rx_tmo    = 1'b0;
    reg        u_rx_crc_e  = 1'b0;
    reg [15:0] u_rx_crc16  = 16'hFFFF;
    reg        rx_pipe_vld = 1'b0;
    reg [7:0]  rx_pipe_d   = 8'd0;
    reg [7:0]  rx_pkt_raw [0:67];

    wire [10:0] tok_crc_in = doing_sof ? sof_frame : {cmd_ep, cmd_dev_addr};
    wire [4:0]  tok_crc5   = usb_crc5(tok_crc_in);
    wire [7:0]  tok_b0     = doing_sof ? sof_frame[7:0] : {cmd_ep[0], cmd_dev_addr};
    wire [7:0]  tok_b1     = doing_sof ? {tok_crc5, sof_frame[10:8]} : {tok_crc5, cmd_ep[3:1]};

    wire [7:0]  tx_cur_b   = read_tx_byte(u_tx_idx[5:0]);
    (* KEEP = "TRUE" *) wire       ulpi_bus_idle = !ulpi_dir && !ulpi_dir_q;
    (* KEEP = "TRUE" *) wire       ulpi_tx_adv   = ulpi_bus_idle && ulpi_nxt;
    (* KEEP = "TRUE" *) wire [7:0] tx_cur_b_k    = tx_cur_b;
    wire [15:0] tx_crc_nxt = usb_crc16_byte(u_tx_crc16, tx_cur_b_k);
    wire [15:0] tx_fcs     = ~u_tx_crc16;

    integer k;

    always @(posedge ulpi_clk or negedge ulpi_rst_n) begin
        if (!ulpi_rst_n) begin
            u_state      <= U_IDLE;
            u_err_state  <= 5'd0;
            u_err_cause  <= 1'b0;
            u_cmd_tmo    <= 16'd0;
            ulpi_stp     <= 1'b0;
            ulpi_tx_d    <= 8'h00;
            ulpi_dir_q   <= 1'b0;
            req_sync     <= 2'd0;
            cmd_ack_tog  <= 1'b0;
            sof_cnt      <= 16'd0;
            sof_frame    <= 11'd0;
            sof_pend     <= 1'b0;
            doing_sof    <= 1'b0;
            sof_guard_q  <= 1'b0;
            u_rxcmd      <= 8'd0;
            u_phy_rdata  <= 8'd0;
            in_phy_rwait <= 1'b0;
            u_line_st    <= 2'd0;
            u_vbus_vld   <= 1'b0;
            u_tx_idx     <= 7'd0;
            u_tx_crc16   <= 16'hFFFF;
            u_wait_tmo   <= 16'd0;
            u_phy_rseen  <= 1'b0;
            u_rx_bytes   <= 7'd0;
            u_rx_pid     <= 4'd0;
            u_rx_got_pid <= 1'b0;
            u_rx_ok      <= 1'b0;
            u_rx_tmo     <= 1'b0;
            u_rx_crc_e   <= 1'b0;
            u_rx_crc16   <= 16'hFFFF;
            rx_pipe_vld  <= 1'b0;
            rx_pipe_d    <= 8'd0;
            dbg_wr_idx   <= 5'd0;
            dbg_prev_st  <= 5'd0;
            dbg_nxt_q    <= 1'b0;
            dbg_stp_q    <= 1'b0;
            dbg_st_q     <= 5'd0;
            dbg_tx_q     <= 8'd0;
            dbg_rx_q     <= 8'd0;
            dbg_idx_q    <= 5'd0;
            dbg_en_q     <= 1'b0;
        end else begin
            req_sync    <= {req_sync[0], cmd_req_tog};
            ulpi_dir_q  <= ulpi_dir;
            ulpi_stp    <= 1'b0;
            rx_pipe_vld <= 1'b0;
            // Pipeline trace inputs by 1 cycle so ULPI IOB pads do not feed dbg_trace directly.
            dbg_nxt_q   <= ulpi_nxt;
            dbg_stp_q   <= ulpi_stp;
            dbg_st_q    <= u_state;
            dbg_tx_q    <= ulpi_tx_d;
            dbg_rx_q    <= ulpi_rx_d;
            dbg_idx_q   <= u_tx_idx[4:0];
            dbg_en_q    <= (u_state != U_IDLE) && !cmd_is_phy && !doing_sof;
            dbg_prev_st <= dbg_st_q;

            if (u_state == U_IDLE && ulpi_bus_idle && (req_sync[1] != cmd_ack_tog) && !cmd_is_phy && !sof_guard_q) begin
                dbg_wr_idx <= 5'd0;
            end else if (dbg_en_q && dbg_wr_idx < 5'd16 &&
                         ((dbg_st_q != dbg_prev_st) || ulpi_dir_q || dbg_nxt_q || dbg_stp_q)) begin
                dbg_trace[dbg_wr_idx[3:0]] <= {ulpi_dir_q, dbg_nxt_q, dbg_stp_q, dbg_st_q,
                                               dbg_tx_q, dbg_rx_q, 3'd0, dbg_idx_q};
                dbg_wr_idx <= dbg_wr_idx + 5'd1;
            end

            if (rx_pipe_vld) begin
                if (u_rx_bytes < 7'd68) begin
                    rx_pkt_raw[u_rx_bytes] <= rx_pipe_d;
                    u_rx_bytes             <= u_rx_bytes + 7'd1;
                end
                u_rx_crc16 <= usb_crc16_byte(u_rx_crc16, rx_pipe_d);
            end

            // Capture ULPI RXCMD whenever PHY owns bus past the 0->1 turnaround cycle
            if (ulpi_dir && ulpi_dir_q && !ulpi_nxt && !in_phy_rwait) begin
                u_rxcmd    <= ulpi_rx_d;
                u_line_st  <= ulpi_rx_d[1:0];
                u_vbus_vld <= (ulpi_rx_d[3:2] >= 2'b10);
            end

            // 1 ms SOF ticker
            if (!sof_en_sync[1]) begin
                sof_cnt     <= 16'd0;
                sof_pend    <= 1'b0;
                sof_guard_q <= 1'b0;
            end else if (sof_cnt == 16'd59999) begin
                sof_cnt     <= 16'd0;
                sof_pend    <= 1'b1;
                sof_guard_q <= 1'b1;
            end else begin
                sof_cnt     <= sof_cnt + 16'd1;
                sof_guard_q <= sof_pend || (sof_cnt >= 16'd49999);
            end

            if (u_state != U_IDLE && u_state != U_DONE && u_cmd_tmo == 16'd0) begin
                u_err_state  <= u_state;
                u_err_cause  <= 1'b0;
                ulpi_tx_d    <= 8'h00;
                ulpi_stp     <= 1'b1;
                in_phy_rwait <= 1'b0;
                u_rx_tmo     <= 1'b1;
                u_cmd_tmo    <= 16'd60000;
                u_state      <= U_DONE;
            end else begin
                if (u_state == U_IDLE)
                    u_cmd_tmo <= 16'd60000;
                else
                    u_cmd_tmo <= u_cmd_tmo - 16'd1;

            case (u_state)
                U_IDLE: begin
                    ulpi_tx_d <= 8'h00;
                    doing_sof <= 1'b0;
                    if (ulpi_bus_idle && sof_pend && sof_en_sync[1]) begin
                        sof_pend  <= 1'b0;
                        doing_sof <= 1'b1;
                        ulpi_tx_d <= 8'h45; // USB PID SOF (0x5)
                        u_state   <= U_TOK_CMD;
                    end else if (ulpi_bus_idle && (req_sync[1] != cmd_ack_tog) &&
                                 (cmd_is_phy || !sof_guard_q)) begin
                        u_err_state <= 5'd0;
                        u_err_cause <= 1'b0;
                        u_rx_ok     <= 1'b0;
                        u_rx_tmo    <= 1'b0;
                        u_rx_crc_e  <= 1'b0;
                        u_rx_bytes  <= 7'd0;
                        u_rx_pid    <= 4'd0;
                        if (cmd_is_phy) begin
                            ulpi_tx_d <= {cmd_phy_rd ? 2'b11 : 2'b10, cmd_phy_addr};
                            u_state   <= U_PHY_CMD;
                        end else if (ls_pre_sync[1]) begin
                            ulpi_tx_d <= 8'h4C; // USB PID PRE (0xC)
                            u_state   <= U_PRE_CMD;
                        end else begin
                            ulpi_tx_d <= {4'b0100, cmd_tok_pid};
                            u_state   <= U_TOK_CMD;
                        end
                    end
                end

                U_PHY_CMD: begin
                    if (ulpi_tx_adv) begin
                        if (cmd_phy_rd) begin
                            ulpi_tx_d    <= 8'h00;
                            u_wait_tmo   <= 16'd64;
                            u_phy_rseen  <= 1'b0;
                            in_phy_rwait <= 1'b1;
                            u_state      <= U_PHY_RWAIT;
                        end else begin
                            ulpi_tx_d <= cmd_phy_wdat;
                            u_state   <= U_PHY_WDAT;
                        end
                    end
                end

                U_PHY_WDAT: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= 8'h00;
                        ulpi_stp  <= 1'b1;
                        u_state   <= U_STP_1;
                    end
                end

                U_PHY_RWAIT: begin
                    if (ulpi_dir && ulpi_dir_q) begin
                        u_phy_rseen <= 1'b1;
                        u_phy_rdata <= ulpi_rx_d;
                    end else if (!ulpi_dir && u_phy_rseen) begin
                        u_rx_ok      <= 1'b1;
                        in_phy_rwait <= 1'b0;
                        u_state      <= U_DONE;
                    end else if (u_wait_tmo == 16'd0) begin
                        u_rx_tmo     <= 1'b1;
                        in_phy_rwait <= 1'b0;
                        u_state      <= U_DONE;
                    end else begin
                        u_wait_tmo <= u_wait_tmo - 16'd1;
                    end
                end

                U_STP_1: begin
                    ulpi_tx_d <= 8'h00;
                    u_rx_ok   <= 1'b1;
                    u_state   <= U_DONE;
                end

                // Low-Speed PRE prefix before FS->LS token
                U_PRE_CMD: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d  <= 8'h00;
                        ulpi_stp   <= 1'b1;
                        u_wait_tmo <= 16'd110;
                        u_state    <= U_PRE_STP;
                    end
                end

                U_PRE_STP: begin
                    if (u_wait_tmo == 16'd0 && ulpi_bus_idle) begin
                        ulpi_tx_d <= {4'b0100, cmd_tok_pid};
                        u_state   <= U_TOK_CMD;
                    end else if (u_wait_tmo != 16'd0) begin
                        u_wait_tmo <= u_wait_tmo - 16'd1;
                    end
                end

                U_TOK_CMD: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= tok_b0;
                        u_state   <= U_TOK_B0;
                    end
                end

                U_TOK_B0: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= tok_b1;
                        u_state   <= U_TOK_B1;
                    end
                end

                U_TOK_B1: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= 8'h00;
                        ulpi_stp  <= 1'b1;
                        u_state   <= U_TOK_STP;
                    end
                end

                U_TOK_STP: begin
                    ulpi_tx_d <= 8'h00;
                    if (doing_sof) begin
                        sof_frame  <= sof_frame + 11'd1;
                        u_wait_tmo <= 16'd190;
                        u_state    <= U_POST_TX;
                    end else if (cmd_has_data && (cmd_tok_pid == 4'h1 || cmd_tok_pid == 4'hD)) begin
                        u_wait_tmo <= ls_pre_sync[1] ? 16'd1450 : 16'd190; // wait for token wire serialization + IPG
                        u_state    <= U_IPG_GAP;
                    end else begin
                        u_rx_got_pid <= 1'b0;
                        u_rx_bytes   <= 7'd0;
                        u_rx_crc16   <= 16'hFFFF;
                        u_wait_tmo   <= ls_pre_sync[1] ? 16'd8000 : 16'd4000;
                        u_state      <= U_WAIT_RX;
                    end
                end

                U_IPG_GAP: begin
                    if (u_wait_tmo == 16'd0 && ulpi_bus_idle) begin
                        u_tx_idx   <= 7'd0;
                        u_tx_crc16 <= 16'hFFFF;
                        ulpi_tx_d  <= {4'b0100, cmd_data1 ? 4'hB : 4'h3}; // DATA1 / DATA0
                        u_state    <= U_DAT_CMD;
                    end else if (u_wait_tmo != 16'd0) begin
                        u_wait_tmo <= u_wait_tmo - 16'd1;
                    end
                end

                U_DAT_CMD: begin
                    if (ulpi_tx_adv) begin
                        if (cmd_tx_len == 7'd0) begin
                            ulpi_tx_d <= 8'h00; // Zero-length DATA CRC16 = 0x0000
                            u_state   <= U_DAT_CRC0;
                        end else begin
                            ulpi_tx_d  <= tx_cur_b_k;
                            u_tx_crc16 <= tx_crc_nxt;
                            u_tx_idx   <= 7'd1;
                            u_state    <= U_DAT_BYTE;
                        end
                    end
                end

                U_DAT_BYTE: begin
                    if (ulpi_tx_adv) begin
                        if (u_tx_idx < cmd_tx_len) begin
                            ulpi_tx_d  <= tx_cur_b_k;
                            u_tx_crc16 <= tx_crc_nxt;
                            u_tx_idx   <= u_tx_idx + 7'd1;
                        end else begin
                            ulpi_tx_d <= tx_fcs[7:0];
                            u_state   <= U_DAT_CRC0;
                        end
                    end
                end

                U_DAT_CRC0: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= (cmd_tx_len == 7'd0) ? 8'h00 : tx_fcs[15:8];
                        u_state   <= U_DAT_CRC1;
                    end
                end

                U_DAT_CRC1: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= 8'h00;
                        ulpi_stp  <= 1'b1;
                        u_state   <= U_DAT_STP;
                    end
                end

                U_DAT_STP: begin
                    ulpi_tx_d    <= 8'h00;
                    u_rx_got_pid <= 1'b0;
                    u_rx_bytes   <= 7'd0;
                    u_rx_crc16   <= 16'hFFFF;
                    u_wait_tmo   <= ls_pre_sync[1] ? 16'd8000 : 16'd4000;
                    u_state      <= U_WAIT_RX;
                end

                U_WAIT_RX: begin
                    if (ulpi_dir && ulpi_dir_q && ulpi_nxt) begin
                        u_rx_pid     <= ulpi_rx_d[3:0];
                        u_rx_got_pid <= 1'b1;
                        u_rx_bytes   <= 7'd0;
                        u_rx_crc16   <= 16'hFFFF;
                        u_state      <= U_RX_PKT;
                    end else if (u_wait_tmo == 16'd0) begin
                        u_rx_tmo <= 1'b1;
                        u_state  <= U_DONE;
                    end else begin
                        u_wait_tmo <= u_wait_tmo - 16'd1;
                    end
                end

                U_RX_PKT: begin
                    if (!ulpi_dir) begin
                        u_state <= U_RX_END;
                    end else if (ulpi_dir_q && ulpi_nxt) begin
                        rx_pipe_vld <= 1'b1;
                        rx_pipe_d   <= ulpi_rx_d;
                    end
                end

                U_RX_END: begin
                    if (u_rx_pid == 4'h3 || u_rx_pid == 4'hB) begin
                        // DATA0 / DATA1: verify >= 2 CRC16 bytes & residue 0xB001
                        if (u_rx_bytes >= 7'd2 && u_rx_crc16 == 16'hB001) begin
                            u_rx_bytes <= u_rx_bytes - 7'd2;
                            u_rx_ok    <= 1'b1;
                            if (cmd_send_ack) begin
                                u_wait_tmo <= ls_pre_sync[1] ? 16'd120 : 16'd15;
                                u_state    <= U_ACK_GAP;
                            end else begin
                                u_state    <= U_DONE;
                            end
                        end else begin
                            u_rx_crc_e <= 1'b1;
                            u_state    <= U_DONE;
                        end
                    end else begin
                        // Handshake packet (ACK=0x2 / NAK=0xA / STALL=0xE)
                        u_rx_ok <= (u_rx_pid == 4'h2 || u_rx_pid == 4'hA || u_rx_pid == 4'hE);
                        u_state <= U_DONE;
                    end
                end

                U_ACK_GAP: begin
                    if (ulpi_bus_idle && u_wait_tmo == 16'd0) begin
                        ulpi_tx_d <= 8'h42; // USB PID ACK (0x2)
                        u_state   <= U_ACK_CMD;
                    end else if (u_wait_tmo != 16'd0) begin
                        u_wait_tmo <= u_wait_tmo - 16'd1;
                    end
                end

                U_ACK_CMD: begin
                    if (ulpi_tx_adv) begin
                        ulpi_tx_d <= 8'h00;
                        ulpi_stp  <= 1'b1;
                        u_state   <= U_ACK_STP;
                    end
                end

                U_ACK_STP: begin
                    ulpi_tx_d  <= 8'h00;
                    u_wait_tmo <= ls_pre_sync[1] ? 16'd800 : 16'd120;
                    u_state    <= U_POST_TX;
                end

                U_POST_TX: begin
                    ulpi_tx_d <= 8'h00;
                    if (u_wait_tmo == 16'd0 && ulpi_bus_idle) begin
                        if (doing_sof)
                            u_state <= U_IDLE;
                        else
                            u_state <= U_DONE;
                    end else if (u_wait_tmo != 16'd0) begin
                        u_wait_tmo <= u_wait_tmo - 16'd1;
                    end
                end

                U_DONE: begin
                    ulpi_tx_d   <= 8'h00;
                    cmd_ack_tog <= req_sync[1];
                    u_state     <= U_IDLE;
                end

                default: u_state <= U_IDLE;
            endcase
            end
        end
    end

    // -------------------------------------------------------------------------
    // SoC CDC Status Sync & AHB-Lite Slave (clk domain)
    // -------------------------------------------------------------------------
    (* ASYNC_REG = "TRUE" *) reg [1:0] ack_sync = 2'd0;
    reg       dph_act  = 1'b0;
    reg       dph_wr   = 1'b0;
    reg [7:2] dph_addr = 6'd0;

    wire soc_busy = (cmd_req_tog != ack_sync[1]);
    assign usb_irq = 1'b0;

    // Pack received bytes into SoC RX words once cmd completes
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            ack_sync       <= 2'd0;
            ctrl_phy_rst_n <= 1'b0;
            ctrl_sof_en    <= 1'b0;
            ctrl_ls_pre    <= 1'b0;
            cmd_req_tog    <= 1'b0;
            cmd_is_phy     <= 1'b0;
            cmd_phy_rd     <= 1'b0;
            cmd_phy_addr   <= 6'd0;
            cmd_phy_wdat   <= 8'd0;
            cmd_tx_len     <= 7'd0;
            cmd_ep         <= 4'd0;
            cmd_dev_addr   <= 7'd0;
            cmd_tok_pid    <= 4'd0;
            cmd_data1      <= 1'b0;
            cmd_has_data   <= 1'b0;
            cmd_send_ack   <= 1'b0;
            dph_act        <= 1'b0;
            dph_wr         <= 1'b0;
            dph_addr       <= 6'd0;
        end else begin
            ack_sync <= {ack_sync[0], cmd_ack_tog};

            // Snapshot RX payload safely while u_state is idle after ACK
            if (!soc_busy) begin
                for (bi = 0; bi < 16; bi = bi + 1) begin
                    rx_buf_soc[bi] <= {rx_pkt_raw[(bi*4)+3], rx_pkt_raw[(bi*4)+2],
                                       rx_pkt_raw[(bi*4)+1], rx_pkt_raw[(bi*4)+0]};
                end
            end

            if (hready_in) begin
                dph_act  <= hsel && htrans[1];
                dph_wr   <= hwrite;
                dph_addr <= haddr[7:2];
            end

            if (dph_act && dph_wr) begin
                if (dph_addr >= 6'h10 && dph_addr < 6'h20) begin
                    tx_buf[dph_addr[5:2]] <= hwdata;
                end else begin
                    case (dph_addr)
                        6'h01: begin
                            ctrl_phy_rst_n <= hwdata[0];
                            ctrl_sof_en    <= hwdata[2];
                            ctrl_ls_pre    <= hwdata[3];
                            if (!hwdata[0]) begin
                                cmd_req_tog <= 1'b0;
                                ack_sync    <= 2'd0;
                            end
                        end
                        6'h03: if (!soc_busy) begin
                            cmd_is_phy   <= 1'b1;
                            cmd_phy_wdat <= hwdata[7:0];
                            cmd_phy_addr <= hwdata[13:8];
                            cmd_phy_rd   <= hwdata[14];
                            cmd_req_tog  <= ~cmd_req_tog;
                        end
                        6'h04: if (!soc_busy) begin
                            cmd_is_phy   <= 1'b0;
                            cmd_tx_len   <= (hwdata[6:0] > 7'd64) ? 7'd64 : hwdata[6:0];
                            cmd_ep       <= hwdata[10:7];
                            cmd_dev_addr <= hwdata[17:11];
                            cmd_tok_pid  <= hwdata[21:18];
                            cmd_data1    <= hwdata[22];
                            cmd_has_data <= hwdata[23];
                            cmd_send_ack <= hwdata[24];
                            cmd_req_tog  <= ~cmd_req_tog;
                        end
                        default: ;
                    endcase
                end
            end
        end
    end

    wire [31:0] rx_word_sel  = rx_buf_soc[dph_addr[5:2]];
    wire [31:0] tx_word_sel  = tx_buf[dph_addr[5:2]];
    wire [31:0] dbg_word_sel = dbg_trace[dph_addr[5:2]];
    always @(*) begin
        if (dph_addr >= 6'h30) begin
            hrdata = dbg_word_sel;
        end else if (dph_addr >= 6'h20 && dph_addr < 6'h30) begin
            hrdata = rx_word_sel;
        end else if (dph_addr >= 6'h10 && dph_addr < 6'h20) begin
            hrdata = tx_word_sel;
        end else begin
            case (dph_addr)
                6'h00: hrdata = 32'h554C_5049; // "ULPI"
                6'h01: hrdata = {28'd0, ctrl_ls_pre, ctrl_sof_en, 1'b0, ctrl_phy_rst_n};
                6'h02: hrdata = {2'd0, sof_frame, u_rx_bytes, u_rx_pid, 1'b0,
                                 u_rx_crc_e, u_rx_tmo, u_rx_ok, u_vbus_vld, u_line_st, soc_busy};
                6'h03: hrdata = {u_err_state, u_state, u_err_cause, ulpi_dir, u_tx_idx[3:0],
                                 u_rxcmd, u_phy_rdata};
                default: hrdata = 32'd0;
            endcase
        end
    end

endmodule
