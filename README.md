# roverd-esp32p4

ESP-IDF firmware for the Waveshare ESP32-P4-WIFI6-DB-U on MultiRoombaRover (MRR). The firmware registers with MRR, streams camera and microphone, and plays the server’s speaker mix. It also reports rover state, supports the MRR management configuration editor, and supports an optional GPIO accessory.

## Rover platforms

One image supports both bases. In both modes the P4 is the MRR rover host and handles Wi-Fi, the OV5647 camera, microphone, speaker, accessories, and management.

- **Standalone rover.** The P4 drives two continuous-rotation wheel servos and reports readings from any sensors fitted to the chassis.
- **Create 2 rover.** The P4 takes the place of the Raspberry Pi running roverd. It connects to the Roomba Open Interface over UART for wheel and cleaning motor commands, sensor and battery telemetry, docking, undocking, and the Roomba beeper. The Roomba supplies the mobile base and handles its onboard functions.

## Build, flash, and monitor with ESP-IDF

Activate ESP-IDF v5.5.6 with the ESP32-P4 toolchain installed. Connect the board over USB and replace PORT with its serial device. The flash command builds the firmware and opens the serial monitor.

```sh
idf.py menuconfig
idf.py -p PORT flash monitor
```

## Configure over USB or MRR

Open the board’s USB serial port at **115200 baud, 8N1, no flow control** using picocom, screen, PuTTY, or the IDF monitor. Press Enter and type `help`. Use `show` to inspect the current draft. For first-time setup, enter these commands with your network details.

```text
set name my-rover
set server 192.168.0.85
set ssid My WiFi
password
```

Enter the Wi-Fi password at the hidden prompt. Type `save` to persist the draft and reboot, or `discard` to reload the running settings. The **MRR rover** menuconfig values supply first-boot defaults. USB settings persist in NVS across ordinary firmware flashes.

Once connected, use MRR’s rover management configuration editor to change the name, description, color, server URL, GPIO2 output, and camera, microphone or speaker enable flags. Saving the document reboots the rover. Wi-Fi credentials are configured over USB. Changing the name changes the rover’s identity and media paths on reconnect.

Check that MRR sees the same name on both sockets and a fresh state after reconnect. With GPIO2 enabled, measure its level as the accessory toggles and after control disconnects.

## Optional PlatformIO build

Open this folder in the PlatformIO IDE or use PlatformIO Core 6.2 or later. The waveshare-p4 environment pins the pioarduino platform with ESP-IDF 5.5.6 and targets the revision 3.1 P4 used by Waveshare’s factory image.

```sh
pio run -t menuconfig
pio run
```

PlatformIO stores the same menu settings in sdkconfig.waveshare-p4. Its image packager omits the target revision bounds from the binary header. Use the native ESP-IDF image when checking board compatibility during first bring-up.

Once the board is available, use `pio run -t upload --upload-port PORT` and `pio device monitor -p PORT`.

## Hardware scope

Verified on a physical ESP32-P4 revision 3.2 board with 32 MB flash: the P4 initializes the onboard C5 over SDIO, joins Wi-Fi, and reconnects both MRR WebSockets after a hardware reset.

Wi-Fi uses the onboard C5 over SDIO. The OV5647 uses MIPI CSI and shares the GPIO7/8 control bus with the ES8311 audio codec. The firmware uses the OV5647’s 1280×960 RAW10 binned mode. The P4 scales frames to 640×480 with the pixel processor, encodes H.264 in hardware, and publishes to `rtsp://<MRR host>:8554/<rover name>` with a 30 fps target. Open the rover in MRR’s spectate view for live video. Hardware reset, sensor detection, RTSP reception, and browser playback have been verified on the board.

The ES8311 runs full-duplex at 48 kHz. Its onboard microphone publishes mono Opus to `/<rover name>-audio`. The speaker subscribes to MRR’s `/<rover name>-speaker` Opus mix for horns, speech, and driver audio. Connect a speaker to the board’s speaker header for audible output. Volume and both volume-sync flags persist across reboots.

## Chassis setup

The `chassis` section appears in the MRR management editor and in USB `show`. Existing installations start with `mode` set to `none`. Select the base after wiring it. Use `set chassis.FIELD VALUE` over USB, then `save` to reboot. Pin numbers are GPIO numbers printed on the board. Each active signal needs its own pin.

### Two continuous-rotation servos

Connect left and right signal wires to GPIO20 and GPIO21 by default. Power the servos from a supply rated for both motors and connect its ground to the P4. Set the mode over USB:

```text
set chassis.mode standalone
save
```

In **Rover base**, choose **Standalone (two wheel servos)**. Each wheel has controls for signal GPIO, stopped pulse, pulse change at full speed, and direction. Trim the stopped pulse with the wheels raised. The defaults are 1500 µs neutral and 400 µs travel, with the right wheel reversed. Maximum wheel speed defaults to 200 mm/s and depends on servo calibration, wheel diameter, and load.

Under **Sensor inputs**, enable the dock contact, charging detector, or individual bumpers you have wired, then select their GPIOs. Disabling a sensor remembers its pin. Over USB, for example, use `set chassis.standalone.inputs.dock.enabled on` and `set chassis.standalone.inputs.dock.pin 22`. Switches that close to ground use internal pull-ups by default. Use 3.3 V logic for powered sensors. Dock and charge each report their own state. Bump switches report MRR left/right bumper readings. Dock contact stops the wheels and blocks ordinary drive until contact clears. With a dock switch fitted, MRR can request manual dock assist and a timed reverse undock. Autonomous dock seeking requires a platform with homing hardware.

### Create 2 Open Interface

Set `chassis.mode` to `create2` and save. The chassis uses a separate 115200 baud 8N1 UART. Default P4 **TX GPIO20** connects through a 3.3 V/5 V UART level shifter to **Roomba RXD, mini-DIN pin 3**. **Roomba TXD, pin 4** returns through the shifter to **P4 RX GPIO21**. Connect grounds (mini-DIN 6 or 7). Pins 1 and 2 carry unregulated battery voltage. Power the board by USB or a suitable regulator. The optional **Keep Roomba awake (BRC)** output drives pin 5 through a level-compatible open-drain interface for the once-per-minute keepalive. [iRobot Open Interface specification](https://cdn.hackaday.io/files/1785657639724960/iRobot_Roomba_600_Open_Interface_Spec.pdf)

The firmware starts in OI passive mode, requests group 100, checks the stream checksum, and forwards complete frames to MRR. Use MRR’s driving-mode control to enter safe/full mode. Drive, brush/vacuum PWM, songs, raw OI, stream restart, auto-dock, manual assistance, dock contact stop and undock run on the P4. The undock controller finishes locally on contact loss or a three-second reverse timeout. Battery thresholds under **Battery calibration** default to official roverd’s 1650/1700/2068 mAh and should match the fitted battery. Stale OI readings appear as unknown.

[Waveshare board and pin reference](https://docs.waveshare.com/ESP32-P4-WIFI6-DB) · [Waveshare Wi-Fi example](https://github.com/waveshareteam/ESP32-P4-WIFI6-DB/tree/main/examples/esp-idf/06_wifi) · [Current MRR rover protocol](https://raw.githubusercontent.com/legop3/MultiRoombaRover/refs/heads/main/docs/rover-protocol.md)

## Host protocol checks

With a C compiler, Make, pkg-config, libcjson development headers, and Python 3.11+ with websockets 15, run `make -C bench rover check` and `python tests/sockets.py`. To exercise a development server, run `python bench/connect.py HOST --name p4-bench-sim` using an unused rover name.

## Bare-board chassis tests

Disconnect external chassis wiring before loading the fixture. It drives test signals onto GPIO20–23 and uses GPIO26 as a bumper input. Build with `idf.py -DROVER_CHASSIS_TEST=ON build`, flash, and run `python tests/chassis_board.py PORT` with pyserial installed. The servo fixture measures pulse widths and toggles dock contact. The Create 2 fixture uses a second P4 UART to exchange real OI bytes with the normal chassis driver. Restore the rover application with `idf.py -DROVER_CHASSIS_TEST=OFF -p PORT flash`.
