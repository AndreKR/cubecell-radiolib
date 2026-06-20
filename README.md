# LoRaWAN example with RadioLib on Heltec CubeCell HTCC-AB02A

The module uses an ASR6502, which is an IC that bundles a PSoC4-class Cortex-M0+ MCU with a Semtech SX1262 in a single package.
This example sketch implements a LoRaWAN node, handling the sleeping and the usual LoRaWAN stuff. It sends battery
voltage as payload.

OTAA nonces are saved to flash after a successful join, frame counters are retained in RAM during deep sleep.

On the Cypress platform "deep sleep" refers to a power state that retains all RAM and registers, so after
wake-up it will pick up execution right where it went to sleep. It consumes about 3-5 µA. The sleep mode is used for
both the long sleeps between uplinks and also while waiting for RX windows. The latter is actually necessary because
delay() is terribly inaccurate and would make us miss the RX window.

Tips:
- To flash, you need to hold the USER button until the actual upload begins.
- If you get an error about "RomVectors" after changing platform.local.txt, delete
  `%LOCALAPPDATA%\arduino\cores\<some hash>\core.a`.
- The LORAWAN_... settings in the Arduino IDE are for the Heltec LoRa stack that we don't use, they can be left alone.

Setup:
- Add Arduino board URL: https://github.com/HelTecAutomation/CubeCell-Arduino/releases/download/V1.5.0/package_CubeCell_index.json
- In `%LOCALAPPDATA%\Arduino15\packages\CubeCell\hardware\CubeCell\1.5.0\boards.txt` replace all occurrences of
  `CubeCell-1/2AA.` with `CubeCell-1-2AA.`, otherwise this will break the board selector in the Arduino IDE.
- Install RadioLib by Jan Gromes via Library Manager (Tested with 7.7.1.)
- RadioLib 7 needs C++14 features, so create
  `%LOCALAPPDATA%\Arduino15\packages\CubeCell\hardware\CubeCell\1.5.0\platform.local.txt` containing
  `compiler.cpp.extra_flags=-std=gnu++14`.
