// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-Room NXP ISP1760BE 16-bit Async Parallel AHB-Lite Bridge + USB2513 Open-Drain I2C (0x2000_0000)

`timescale 1ns / 1ps

module isp1760_bridge (
    input  wire        clk,             // 25 MHz SoC bus clock (40 ns period)
    input  wire        rst_n,
    input  wire        usb_dcm_locked,

    // AHB-Lite Slave (512 KB @ 0x2000_0000)
    input  wire        hsel,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire [2:0]  hsize,
    input  wire [31:0] haddr,
    input  wire [31:0] hwdata,
    input  wire        hready_in,
    output wire [31:0] hrdata,
    output wire        hreadyout,
    output wire        hresp,

    output wire        usb_irq_out,

    // NXP ISP1760BE 16-bit Async Parallel Host Interface
    output reg         usb_cs_n,
    output reg         usb_rd_n,
    output reg         usb_wr_n,
    input  wire        usb_irq,
    output reg  [17:1] usb_a,
    inout  wire [15:0] usb_d,

    // SMSC USB2513 Hub Open-Drain SMBus/I2C & Status
    input  wire        uhub_hs_ind,
    inout  wire        uhub_scl,
    inout  wire        uhub_sda
`ifdef VERILATOR
    ,
    input  wire [15:0] sim_usb_d_i,
    output wire [15:0] sim_usb_d_o,
    output wire        sim_usb_d_oe,
    input  wire        sim_uhub_scl_i,
    output wire        sim_uhub_scl_oe_n,
    input  wire        sim_uhub_sda_i,
    output wire        sim_uhub_sda_oe_n
`endif
);

    // -------------------------------------------------------------------------
    // Pad Buffers (16-bit bidirectional usb_d, open-drain uhub_scl / uhub_sda)
    // -------------------------------------------------------------------------
    reg  [15:0] usb_d_o       = 16'd0;
    reg         usb_d_oe      = 1'b0;
    wire [15:0] usb_d_i;

    reg         uhub_scl_oe_n = 1'b1;
    reg         uhub_sda_oe_n = 1'b1;
    wire        uhub_scl_i;
    wire        uhub_sda_i;

`ifdef SIMULATION
`ifdef VERILATOR
    assign usb_d             = 16'd0;
    assign uhub_scl          = 1'b0;
    assign uhub_sda          = 1'b0;
    assign usb_d_i           = sim_usb_d_i;
    assign sim_usb_d_o       = usb_d_o;
    assign sim_usb_d_oe      = usb_d_oe;
    assign uhub_scl_i        = sim_uhub_scl_i;
    assign sim_uhub_scl_oe_n = uhub_scl_oe_n;
    assign uhub_sda_i        = sim_uhub_sda_i;
    assign sim_uhub_sda_oe_n = uhub_sda_oe_n;
`else
    assign usb_d      = usb_d_oe ? usb_d_o : 16'hZZZZ;
    assign usb_d_i    = usb_d;
    assign uhub_scl   = uhub_scl_oe_n ? 1'bz : 1'b0;
    assign uhub_scl_i = uhub_scl;
    assign uhub_sda   = uhub_sda_oe_n ? 1'bz : 1'b0;
    assign uhub_sda_i = uhub_sda;
`endif
`else
    genvar b;
    generate
        for (b = 0; b < 16; b = b + 1) begin : gen_usb_dq_iob
            IOBUF u_iobuf_usb_d (
                .I  (usb_d_o[b]),
                .O  (usb_d_i[b]),
                .T  (!usb_d_oe),
                .IO (usb_d[b])
            );
        end
    endgenerate

    IOBUF u_iobuf_uhub_scl (
        .I  (1'b0),
        .O  (uhub_scl_i),
        .T  (uhub_scl_oe_n),
        .IO (uhub_scl)
    );

    IOBUF u_iobuf_uhub_sda (
        .I  (1'b0),
        .O  (uhub_sda_i),
        .T  (uhub_sda_oe_n),
        .IO (uhub_sda)
    );
`endif

    // -------------------------------------------------------------------------
    // Input Synchronizers & Interrupt Routing
    // -------------------------------------------------------------------------
    (* ASYNC_REG = "TRUE" *) reg [1:0] usb_irq_sync   = 2'b11;
    (* ASYNC_REG = "TRUE" *) reg [1:0] uhub_hs_sync   = 2'b00;
    (* ASYNC_REG = "TRUE" *) reg [1:0] uhub_scl_sync  = 2'b11;
    (* ASYNC_REG = "TRUE" *) reg [1:0] uhub_sda_sync  = 2'b11;
    (* ASYNC_REG = "TRUE" *) reg [1:0] dcm_lock_sync  = 2'b00;

    reg [2:0] cfg_reg_ws         = 3'd2; // 80 ns reg strobe
    reg [2:0] cfg_mem_rd_ws      = 3'd3; // 120 ns SRAM read strobe (>= 90 ns prefetch)
    reg [2:0] cfg_mem_wr_ws      = 3'd2; // 80 ns SRAM write strobe
    reg [1:0] cfg_rec_ws         = 2'd1; // 40 ns CS recovery
    reg       cfg_irq_active_hi  = 1'b0;
    reg       cfg_irq_en         = 1'b0;

    assign usb_irq_out = cfg_irq_en && (cfg_irq_active_hi ? usb_irq_sync[1] : !usb_irq_sync[1]);

    wire [31:0] bridge_ctrl_word = {
        18'd0,
        cfg_irq_en,
        cfg_irq_active_hi,
        1'b0,
        cfg_rec_ws,
        cfg_mem_wr_ws,
        cfg_mem_rd_ws,
        cfg_reg_ws
    };

    wire [31:0] bridge_status_word = {
        27'd0,
        uhub_sda_sync[1],
        uhub_scl_sync[1],
        uhub_hs_sync[1],
        usb_irq_sync[1],
        dcm_lock_sync[1]
    };

    // -------------------------------------------------------------------------
    // Bridge & ISP1760 Async Parallel FSM (clk = 25 MHz, 40 ns/cycle)
    // -------------------------------------------------------------------------
    localparam [2:0]
        ST_IDLE      = 3'd0,
        ST_WDATA_CAP = 3'd1,
        ST_SETUP     = 3'd2,
        ST_STROBE    = 3'd3,
        ST_WR_HOLD   = 3'd4,
        ST_RECOVER   = 3'd5;

    reg [2:0]  state         = ST_IDLE;
    reg        ext_busy      = 1'b0;
    reg        dph_is_ext    = 1'b0;
    reg        dph_reg_act   = 1'b0;
    reg        dph_reg_wr    = 1'b0;
    reg [1:0]  dph_reg_addr  = 2'd0;
    reg [31:0] reg_rdata     = 32'd0;
    reg [31:0] ext_rdata     = 32'd0;

    reg [17:1] ext_addr      = 17'd0;
    reg [31:0] ext_wdata     = 32'd0;
    reg        ext_write     = 1'b0;
    reg        ext_word32    = 1'b0;
    reg        ext_hi_phase  = 1'b0;
    reg        ext_is_mem    = 1'b0;
    reg [2:0]  ws_cnt        = 3'd0;

    wire [2:0] cur_ws_raw = ext_write ? (ext_is_mem ? cfg_mem_wr_ws : cfg_reg_ws)
                                      : (ext_is_mem ? cfg_mem_rd_ws : cfg_reg_ws);
    wire [2:0] cur_ws_eff = (cur_ws_raw == 3'd0) ? 3'd1 : cur_ws_raw;
    wire [2:0] rec_ws_eff = (cfg_rec_ws == 2'd0) ? 3'd1 : {1'b0, cfg_rec_ws};

    wire       req_valid  = hsel && htrans[1] && hready_in;
    wire       req_is_reg = haddr[18];
    wire       req_word32 = (hsize == 3'b010);
    wire [17:1] req_a17_1 = req_word32 ? {haddr[17:2], 1'b0} : haddr[17:1];

    assign hreadyout = !ext_busy;
    assign hresp     = 1'b0;
    assign hrdata    = dph_is_ext ? ext_rdata : reg_rdata;

    initial begin
        usb_cs_n = 1'b1;
        usb_rd_n = 1'b1;
        usb_wr_n = 1'b1;
        usb_a    = 17'd0;
    end

    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            usb_irq_sync      <= 2'b11;
            uhub_hs_sync      <= 2'b00;
            uhub_scl_sync     <= 2'b11;
            uhub_sda_sync     <= 2'b11;
            dcm_lock_sync     <= 2'b00;

            cfg_reg_ws        <= 3'd2;
            cfg_mem_rd_ws     <= 3'd3;
            cfg_mem_wr_ws     <= 3'd2;
            cfg_rec_ws        <= 2'd1;
            cfg_irq_active_hi <= 1'b0;
            cfg_irq_en        <= 1'b0;
            uhub_scl_oe_n     <= 1'b1;
            uhub_sda_oe_n     <= 1'b1;

            state             <= ST_IDLE;
            ext_busy          <= 1'b0;
            dph_is_ext        <= 1'b0;
            dph_reg_act       <= 1'b0;
            dph_reg_wr        <= 1'b0;
            dph_reg_addr      <= 2'd0;
            reg_rdata         <= 32'd0;
            ext_rdata         <= 32'd0;

            ext_addr          <= 17'd0;
            ext_wdata         <= 32'd0;
            ext_write         <= 1'b0;
            ext_word32        <= 1'b0;
            ext_hi_phase      <= 1'b0;
            ext_is_mem        <= 1'b0;
            ws_cnt            <= 3'd0;

            usb_cs_n          <= 1'b1;
            usb_rd_n          <= 1'b1;
            usb_wr_n          <= 1'b1;
            usb_a             <= 17'd0;
            usb_d_o           <= 16'd0;
            usb_d_oe          <= 1'b0;
        end else begin
            usb_irq_sync  <= {usb_irq_sync[0], usb_irq};
            uhub_hs_sync  <= {uhub_hs_sync[0], uhub_hs_ind};
            uhub_scl_sync <= {uhub_scl_sync[0], uhub_scl_i};
            uhub_sda_sync <= {uhub_sda_sync[0], uhub_sda_i};
            dcm_lock_sync <= {dcm_lock_sync[0], usb_dcm_locked};

            // Local register data phase write (0 wait states)
            if (dph_reg_act && dph_reg_wr) begin
                case (dph_reg_addr)
                    2'd0: begin // USB_BRIDGE_CTRL (0x2004_0000)
                        cfg_reg_ws        <= hwdata[2:0];
                        cfg_mem_rd_ws     <= hwdata[5:3];
                        cfg_mem_wr_ws     <= hwdata[8:6];
                        cfg_rec_ws        <= hwdata[10:9];
                        cfg_irq_active_hi <= hwdata[12];
                        cfg_irq_en        <= hwdata[13];
                    end
                    2'd2: begin // UHUB_I2C_OUT (0x2004_0008)
                        uhub_scl_oe_n     <= hwdata[0];
                        uhub_sda_oe_n     <= hwdata[1];
                    end
                    default: ;
                endcase
            end

            // External async ISP1760 bus FSM
            case (state)
                ST_IDLE: begin
                    usb_cs_n    <= 1'b1;
                    usb_rd_n    <= 1'b1;
                    usb_wr_n    <= 1'b1;
                    usb_d_oe    <= 1'b0;
                    dph_reg_act <= 1'b0;

                    if (req_valid) begin
                        if (req_is_reg) begin
                            dph_is_ext   <= 1'b0;
                            dph_reg_act  <= 1'b1;
                            dph_reg_wr   <= hwrite;
                            dph_reg_addr <= haddr[3:2];
                            if (!hwrite) begin
                                case (haddr[3:2])
                                    2'd0:    reg_rdata <= bridge_ctrl_word;
                                    2'd1:    reg_rdata <= bridge_status_word;
                                    2'd2:    reg_rdata <= {30'd0, uhub_sda_oe_n, uhub_scl_oe_n};
                                    default: reg_rdata <= 32'd0;
                                endcase
                            end
                        end else begin
                            dph_is_ext   <= 1'b1;
                            ext_busy     <= 1'b1;
                            ext_addr     <= req_a17_1;
                            ext_write    <= hwrite;
                            ext_word32   <= req_word32;
                            ext_hi_phase <= 1'b0;
                            ext_is_mem   <= (haddr[17:10] != 8'd0);
                            if (hwrite) begin
                                state <= ST_WDATA_CAP;
                            end else begin
                                usb_a    <= req_a17_1;
                                usb_cs_n <= 1'b0;
                                state    <= ST_SETUP;
                            end
                        end
                    end
                end

                ST_WDATA_CAP: begin
                    ext_wdata <= hwdata;
                    usb_a     <= ext_addr;
                    usb_d_o   <= (ext_word32 || !ext_addr[1]) ? hwdata[15:0] : hwdata[31:16];
                    usb_d_oe  <= 1'b1;
                    usb_cs_n  <= 1'b0;
                    state     <= ST_SETUP;
                end

                ST_SETUP: begin
                    usb_rd_n <= ext_write;
                    usb_wr_n <= !ext_write;
                    ws_cnt   <= cur_ws_eff;
                    state    <= ST_STROBE;
                end

                ST_STROBE: begin
                    if (ws_cnt != 3'd1) begin
                        ws_cnt <= ws_cnt - 3'd1;
                    end else if (ext_write) begin
                        usb_wr_n <= 1'b1;
                        state    <= ST_WR_HOLD;
                    end else begin
                        if (!ext_word32)
                            ext_rdata <= {usb_d_i, usb_d_i};
                        else if (!ext_hi_phase)
                            ext_rdata[15:0] <= usb_d_i;
                        else
                            ext_rdata[31:16] <= usb_d_i;
                        usb_rd_n <= 1'b1;
                        usb_cs_n <= 1'b1;
                        ws_cnt   <= rec_ws_eff;
                        state    <= ST_RECOVER;
                    end
                end

                ST_WR_HOLD: begin
                    usb_cs_n <= 1'b1;
                    usb_d_oe <= 1'b0;
                    ws_cnt   <= rec_ws_eff;
                    state    <= ST_RECOVER;
                end

                ST_RECOVER: begin
                    if (ws_cnt != 3'd1) begin
                        ws_cnt <= ws_cnt - 3'd1;
                    end else if (ext_word32 && !ext_hi_phase) begin
                        ext_hi_phase <= 1'b1;
                        ext_addr[1]  <= 1'b1;
                        usb_a        <= {ext_addr[17:2], 1'b1};
                        usb_cs_n     <= 1'b0;
                        if (ext_write) begin
                            usb_d_o  <= ext_wdata[31:16];
                            usb_d_oe <= 1'b1;
                        end
                        state <= ST_SETUP;
                    end else begin
                        ext_busy <= 1'b0;
                        state    <= ST_IDLE;
                    end
                end

                default: begin
                    ext_busy <= 1'b0;
                    state    <= ST_IDLE;
                end
            endcase
        end
    end

endmodule
