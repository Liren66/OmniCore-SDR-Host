% OmniCoreSDR for MATLAB
%
% Devices
%   Device                  - An open OmniCoreSDR: configuration, receive, transmit, time, FIR, hop, sync
%   findDevices             - List connected devices
%   version                 - OmniCore Host library, header and ABI versions
%
% Streams
%   RxStream                - Continuous and multi-burst timed reception (rxStream(dev))
%   TxStream                - Streaming writes and timed bursts (txStream(dev))
%
% System objects (also MATLAB System blocks in Simulink)
%   Receiver                - Frame-based reception
%   Transmitter             - Frame-based transmission
%
% Filters, multi-board sync and bridge firmware
%   readFtr                 - Parse an Analog Devices AD9361 .ftr coefficient file
%   quantizeFir             - Quantize normalized FIR taps to AD9361 16-bit coefficients
%   multiSync               - Synchronize clocks, AD9361 MCS and time across boards
%   firmwareQuery           - Query CH32 USB bridge firmware version (device closed)
%   firmwareReadImage       - Validate and inspect a CH32 .ocfw update image
%   firmwareUpdate          - Flash a CH32 .ocfw firmware image over USB EP0
%   firmwareEnterBootloader - Reboot the CH32 bridge into its bootloader
%   firmwareStartApp        - Leave the CH32 bootloader and boot the application
%
% Documentation
%   doc                     - Open the reference pages: omnicore.doc, omnicore.doc('fir')
%
% Examples (in the examples folder next to +omnicore):
%   Base MATLAB (no extra toolboxes required):
%     fm_radio, fm_loopback, video_link, sdr_scope, fmcw_radar_demo,
%     tx_rx_sweep_characterization, rx_spectrum, tx_tone_repeat,
%     duplex_system_objects, timed_burst_loopback, simulink_duplex_example
%   Communications, LTE, WLAN & 5G Toolboxes (Zynq-Based Radio style & hardware features):
%     qpsk_transceiver, freq_offset_calibration, ofdm_transceiver, adsb_receiver,
%     fir_filter_demo, hop_wideband_sweep, two_channel_doa, fhss_transceiver,
%     lte_image_transceiver, wlan_beacon_transceiver, nr5g_dl_transceiver
