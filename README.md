# espmaps

An offline car GPS that looks and works like Google Maps, running on a
Waveshare ESP32-P4 7" touchscreen. Everything happens on the device: the
map, search, route planning and turn-by-turn guidance, for the whole US,
with no phone and no internet.

| Browse | Search | Route | Navigate |
| --- | --- | --- | --- |
| ![](docs/img/browse.png) | ![](docs/img/search.png) | ![](docs/img/route.png) | ![](docs/img/navigate.png) |

*(Screenshots from the desktop simulator, which runs the same code as the device.)*

## What it does

- **Map**: Google Maps-style vector map drawn on the device: road colors and
  widths, interstate and US route shields, street names along the roads,
  colored place icons, parks, water and buildings. Day and night themes
  (automatic from GPS time and sun position).
- **Search**: businesses, addresses, streets, cities and ZIP codes, with
  autocomplete, typo tolerance and ranking by distance. Category buttons for
  gas, food, coffee, groceries, hotels, parking and more. House numbers
  missing from the data are estimated from their neighbors.
- **Routes**: fastest car route anywhere in the US, calculated on the device
  in a fraction of a second (contraction hierarchies), with a step list.
  Up to two alternative routes to pick from (gray on the map), up to three
  stops along the way, and avoid tolls / highways / ferries (remembered).
- **Navigation**: heading-up map that follows the car, green turn banner with
  distance and street, lane arrows before turns and exits, "Then" hint,
  arrival time and distance left, automatic rerouting when you miss a turn
  (through the stops you haven't reached), re-center button.
- **Speed**: your speed, the posted speed limit sign, and your speed turns red
  when you're over the limit. Speed and red-light camera warnings ahead on the
  route.
- **Saved places**: Home and Work shortcuts at the top of search, starred
  places, recent searches.
- **Trip computer**: distance, driving time, average and top speed (resettable),
  and an odometer, in the settings panel.
- **Also**: long-press the map to drop a pin and get directions there;
  pinch-free zoom buttons and double-tap; compass button.

Not yet: voice prompts, live traffic, turn restrictions (no-left-turn signs).
Speed limits, lanes and cameras come from OpenStreetMap, so coverage varies:
most highways have speed limits, lane data is common on major roads, and
camera locations are incomplete.

## Hardware

| Part | Notes |
| --- | --- |
| [Waveshare ESP32-P4-WIFI6-Touch-LCD-7B](https://www.waveshare.com/esp32-p4-wifi6-touch-lcd-7b.htm) | 7" 1024x600 touch screen, ESP32-P4 with 32 MB PSRAM |
| u-blox M10 GPS with UART and a backup battery | e.g. SparkFun MAX-M10S (GPS-18037) plus an SMA antenna |
| 128 GB microSD card | A1/A2, U3; the US data is about 30 GB |

### Wiring the GPS

Connect the GPS to the board's 12-pin GPIO header (3.3 V logic):

| GPS | Board |
| --- | --- |
| TX | GPIO4 |
| RX | GPIO5 |
| 3V3 | 3V3 |
| GND | GND |

Other pins work too: put them in `espmaps/config.txt` on the SD card, e.g.

```
gps_rx=4
gps_tx=5
gps_baud=9600
```

The baud rate is detected automatically when `gps_baud` is left out, and
u-blox receivers are switched to 115200 baud and 5 position updates a second.

## Install

### 1. Flash the firmware

Open the web flasher (GitHub Pages of this repository,
`https://handyfox.github.io/espmaps/`) in Chrome or Edge, connect the board's
USB-to-UART Type-C port and click **Install**. Or download
`espmaps-merged.bin` from the firmware build and run:

```
esptool.py --chip esp32p4 write_flash 0x0 espmaps-merged.bin
```

### 2. Put the map data on the SD card

Format the card as **exFAT** (or FAT32), then download the script for your
computer from this repository's `scripts` folder
([get-maps.ps1](https://raw.githubusercontent.com/HandyFox/espmaps/main/scripts/get-maps.ps1) for Windows,
[get-maps.sh](https://raw.githubusercontent.com/HandyFox/espmaps/main/scripts/get-maps.sh) for macOS / Linux)
and run it. It fetches the newest **Map data** release (`data-...`):

- Windows: `powershell -ExecutionPolicy Bypass -File get-maps.ps1 E:`
- macOS / Linux: `bash get-maps.sh /Volumes/SDCARD`

Add a list of states to download only those (the national city search and
the routing file always come along): `get-maps.ps1 E: dc,md,va`.

The card ends up like this:

```
espmaps/
  maps/      xx.pmtiles per state, world.pmtiles
  search/    xx.emsx per state, us-areas.emsx
  route/     us.emrt.000, us.emrt.001, ...
  user/      settings, recent searches, saved places, trip (made by the device)
  config.txt (optional, GPS pins)
```

Large files are split into 1 GB parts; the device reads them as one file.

## Troubleshooting

- **"No map data found"**: the card needs an `espmaps` folder at its top
  level with `maps/`, `search/` and `route/` inside (the download script makes it).
- **"Looking for GPS..." stays**: check TX/RX aren't swapped and the module
  has power; the serial log (USB-to-UART port, 115200 baud) prints
  `no GPS data on GPIOx` while it searches. Indoors, a first fix can take a
  minute or more.
- **Card not detected**: use exFAT or FAT32 (not NTFS). Cards over 32 GB
  come exFAT from the factory, which works.
- **Search finds a far-away place only when you type its full name**: search
  looks near you first. When nothing nearby matches every word (say,
  "golden gate bridge" from Washington), it searches every state and lists
  the complete matches first. Add the city ("joe's pizza brooklyn") to be sure.
- **Route times**: on the board, expect about 1 second for a route across town
  and roughly 10 seconds for one across the country (most of that is reading
  the SD card). Alaska and Hawaii route only within themselves.
- **Status**: the app runs in the simulator and in CI on real map data; the
  firmware builds for the ESP32-P4, but hasn't been run on the board yet.
  Please report what you see on the hardware.

## How the data is made

Everything is built on GitHub's free runners by the **Map data** workflow
(Actions tab, *Run workflow*) and published as a release:

| Part | Source | Built by |
| --- | --- | --- |
| Map tiles | Protomaps vector tiles (OpenStreetMap), per state, from [reflectmaps](https://github.com/HandyFox/reflectmaps)' data release | copied as is |
| Search | reflectmaps' search packs (Overture Maps places and addresses, Census ZIPs) | `tools/em-search-build`: addresses folded into their streets, a compact word index, ~4x smaller |
| Routing | OpenStreetMap US extract (Geofabrik) | `tools/em-route-build`: car profile, contraction hierarchy, shapes and names |

File formats are described in [docs/FORMATS.md](docs/FORMATS.md).

## Repository

| Path | What it is |
| --- | --- |
| `core/` | C library shared by the device and the simulator: map renderer, PMTiles/vector tile reader, rasterizer, text, search, router, guidance, GPS |
| `app/` | The user interface (LVGL 9) and app logic |
| `firmware/` | ESP-IDF project for the board |
| `sim/` | Desktop simulator: runs the app from a script and saves screenshots |
| `tools/` | Rust tools that build the routing and search files |
| `scripts/` | SD card download scripts, workflow helpers |
| `flasher/` | Web flasher page |

### Build locally

```sh
# core tests
cmake -S core -B build/core && cmake --build build/core -j

# data tools
cd tools && cargo build --release

# routing file for any OpenStreetMap extract, then the routing tests
tools/target/release/em-route-build area.osm.pbf area.emrt --verify 1000 --tests area.tests 500
build/core/test_route area.emrt area.tests

# simulator (downloads LVGL)
cmake -S sim -B build/sim && cmake --build build/sim -j --target espmaps-sim
EM_FONTS=assets/fonts build/sim/espmaps-sim DATA_DIR sim/scripts/smoke.txt shots/

# firmware (ESP-IDF 5.5.5 or newer)
cd firmware && bash tools/build.sh
```

## Credits

Map data © OpenStreetMap contributors (ODbL); Overture Maps Foundation;
Protomaps; US Census Bureau. Fonts: Roboto and Material Icons (Apache 2.0).
UI: LVGL (MIT). Text rendering: stb_truetype (public domain).

## License

Code: Apache-2.0. Map data keeps its own licenses, listed above.
