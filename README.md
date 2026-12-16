# roverd-esp32p4

ESP-IDF firmware for the Waveshare ESP32-P4-WIFI6-DB-U on MultiRoombaRover (MRR). The firmware registers with MRR, streams camera and microphone, and plays the server’s speaker mix. It also reports rover state, supports the MRR management configuration editor, and supports an optional GPIO accessory.

## Rover platforms

One image supports both bases. In both modes the P4 is the MRR rover host and handles Wi-Fi, the OV5647 camera, microphone, speaker, accessories, and management.

- **Standalone rover.** The P4 drives two continuous-rotation servos or two brushed DC motors through an L298N or DRV8833 and reports readings from any sensors fitted to the chassis.
- **Create 2 rover.** The P4 takes the place of the Raspberry Pi running roverd. It connects to the Roomba Open Interface over UART for wheel and cleaning motor commands, sensor and battery telemetry, docking, undocking, and the Roomba beeper. The Roomba supplies the mobile base and handles its onboard functions.

## Build, flash, and monitor with ESP-IDF

For a one-command build and flash, connect the USB-to-UART port and run `./flash.sh`. It uses an active ESP-IDF environment or this workstation’s existing Docker build container. If several serial devices are connected, use `./flash.sh /dev/ttyACM0` with the board’s port. Use `./flash.sh --build-only` without a board.

For manual setup, activate ESP-IDF v5.5.6 with the ESP32-P4 toolchain installed. Connect the board over USB and replace PORT with its serial device. The flash command builds the firmware and opens the serial monitor.

```sh
idf.py menuconfig
idf.py -p PORT flash monitor
```

## Configure over USB or MRR

Open the board’s USB serial port at **115200 baud, 8N1, no flow control** using picocom, screen, PuTTY, or the IDF monitor. The numbered setup menu opens automatically. Press Enter to redraw it if you connect after startup. Enter a number to open a section, toggle a switch, choose a preset, or edit a value. **B** goes back. At the top level, **S** saves and reboots, and **Q** discards menu edits. **Wi-Fi setup** includes the SSID and a hidden password entry. The other sections use the same labels and conditional fields as MRR.

For first-time setup, enter your network details under **Wi-Fi setup**, pick a name under **Rover identity**, and set the **Server connection** URL (for example, `ws://192.168.0.85:65037/rover`). Return to the top level and select **S**. The **MRR rover** menuconfig values supply first-boot defaults. USB settings persist in NVS across ordinary firmware flashes.

Enable **Rover identity → Private rover** in the USB menu or MRR configuration editor, then save. On reconnect MRR applies its private-access policy and default private-rover safety settings. The option defaults to off.

Once connected, use MRR’s rover management configuration editor to change the name, description, color, server URL, accessories, and camera, microphone or speaker enable flags. Saving the document reboots the rover. Wi-Fi credentials are configured over USB. Changing the name changes the rover’s identity and media paths on reconnect.

Check that MRR sees the same name on both sockets and a fresh state after reconnect.

## Hardware scope

Verified on a physical ESP32-P4 revision 3.2 board with 32 MB flash: the P4 initializes the onboard C5 over SDIO, joins Wi-Fi, and reconnects both MRR WebSockets after a hardware reset.

Wi-Fi uses the onboard C5 over SDIO. The OV5647 uses MIPI CSI and shares the GPIO7/8 control bus with the ES8311 audio codec. The firmware uses the OV5647’s 1280×960 RAW10 binned mode. The P4 scales frames to 640×480 with the pixel processor, encodes H.264 in hardware, and publishes to `rtsp://<MRR host>:8554/<rover name>` with a 30 fps target. Open the rover in MRR’s spectate view for live video. Hardware reset, sensor detection, RTSP reception, and browser playback have been verified on the board.

Under **Camera and audio**, enable the camera to select frame rate (10, 15, 20, or 30 fps), H.264 bitrate (400–3000 kb/s), and rotation (0° or 180°). Image controls include saturation (75% of stock by default, 0% for monochrome), contrast (100% by default), and the OV5647 auto-exposure target (80 by default). Lower the target to preserve highlights or raise it to brighten a dark scene. Enable the microphone to select input gain (0–42 dB in 6 dB steps) and Opus bitrate (32, 40, 64, or 96 kb/s). Saving applies settings on reboot. Defaults are 30 fps, 1400 kb/s, 0°, 24 dB, and 40 kb/s.

The ES8311 runs full-duplex at 48 kHz. Its onboard microphone publishes mono Opus to `/<rover name>-audio`. The speaker subscribes to MRR’s `/<rover name>-speaker` Opus mix for horns, speech, and driver audio. Connect a speaker to the board’s speaker header for audible output. Volume and both volume-sync flags persist across reboots. The speaker plays a rising pair when the codec is ready, one note when Wi-Fi gets an IP address, and a short ascending chime when the MRR control socket connects. These cues use the saved speaker volume, including mute.

## Accessories

In MRR open **Accessories** and enable **Headlight**, **Laser**, or **Camera tilt**. Each uses the selected expansion-header GPIO and works with either chassis or without a base. Pin choices label the assignments reported at connection. Save validates the complete draft, including chassis pins and available PWM channels.

Headlight and laser support active-low control inputs. The headlight has an optional on-at-startup setting. The laser starts off and turns off on control disconnect. Use the GPIO as the control signal for a compatible module or driver. Power the tilt servo from its servo supply and connect the grounds. Tilt uses its own 50 Hz timer, starts at home, clamps angle and nudge commands to the configured limits, and moves to minimum during dock assist.

Add named **Custom outputs** for toggle switches, momentary buttons, 0–100% PWM sliders or positional servos. Disabled entries keep their settings. Custom outputs start off and turn off on disconnect. The MRR control address follows the GPIO. PWM sliders use 1 kHz. Select **Position servo (0–180°)** for a 50 Hz servo control. The slider maps 0°, 90° and 180° to 1, 1.5 and 2 ms pulses. Actual travel depends on the servo. Pulses start on the first command and stop on disconnect. Wheel PWM and tilt reserve channels only when enabled.

In the USB menu, open **Accessories → Custom outputs** and select **A** to add an output. Select an existing output to edit or delete it.

## Chassis setup

Open **Rover base → Connected base** in either menu to select the base after wiring it. Pin numbers are GPIO numbers printed on the board. Each active signal needs its own pin.

### Two continuous-rotation servos

Connect left and right signal wires to GPIO20 and GPIO21 by default. Power the servos from a supply rated for both motors and connect its ground to the P4. Select **Standalone rover** under **Connected base**.

In **Rover base**, choose **Standalone rover → Wheel motor driver → Continuous-rotation servos**. Each wheel has controls for signal GPIO, stopped pulse, pulse change at full speed, and direction. Trim the stopped pulse with the wheels raised. The defaults are 1500 µs neutral and 400 µs travel, with the right wheel reversed. Maximum wheel speed defaults to 200 mm/s and depends on servo calibration, wheel diameter, and load.

For a single Li-ion/LiPo cell (4.2 V fully charged), wire two equal 10 kΩ resistors in series from the switched, protected battery positive to battery ground. Connect the junction to **GPIO49** and connect battery ground to P4 GND. Use the battery side of the 5 V boost converter. With the GPIO wire detached, a meter from the junction to GND should read half the pack voltage (2.10 V for 4.20 V). Enable **Standalone rover → Sensor inputs → Measure battery voltage** and save. The firmware averages eight calibrated ADC samples and reports pack millivolts in MRR sensor telemetry about once per second. With this input enabled the standalone rover estimates charge percentage for a conventional 4.2 V Li-ion cell. It starts with a generic voltage curve. After a sustained drive or charge followed by a steady 45-second parked interval, it learns how far cell voltage typically rebounds or falls. Later estimates compensate for those shifts. Learned offsets persist across reboots and adapt over repeated observations. The estimate is capped at 95% while the charging signal is asserted. The 10% low and 5% critical warnings have hysteresis. Low-charge recovery requires five parked minutes above 20% with charging inactive and dock contact asserted if fitted. Enter the pack label's mAh rating in **Sensor inputs → Rated single-cell capacity** to publish estimated remaining mAh. Zero leaves mAh unavailable. Voltage under load, temperature, aging and chemistry affect accuracy. Charging detection uses its own input. Current and battery temperature require additional sensing.

Every five seconds the management connection reports P4 die temperature, CPU utilization across both cores, uptime, byte-addressable heap usage (including PSRAM), Wi-Fi SSID and RSSI, and station traffic counters. Throughput is the change in bytes over each sampling interval, in Mbit/s in each direction.

Under **Sensor inputs**, enable the dock contact, charging detector, or individual bumpers you have wired, then select their GPIOs. Disabling a sensor remembers its pin. Switches that close to ground use internal pull-ups by default. Use 3.3 V logic for powered sensors. Dock and charge each report their own state. Bump switches report MRR left/right bumper readings. Dock contact stops the wheels and blocks ordinary drive until contact clears. With a dock switch fitted, MRR can request manual dock assist and a timed reverse undock. Autonomous dock seeking requires a platform with homing hardware.

### L298N and two brushed DC motors

In **Rover base → Standalone rover → Wheel motor driver**, select **L298N dual H-bridge**. The default assignments are:

| Motor | PWM enable | Forward input | Reverse input | Motor terminals |
| --- | --- | --- | --- | --- |
| Left | ENA → GPIO20 | IN1 → GPIO28 | IN2 → GPIO29 | OUT1 / OUT2 |
| Right | ENB → GPIO21 | IN3 → GPIO30 | IN4 → GPIO31 | OUT3 / OUT4 |

Remove the ENA and ENB jumpers before connecting the PWM wires. Supply the module's motor and logic power according to its board documentation and connect module GND to P4 GND. External pull-downs on ENA/ENB keep the bridge disabled during P4 reset if the module has none. For a wheel that turns backward, swap its motor leads or swap its forward/reverse GPIO assignments. Zero speed disables the bridge and lets the wheels coast. Dock sensing, assist, undocking, and the disconnect stop use the same standalone controls as the servo driver.

### DRV8833 and two brushed DC motors

Select **Rover base → Standalone rover → Wheel motor driver → DRV8833 dual H-bridge**. Under **DRV8833 connections**, the default signal assignments are **GPIO28 → AIN1**, **GPIO29 → AIN2**, **GPIO30 → BIN1**, and **GPIO31 → BIN2**. The two bridge modes share the four stored input pin assignments. Connect the left motor across AOUT1/AOUT2 and the right motor across BOUT1/BOUT2. Connect motor power to VM, share ground with the P4, and make sure the breakout holds nSLEEP high to enable the bridge. Each wheel uses two PWM channels; zero speed sets both inputs low to coast. Four PWM channels remain for tilt and accessories combined.


### Create 2 Open Interface

Select **Rover base → Connected base → Roomba Create 2** and save. The chassis uses a separate 115200 baud 8N1 UART. Default P4 **TX GPIO20** connects through a 3.3 V/5 V UART level shifter to **Roomba RXD, mini-DIN pin 3**. **Roomba TXD, pin 4** returns through the shifter to **P4 RX GPIO21**. Connect grounds (mini-DIN 6 or 7). Pins 1 and 2 carry unregulated battery voltage. Power the board by USB or a suitable regulator. The optional **Keep Roomba awake (BRC)** output drives pin 5 through a level-compatible open-drain interface for the once-per-minute keepalive. [iRobot Open Interface specification](https://cdn.hackaday.io/files/1785657639724960/iRobot_Roomba_600_Open_Interface_Spec.pdf)

The firmware starts in OI passive mode, requests group 100, checks the stream checksum, and forwards complete frames to MRR. Use MRR’s driving-mode control to enter safe/full mode. Drive, brush/vacuum PWM, songs, raw OI, stream restart, auto-dock, manual assistance, dock contact stop and undock run on the P4. The undock controller finishes locally on contact loss or a three-second reverse timeout. Battery thresholds under **Battery calibration** default to official roverd’s 1650/1700/2068 mAh and should match the fitted battery. Stale OI readings appear as unknown.

[Waveshare board and pin reference](https://docs.waveshare.com/ESP32-P4-WIFI6-DB) · [Waveshare Wi-Fi example](https://github.com/waveshareteam/ESP32-P4-WIFI6-DB/tree/main/examples/esp-idf/06_wifi) · [Current MRR rover protocol](https://raw.githubusercontent.com/legop3/MultiRoombaRover/refs/heads/main/docs/rover-protocol.md)

## Host protocol checks

With a C compiler, Make, pkg-config, libcjson development headers, and Python 3.11+ with websockets 15, run `make -C bench rover check` and `python tests/sockets.py`. To exercise a development server, run `python bench/connect.py HOST --name p4-bench-sim` using an unused rover name.

## Bare-board chassis tests

Disconnect external chassis wiring before loading the fixture. It drives test signals onto GPIO20–23 and uses GPIO26 as a bumper input. Build with `idf.py -DROVER_CHASSIS_TEST=ON build`, flash, and run `python tests/chassis_board.py PORT` with pyserial installed. The servo fixture measures pulse widths and toggles dock contact. The Create 2 fixture uses a second P4 UART to exchange real OI bytes with the normal chassis driver. Restore the rover application with `idf.py -DROVER_CHASSIS_TEST=OFF -p PORT flash`.
