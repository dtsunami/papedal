// rtl/tb_papedal_pcm_stream.v — Self-Checking Testbench for papedal_pcm_stream_top
`timescale 1ns / 1ps

module tb_papedal_pcm_stream;
    reg  clk_32mhz = 1'b0;
    reg  usb_rx    = 1'b1;
    wire usb_tx;
    wire led_green;
    wire audio1_left;
    wire audio1_right;

    always #15.625 clk_32mhz = ~clk_32mhz; // 32.000 MHz

    papedal_pcm_stream_top dut (
        .clk_32mhz   (clk_32mhz),
        .usb_rx      (usb_rx),
        .usb_tx      (usb_tx),
        .led_green   (led_green),
        .audio1_left (audio1_left),
        .audio1_right(audio1_right)
    );

    // Send 1 byte at 1,000,000 baud (1,000 ns per bit)
    task send_uart_byte(input [7:0] b);
        integer i;
        begin
            usb_rx = 1'b0;
            #1000;
            for (i = 0; i < 8; i = i + 1) begin
                usb_rx = b[i];
                #1000;
            end
            usb_rx = 1'b1;
            #1000;
        end
    endtask

    reg [7:0] rx_pkt [0:132];
    integer byte_idx = 0;
    integer pkt_count = 0;
    integer non_zero_samples = 0;

    reg [7:0] cap_byte;
    integer bi;
    reg [7:0] sum_chk;
    integer si;
    reg signed [15:0] s_val;

    always begin
        @(negedge usb_tx);
        #500;
        if (usb_tx == 1'b0) begin
            for (bi = 0; bi < 8; bi = bi + 1) begin
                #1000;
                cap_byte[bi] = usb_tx;
            end
            #1000;
            rx_pkt[byte_idx] = cap_byte;
            if (byte_idx == 0 && cap_byte != 8'hA5) byte_idx = 0;
            else if (byte_idx == 1 && cap_byte != 8'h5A) byte_idx = 0;
            else if (byte_idx == 132) begin
                sum_chk = 8'd0;
                for (si = 2; si < 132; si = si + 1) sum_chk = sum_chk + rx_pkt[si];
                if (sum_chk !== rx_pkt[132]) begin
                    $display("FAIL: Checksum mismatch got=%02x exp=%02x", rx_pkt[132], sum_chk);
                    $fatal(1, "Checksum mismatch");
                end
                for (si = 0; si < 64; si = si + 1) begin
                    s_val = $signed({rx_pkt[5 + (si << 1)], rx_pkt[4 + (si << 1)]});
                    if (s_val != 16'sd0) non_zero_samples = non_zero_samples + 1;
                end
                pkt_count = pkt_count + 1;
                $display("PKT #%0d OK: seq=%0d telem=0x%02x sum=0x%02x nonZero=%0d",
                         pkt_count, rx_pkt[2], rx_pkt[3], rx_pkt[132], non_zero_samples);
                byte_idx = 0;
            end else begin
                byte_idx = byte_idx + 1;
            end
        end
    end

    initial begin
        #5000;
        // Engage FPGA Hardware Distortion (CC 79 = 127) + Wavefolder Mode (CC 80 = 2)
        send_uart_byte(8'hB0); send_uart_byte(8'd79); send_uart_byte(8'd127);
        send_uart_byte(8'hB0); send_uart_byte(8'd80); send_uart_byte(8'd2);
        // Trigger NoteOn C4 (60) vel 115
        send_uart_byte(8'h90); send_uart_byte(8'd60); send_uart_byte(8'd115);

        // Wait 6.2 ms simulated time so >= 2 complete 133-byte packets finish UART TX
        #6200000;
        if (pkt_count < 2 || non_zero_samples < 96 || !led_green) begin
            $display("FAIL: pkt_count=%0d non_zero_samples=%0d led=%b", pkt_count, non_zero_samples, led_green);
            $fatal(1, "Insufficient PCM packets");
        end
        $display("PASS: Verified %0d lossless 133-byte FPGA PCM frames with non-zero distorted synth audio!", pkt_count);
        $finish(0);
    end
endmodule