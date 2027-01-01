# OpenRGB Headless

A headless fork of [OpenRGB](https://gitlab.com/CalcProgrammer1/OpenRGB) that strips
the entire Qt dependency (Qt5Widgets, Qt5Gui, Qt5Core, Qt5DBus) and ships only the
SDK server. The result is a small, GUI-less binary that exposes the OpenRGB SDK over
its standard TCP port (default `6742`) and nothing else: no GUI, no plugin loader,
no system tray, no installer-bundled `.dll`s for desktop frameworks.

The device controllers and the SDK protocol are unchanged from upstream.

| Build | Size |
|---|---|
| Upstream OpenRGB Windows portable | ~13 MiB download / ~25 MiB extracted |
| This fork (Windows x64, with hidapi/libusb/PawnIO DLLs + MSVC runtime) | **~9 MiB** |
| This fork (Linux x64, dynamic) | **~11 MiB** |
| This fork (macOS arm64, dynamic, Homebrew dylibs) | **~8.9 MiB** |

## Why

Upstream OpenRGB has [an open feature request for a headless mode](https://gitlab.com/CalcProgrammer1/OpenRGB/-/issues/2012)
that has been pending for years. This fork implements it as the smallest possible
patch on top of upstream. It exists for embedding OpenRGB inside other services as
a child process - the host speaks the SDK over loopback TCP and gets full
device-control access without bundling 12+ MiB of Qt runtime DLLs the SDK server
never actually uses.

The fork stays close to upstream so it can keep merging upstream device-controller
work, hardware detector improvements, and SDK protocol fixes. See
[`MAINTAINING.md`](MAINTAINING.md) for the upstream-sync workflow.

## What was removed vs. upstream

Everything that exists only to drive a graphical interface:

- `qt/` - every dialog, page, model, dialog .ui form, theme, font, icon, translation
- `dependencies/ColorWheel/` - pure `QWidget` colour-picker, only used by the GUI
- `PluginManager.cpp/h` and `OpenRGBPluginInterface.h` - the GUI plugin loader (uses
  `QPluginLoader` and the `QWidget` plugin ABI)
- `SuspendResume/` - every per-platform listener, all of which depended on
  `QAbstractNativeEventFilter` (Windows) or `QDBusConnection` (Linux/FreeBSD).
  The host that embeds the headless server is expected to detect OS power events
  itself and bounce the subprocess on resume.
- `Documentation/Images/` - GUI screenshots
- All Linux desktop / icon / AppStream metainfo / systemd / tmpfiles install rules
- The Windows `.exe` icon (`RC_ICONS`) - headless tools don't need one
- The macOS `.app` bundle config (Info.plist, .icns) - headless tools aren't bundles
- All translation files (`qt/i18n/*.ts`) and the `lrelease` / `embed_translations`
  qmake configs

## What stayed

Everything that's not GUI-bound:

- Every device controller under `Controllers/`
- The full OpenRGB SDK TCP protocol (`NetworkServer.cpp`, `NetworkProtocol.cpp`)
- All hardware detectors (`i2c_smbus/`, `hidapi_wrapper/`, `serial_port/`,
  `interop/`, `SPDAccessor/`)
- `ResourceManager`, `SettingsManager`, `ProfileManager`, `LogManager` - all
  Qt-free in upstream
- The `cli.cpp` CLI parser - flags that don't make sense headless
  (`--gui`, `--start-minimized`, `--client`) are accepted but ignored
- Cross-platform: CI builds and ships Windows and Linux binaries; macOS (arm64) builds from source (see Building)
- The qmake build system - kept as-is so upstream merges remain straightforward

## Fork additions

- **Reentrant controller lock**: a controller's state mutex may be re-acquired
  by a thread that already holds it. Upstream's `std::shared_mutex` deadlocks a
  controller whose LED update calls a locking getter while a network update
  waits for the lock (seen on ENE DRAM under a 30 fps stream).
- **No lost listen-thread wakeups**: the SDK server's per-controller threads
  can no longer miss a wakeup, which left a packet waiting for the next one to
  that controller, or hung a rescan in `join()` and stalled every client.
- **Stable ASRock channel order**: ASRock Polychrome USB RGB and ARGB headers
  take their R/G order from the `RGSwap` settings only, so a header no longer
  shows red for green on alternate boots. Onboard zones keep the hardware bit,
  and detection no longer clears hardware RGSwap bits.
- **Detection flow**: every detector is called directly, exactly as upstream
  does, with no timeout, worker thread or exception wrapper. The only addition
  is tagging each detected controller with its detector's name for the
  detector map.
- **Detector map**: at the end of every detection pass, and whenever a
  controller is added or removed (hotplug), the server writes
  `detector-map.json` into the configuration directory, mapping each detected
  device name to the `REGISTER_*_DETECTOR` name that produced it. The SDK
  device description carries only the device name, and the two differ wherever
  a table-driven detector registers one generic string and emits per-model
  names (`Corsair DRAM` produces `Corsair Vengeance RGB DDR5`), so without the
  map an SDK client cannot work out which key to write into `detectors`. First
  writer wins on a duplicate device name.

  ```json
  { "version": 1, "devices": { "Corsair Vengeance RGB DDR5": "Corsair DRAM" } }
  ```

- **Commander Core cooling over the SDK**: two packets outside the upstream ID
  range, `NET_PACKET_ID_NEXUS_COOLING_GET_STATUS` and
  `NET_PACKET_ID_NEXUS_COOLING_SET_DUTIES`, addressed by controller ID from
  protocol 6. A controller that implements `NexusCoolingDevice` (`NexusCooling.h`)
  answers them; every other controller replies with an unsupported ACK. The
  Commander Core controller owns the device, so cooling transactions (fan and
  pump RPM, temperatures, a software duty table) run on its worker thread under
  the same controller lock as lighting, and the SDK calls only read or replace
  cached state. The payload layouts are documented in
  `Controllers/CorsairCommanderCoreController/CorsairCommanderCoreCooling.h`;
  `tests/CorsairCommanderCoreCoolingTest.cpp` checks them.

  The standalone **Commander Duo** (`1B1C:0C56`, switch set to ARGB) uses the
  same SDK packets. A USB capture confirms two temperature probes and two
  idle speed entries. Fan presence and duty writes follow
  [FanControl.CorsairLink](https://github.com/EvanMulawski/FanControl.CorsairLink/tree/bfeca4d9e4ea6c8e5942b1a88b9d143c49b474b3/src/devices/commander_core)
  and the two resizable ARGB channels follow
  [OpenLinkHub](https://github.com/jurkovic-nikola/OpenLinkHub/blob/4bf0a064de6a4540d3480e85c2b7d1e39951d601/src/devices/cduo/cduo.go).
  `tests/CorsairCommanderDuoTest.cpp` exercises these paths with simulated HID.
  Fan and lighting control still need hardware validation. A Duo docked to
  an iCUE LINK hub stays on the separate LINK path.

- **Bus write health over the SDK**: every SMBus/I2C write made inside a
  controller's update calls (LEDs, zone LEDs, single LED, mode, zone mode,
  save mode) is counted against that controller as a success (`>= 0`) or a
  failure (`< 0`); reads are not counted. `NET_PACKET_ID_NEXUS_WRITE_HEALTH`
  (40002), addressed by controller ID from protocol 6 with an empty body,
  replies with the same packet ID and a 12-byte little-endian body:
  `uint32 write_failures`, `uint32 write_successes`,
  `uint32 ms_since_last_failure` (`0xFFFFFFFF` if the controller never failed).
  Counters start at zero when the controller is created and wrap at 2^32. An
  unknown controller ID gets an invalid-ID ACK, and a daemon without this
  packet answers it with an unsupported ACK.
- **Graceful exit over the SDK**: `NET_PACKET_ID_NEXUS_GRACEFUL_EXIT` (40003),
  protocol 6 and up. The body is optional and holds up to two little-endian
  `uint32` fields:

  | Offset | Field | Meaning |
  | --- | --- | --- |
  | 0 | `budget_ms` | Exit budget in milliseconds (default 1000, held to 50..10000) |
  | 4 | `flags` | Bit 0 `NEXUS_GRACEFUL_EXIT_FLAG_RELEASE_CONTROLLERS`: release every controller before exiting. Other bits are reserved, send 0 |

  Controllers whose `ReleaseOnDrainExit()` is true (Corsair V2 mice) are
  always released before exit even without bit 0, so their onboard DPI
  buttons work again after Nexus closes while every other device keeps
  drain-only exit behavior.

  An empty body, a budget-only body, or `flags` without bit 0 is a drain-only
  exit, exactly as before the flags field existed. The server stops accepting
  device-write packets (they get a not-allowed ACK), waits until every
  controller's packet queue is empty, then until every controller's device
  thread has finished its pending write (`RGBController::WaitForDeviceUpdate`
  with the budget as its bound), holds every controller so no queued update
  starts again, sends an ACK and exits the process. The ACK is OK and the exit
  code 0 when everything drained, generic-error and exit code 3 when the budget
  ran out first. The exit is `std::_Exit`: no controller destructor, static
  destructor, `atexit` handler or exit profile runs, so nothing writes to a
  device after the drain, which is also what a forced kill does; the
  difference is that no queued write is lost.

  With the release flag the drain keeps only half the budget, and after the
  ACK the server stops processing client packets and announcing device list
  changes, stops anything that could register a controller again (receiver
  watchers, late detectors: a controller registered from then on is deleted at
  once), and deletes every controller on worker threads so each driver's
  destructor hands its device back to its firmware (a Corsair V2 peripheral
  sets hardware mode). Controllers sharing a HID path, an I2C bus or a network
  or serial location are deleted in order on one worker; the groups run in
  parallel. The destructors' hand-backs are the only writes after the drain; a
  destructor that would persist state to flash skips it during an exit
  release. No delete starts after the budget, and the process exits with
  `std::_Exit` at the end of it either way. Exit code 4 means a release was
  still running at the deadline and may have been cut mid-transaction (the
  client should reclaim a bus mutex as after a kill). Exit code 5 means the
  release was asked for but left a controller unreleased without cutting a
  call (no budget left, a packet handler still running, or a delete not
  started before the deadline), so the client should ask again later.

  A daemon without this packet answers it with an unsupported ACK, which is how
  a client detects it; a daemon older than the flags field ignores it and only
  drains. The contract is for a single writing client: the client sends
  nothing after the request (unread bytes at exit can turn the close into a
  reset that drops the ACK), and writes from other clients, cooling hand-backs
  and controller worker threads are not covered by the drain.
  `tests/GracefulExitDrainTest.cpp` checks the controller wait.
- **Hand-back of excluded devices**: a driver that takes a HID device into
  software control and hands it back in its destructor can register a releaser
  with `REGISTER_HID_RELEASER(detector_function, release_function)`. The path
  of every device such a detector takes is recorded in `held-devices.json` in
  the configuration directory before the detector runs, and removed once its
  controller is deleted, so only a daemon killed while holding a device (or an
  exit release cut short) leaves an entry behind. When a later detection pass
  finds a listed device with its detector disabled, the releaser runs once for
  it, and only after the entry's removal is saved, so a configuration
  directory that cannot be written never releases a device in every later
  process. A device the list does not name is never touched: a device the
  user kept from Nexus may be driven by another app. Entries not seen for
  thirty days are dropped, and the list holds at most 64. A releaser may write
  only the hand-back, never lighting. Corsair V2 peripherals have one: it reads
  the render mode and sets hardware mode unless it already reads hardware.
  `tests/ReleaseOnExitTest.cpp` checks the request, the release groups, the
  list and the Corsair V2 packets.
- **Release of single devices**: the `Detectors` settings object takes a
  `released_devices` array of `{location, name, serial}` objects (location
  required), read at each detection start. A controller whose location, name
  and serial all match one is deleted as it registers, so its destructor
  hands the device back while the other devices of its detector stay in
  control; its held entry is kept, since other controllers may share the
  path. A client pushes the array with the other detector settings and then
  rescans, which closes every controller and detects again.
- **Corsair V2 mouse DPI buttons in software mode**: software lighting mode
  stops the mouse firmware acting on its DPI buttons. For the mice in
  `corsair_v2_dpi_device_list` (Dark Core RGB Pro and Pro SE) the controller
  reads the button reports from the mouse's interface 2 collection (usage page
  0xFF42, usage 0x0002), steps through the stages, stops at the first and last
  stage like the firmware, and draws the stage on the three DPI dots in the
  stage's color over whatever the user's lighting sets there. A mouse that
  answers its enabled-stage mask keeps its own stages and each step is
  written to its stage index. A mouse that refuses it (the Dark Core RGB Pro
  refuses every stage property) steps the stages Nexus sets, and each step
  writes the DPI to the active DPI properties; until stages are set the DPI is
  left alone. A mouse without that collection is left as before.
- **Host DPI stages over the SDK**: `NET_PACKET_ID_NEXUS_DPI_GET_INFO` (40004)
  and `NET_PACKET_ID_NEXUS_DPI_SET_STAGES` (40005), addressed by controller ID
  from protocol 6. A controller that implements `NexusDpiDevice`
  (`NexusDpiStages.h`) and handles host DPI answers them; every other
  controller replies with an unsupported ACK, as does an upstream daemon. The
  info reply carries the DPI limits, the default stages, the stages Nexus
  set and the mouse's own stages; SET_STAGES replaces the list (an empty list
  clears it) and is rejected as invalid data for a stage count or DPI outside
  the limits, or on a mouse with stages of its own. The byte layouts are in
  `Controllers/CorsairPeripheralV2Controller/CorsairPeripheralV2Dpi.h`;
  `tests/CorsairPeripheralV2DpiTest.cpp` checks them, the report parsing and
  the stage stepping.

## License

OpenRGB is licensed under the **GNU General Public License, version 2 or later**
(GPL-2.0-or-later). This fork inherits the same license. The
[`LICENSE`](LICENSE) file in the repo root applies to the entire codebase.

The original upstream copyright belongs to Adam Honse (CalcProgrammer1) and
contributors. The headless patches are visible in [the diff against upstream
master](https://github.com/hello-nexus/openrgb-headless/compare/main...headless).

## Building

### Windows (MSVC + qmake/jom)

```cmd
qmake OpenRGB.pro CONFIG+=release
jom -j %NUMBER_OF_PROCESSORS%
```

You still need a Qt5 install for `qmake` itself (it's the build tool), but the
resulting `OpenRGB.exe` links zero Qt libraries.

The exe (and the hidapi/libusb DLLs) link the MSVC runtime dynamically, so the
machine needs a Visual C++ redistributable at least as new as the toolset that
built them; an older `msvcp140.dll` crashes the daemon before `main`. The CI
artifact sidesteps this by shipping `msvcp140.dll`, `msvcp140_codecvt_ids.dll`,
`vcruntime140.dll` and `vcruntime140_1.dll` next to the exe (app-local). For a
local build, copy them from `%VCToolsRedistDir%\x64\Microsoft.VC*.CRT\`.

### Linux

```bash
sudo apt install qtbase5-dev libusb-1.0-0-dev libhidapi-dev libmbedtls-dev pkg-config build-essential
qmake OpenRGB.pro CONFIG+=release
make -j$(nproc)
```

Verify the binary is Qt-free:

```bash
ldd ./openrgb | grep -i qt
# (should produce no output)
```

### macOS (Homebrew + qmake)

```bash
brew install qt@5 libusb hidapi mbedtls@3 pkg-config
export PATH="$(brew --prefix qt@5)/bin:$PATH"
qmake OpenRGB.pro CONFIG+=release
make -j$(sysctl -n hw.ncpu)
```

The macOS build produces a plain Mach-O console binary (not a `.app`
bundle). Verify it links no Qt frameworks:

```bash
otool -L ./openrgb | grep -i qt
# (should produce no output)
```

CI covers Windows and Linux only; the macOS (arm64) binary is built from source with the steps above. x86_64 macOS is not
currently exercised by CI but the source paths are preserved.

## Running

```
OpenRGB --server --server-port 6742 --noautoconnect
```

The TCP SDK server listens on the port and accepts clients. There is no GUI, no
window, no tray icon - it is a pure background process. `--noautoconnect`
prevents auto-connecting to a remote OpenRGB instance and is the right default
for an embedded server.

CLI flags supported:

| Flag | Effect |
|---|---|
| `--server` | Run the SDK server (always implied in this fork) |
| `--server-port <n>` | Port to listen on (default 6742) |
| `--noautoconnect` | Don't auto-connect to a remote OpenRGB instance |
| `--nodetect` | Skip device detection |
| `--config <dir>` | Configuration directory (defaults to platform-specific) |
| `--profile <name>` | Load a profile at startup |
| `--list-devices` | Print detected devices and exit |
| `--loglevel <level>` | `fatal` / `error` / `message` / `verbose` / `debug` / `trace` |

GUI-only flags (`--gui`, `--start-minimized`, `--client`) are accepted but ignored.

## Maintaining

See [`MAINTAINING.md`](MAINTAINING.md) for the upstream-sync workflow and CI gate.
Sync-gate scripts live in `scripts/sync/` and their committed lock and bundle lists
live in `sync/`.

## Credits

All upstream code © Adam Honse (CalcProgrammer1) and the OpenRGB contributors.
Headless build patches by [hello-nexus](https://github.com/hello-nexus).
