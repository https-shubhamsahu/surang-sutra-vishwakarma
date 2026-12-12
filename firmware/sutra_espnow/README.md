# SUTRA ESP-NOW relay chain (scout -> relays -> base)

One sketch, `sutra_espnow.ino`, three roles picked at compile time. ESP-NOW only, channel 1, no Wi-Fi association, default TX power.
Tested here: all 3 roles compile for both boards (arduino-cli, Arduino-ESP32 core 3.3.12). Not yet flashed.

## Roles and boards

| Role | Flag | What it does | Board |
|---|---|---|---|
| Scout | `-DSUTRA_ROLE=0` | broadcasts a packet every 500 ms (seq, hops=0, ttl=4); LED solid when fewer than 5 of the last 10 packets were ACKed ("drop a relay now") | the carried board |
| Relay | `-DSUTRA_ROLE=1 -DNODE_ID=n` | forwards each new packet once (hops+1, ttl-1, appends its id to path); blinks LED on each forward | one per puck, ids 1, 2, 3 |
| Base | `-DSUTRA_ROLE=2` | prints one CSV line per new packet, `#STAT` every 5 s, sends an ACK per packet | laptop USB |

Fill in which physical board is which here before flashing: Scout = ____, Base = ____, Relay 1 = ____, Relay 2 = ____, Relay 3 = ____.
Stick a label on each board.

## Compile and upload

The flags go in `compiler.cpp.extra_flags`. Do NOT use `build.extra_flags`: on the C3 it replaces the core's own USB CDC flags and Serial stops working.
Find the port with `arduino-cli board list` (usually `/dev/ttyACM0`). Run from `firmware/sutra_espnow/`.

(a) ESP32-C3 SuperMini (LED GPIO8, active-low is the default). `CDCOnBoot=cdc` makes Serial work over the native USB port.
Hold BOOT while plugging in if the port does not appear.

    # base
    arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc --build-property "compiler.cpp.extra_flags=-DSUTRA_ROLE=2" --upload -p /dev/ttyACM0 .
    # scout
    arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc --build-property "compiler.cpp.extra_flags=-DSUTRA_ROLE=0" --upload -p /dev/ttyACM0 .
    # relay, node id 1 (change NODE_ID to 2, 3 for the others)
    arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc --build-property "compiler.cpp.extra_flags=-DSUTRA_ROLE=1 -DNODE_ID=1" --upload -p /dev/ttyACM0 .

(b) Generic ESP32 devkit (onboard LED GPIO2, active-high):

    arduino-cli compile --fqbn esp32:esp32:esp32 --build-property "compiler.cpp.extra_flags=-DSUTRA_ROLE=1 -DNODE_ID=2 -DLED_PIN=2 -DLED_ACTIVE_LOW=0" --upload -p /dev/ttyUSB0 .

Only one role per board. Compile-only check of all 6 builds: `./build_all.sh`.

## Logger

    python3 -I tools/base_logger.py /dev/ttyACM0

Writes `runs/run-<timestamp>.csv` (`base_ms,src,seq,hops,path,rssi_last_hop_dbm`) and shows delivery % (base's own 30 s figure), mean hops and last RSSI.
pyserial is installed (checked with `python3 -c "import serial"`). Close the logger before re-flashing the base (the port is busy).
Raw view without the logger: `arduino-cli monitor -p /dev/ttyACM0 -c baudrate=115200`.
CSV `path` is `-` when the packet came straight from the scout, else relay ids like `1>2`. `rssi_last_hop_dbm` is the last hop only (scout->base, or last relay->base).
If you flash core 2.x boards, RSSI prints 0 (core 2.x does not give it in the callback).

## Test procedure (corridor with bends)

1. Flash base, scout, 3 relays (ids 1-3). Label them. Power the scout and relays from power banks.
2. Plug the base into the laptop at the start of the corridor, start the logger.
3. CONTROL RUN: switch on only the scout, stand next to the base. Expect delivery 100%, hops 0, path `-`.
4. Walk the scout away, round the first bend, then the second, at walking pace. Call out the bend on camera.
5. Stop where packets stop: the logger's packet count freezes and delivery(30s) falls. Note the spot and the last RSSI. Ctrl-C to save the CSV.
6. RELAY RUN: new logger run. Scout at the base again; switch on relays but keep them in your hand.
7. Walk with the scout. When the scout LED goes solid or RSSI nears the lowest you saw in step 5, put relay 1 on the floor at the bend, switched on. Relay LED blinks on each forward.
8. Keep walking past the bend. Packets keep arriving with hops=1 and path `1`. Drop relay 2 at the next bend: hops=2, path `1>2`.
9. Repeat with relay 3 if the corridor is long enough. Film the laptop screen and the blinking relay LEDs together.
10. Stop the logger. Compare the two CSVs: delivery %, max distance, hops, RSSI per hop.

Note: because every node hears every other node nearby, a relay placed close to the base may be bypassed by direct packets (hops=0). That is correct behaviour; place relays at the bends where the direct link is gone.
