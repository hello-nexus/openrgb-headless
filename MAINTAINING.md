# Maintaining the openrgb-headless fork

This fork tracks `gitlab.com/CalcProgrammer1/OpenRGB` upstream and applies a small
set of deletions / edits to strip Qt and the GUI. The goal is to make upstream
syncs cheap so we keep getting new device controllers, hardware detector
improvements, and SDK protocol fixes for free.

## Branch layout

- `headless` (on `origin`) - the headless fork branch containing all GUI
  deletions, the rewritten `OpenRGB.pro`, the rewritten `startup/startup.cpp`,
  sync-gate files (`scripts/sync/`, `sync/`), and the headless `README.md` /
  `MAINTAINING.md`. CI publishes binaries from this branch.
- `up/master` (remote `up` = `https://gitlab.com/CalcProgrammer1/OpenRGB.git`) -
  upstream OpenRGB. Upstream syncs merge directly from `up/master` (or an
  upstream commit SHA) into a short-lived `upstream-sync-<YYYY-MM-DD>` branch
  and land via pull request into `headless`. There is no `main` branch on
  `origin`.

## Initial fork setup (already done)

```bash
git remote add upstream https://gitlab.com/CalcProgrammer1/OpenRGB.git
git fetch upstream
git checkout -b main upstream/master
git push -u origin main
git checkout -b headless main
# ... apply patches, delete GUI files ...
git push -u origin headless
```

## Routine upstream sync

Sync weekly, or sooner whenever 30 upstream commits are pending. Never merge more
than 30 upstream commits in a single sync; if the backlog is larger, split it into
slices at upstream commit boundaries (`git merge <upstream-sha>`) so each slice
passes the pull request gate on its own.

Every sync goes through a branch `upstream-sync-<YYYY-MM-DD>` (a hyphen, not a
slash, because `origin` already has an `upstream-sync` branch) and a pull
request into `headless`. Do not push sync merges directly to `headless`.

```bash
git fetch up
git fetch origin

# Check how many upstream commits are pending
git rev-list --count origin/headless..up/master

# 1. Create a sync branch from origin/headless
git checkout -b upstream-sync-YYYY-MM-DD origin/headless

# 2. Merge upstream (use <upstream-sha> instead of up/master if >30 commits are pending)
git merge up/master
# Resolve conflicts:
#  - OpenRGB.pro almost always conflicts (we restructured it).
#    Take both sides carefully: keep our headless edits, integrate any
#    new SOURCES/HEADERS lines for new controllers from upstream.
#  - startup/startup.cpp may conflict if upstream changed it.
#    Take our version unless upstream changed something fundamental.
#  - README.md / MAINTAINING.md - always take ours.
#  - Any new files under qt/ that upstream added - `git rm` them and re-commit.

# 3. Regenerate the sync lock files in the sync branch.
# Pass both the pre-sync (origin/headless) lock and the new lock so a detector
# renamed upstream stays in required-detectors.txt and triggers the check.
python3 scripts/sync/list-detectors.py > sync/detectors.lock
git show origin/headless:sync/detectors.lock > /tmp/base-detectors.lock
python3 scripts/sync/required-detectors.py \
  --service /path/to/nexus-service \
  --lock /tmp/base-detectors.lock \
  --lock sync/detectors.lock > sync/required-detectors.txt
rm -f /tmp/base-detectors.lock
python3 scripts/sync/check-required-detectors.py

# 4. Build, run the test suite, and smoke-test locally
qmake OpenRGB.pro CONFIG+=release
make -j$(nproc)
./tests/run-tests.sh .
./openrgb --server --server-port 6742 --noautoconnect &
nc -z 127.0.0.1 6742 && echo "server ok"
kill %1

# 5. Commit the updated lock files, push the sync branch, and open a PR into headless
git add sync/detectors.lock sync/required-detectors.txt
git commit -m "chore(sync): refresh detector lock files"
git push -u origin upstream-sync-YYYY-MM-DD

# 6. Read the "Detector table diff" sections on the pull request's run page
# (windows and linux jobs). Nothing is committed for them.
```

## Files we own (always keep ours on conflict)

- `README.md`
- `MAINTAINING.md`
- `.github/workflows/headless.yml`
- `OpenRGB.pro` (merge intelligently — see below)
- `startup/startup.cpp` (we deleted the GUI branches)
- `startup/main_Windows.cpp` (we removed the QApplication include)
- `startup/main_FreeBSD_Linux_MacOS.cpp` (we removed macutils.h include)

## Files we deleted (re-delete on conflict)

If upstream re-adds any of these in a merge, `git rm` them again:

- `qt/` — entire directory
- `dependencies/ColorWheel/` — entire directory
- `SuspendResume/` — entire directory
- `PluginManager.cpp`, `PluginManager.h`
- `OpenRGBPluginInterface.h`
- `Documentation/Images/` — GUI screenshots
- `README-HEADLESS.md` — superseded by `README.md`
- `.github/workflows/pr_opened.yml` - upstream GitLab redirect greeting
- `.github/workflows/issue_opened.yml` - upstream GitLab redirect greeting

## Files we relocated

- `qt/hsv.{cpp,h}` → `hsv.{cpp,h}` (top level). Several controllers
  `#include "hsv.h"`. Upstream merges that touch `qt/hsv.cpp` will conflict —
  apply the change to the top-level `hsv.cpp` instead.

## OpenRGB.pro conflict-resolution playbook

When upstream merges touch `OpenRGB.pro`:

1. **Upstream added a controller**: take their new `Controllers/...cpp/.h`
   lines into our SOURCES/HEADERS. Our deletions don't affect controller files.
2. **Upstream added a new GUI file**: drop their addition. Our `OpenRGB.pro`
   doesn't reference `qt/`, FORMS, RESOURCES, TRANSLATIONS, ColorWheel, or
   PluginManager — keep it that way.
3. **Upstream changed Qt version requirements** (`QT += widgets-foo`): drop
   their addition. Our `QT =` line clears all Qt modules.
4. **Upstream changed `lrelease` / `embed_translations` / icon / desktop
   install rules**: drop their addition. We don't ship a desktop entry.
5. **Upstream changed dependencies** (`hidapi`, `libusb`, `mbedtls`): take
   their changes. We use the same hardware backends.
6. **Upstream changed CLI flags** in `cli.cpp`: take their changes. We support
   the same CLI surface; our `startup/startup.cpp` ignores GUI-only flags.
7. **Upstream's precompiled header** (`CONFIG += precompile_header`,
   `PRECOMPILED_HEADER`): leave it out. It only speeds up builds; the headless
   `.pro` builds without it (CI: Windows and Linux).

## Fork-specific patches (not upstream-identical)

### DetectionManager.cpp - detector name tagging

**What we changed:**

1. Added `DetectionManager::TagDetector(result, name)`, which sets
   `detector_name` on every controller a detector returned. `name` is taken by
   value.
2. Wrapped the 8 detector-invocation sites (I2C device, I2C DIMM, I2C PCI, HID
   safe-mode, `RunHIDDetector`, `RunHIDWrappedDetector`, miscellaneous device,
   USB serial)
   as `TagDetector(<upstream's detector call>, <that site's own name>)`.
3. `RegisterRGBController` falls back to the shared `detection_string` when a
   controller has no `detector_name` (detectors that register from inside their
   own body).

**Why:** `detector-map.json` maps device names to the detector key a client
must denylist. Detectors themselves are called directly, as upstream; there is
deliberately NO timeout, worker thread, try/catch or `<future>` wrapper (a
detached timed-out worker leaked controllers and held pointers into a freed
HID device list).

**Rules when merging upstream:**

- Pass the site's loop-local immutable name (`i2c_device_detector_strings[idx]`,
  `<detectors>[idx].name`, `detector.name`, `detector->name`), never the shared
  `detection_string` member. HID detectors also run on hidapi's hotplug thread,
  which rewrites `detection_string` concurrently. The fallback in
  `RegisterRGBController` still reads it and can race the same way; it only
  applies to self-registering detectors.
- If upstream touches an invocation line, keep their call and keep the
  `TagDetector(` wrapper around it. A new detector category gets the same
  wrapper with its own name.
- If upstream ever adds a timeout or wrapper of its own, drop this tagging
  only if `detector_name` is set another way.

### OpenRGB.pro - macOS headless build

**What we changed:** inside the `macx { }` block,

1. `CONFIG -= app_bundle` so the build emits a plain Mach-O console
   executable instead of a `.app` bundle.
2. Added `-framework IOKit` and `-framework CoreFoundation` to `LIBS`.

**Why:** the headless fork ships a console binary on every platform, not a
macOS `.app`. `IOKit` + `CoreFoundation` are required by
`dependencies/macUSPCIO/macUSPCIOAccess.h` (uses `IOServiceMatching`,
`kIOMasterPortDefault`, etc.); upstream used to get them transitively via
Qt's `QtGui` framework, which the headless build no longer links.

**Conflict resolution:** if upstream edits the `macx` block, keep both
changes on top. They are additive - neither line affects upstream's
macOS GUI build.

### ENESMBusController.cpp - first-generation fallback for unknown device strings

**What we changed:** in the constructor's final `else` (device string matches
no known variant), dropped upstream's `led_count = 0` (added in upstream
05983e2d) and restored the "assume first generation controller" comment.

**Why:** upstream skips a zero-LED controller only in the DRAM detector. The
motherboard, GPU and XPG S40G detectors still register it, with zones from the
config table, and `SetAllColorsDirect` then sends `led_count * 3 = 0` bytes: an
ASUS board or GPU with an unlisted string shows up and ignores every Direct
frame. Before 05983e2d those chips fell back to V1 registers and worked.

**Conflict resolution:** if upstream edits this `else` branch, keep their
change but leave `led_count` unset there. Drop this patch once upstream gates
every ENE detector on `GetLEDCount() > 0` or adds the missing strings.

### RGBController.h - reentrant AccessMutex

**What we changed:** `AccessMutex` is a `ReentrantSharedMutex`
(`RGBController/ReentrantSharedMutex.h`) instead of a `std::shared_mutex`. It
has the same four operations; a thread that already holds the mutex (shared or
exclusive) re-acquires it as a counter bump.

**Why:** `DeviceCallThreadFunction()` holds `AccessMutex` shared around
`DeviceUpdateLEDs()`, and controllers such as ENE call `GetActiveMode()` from
there, which takes it shared again. When a network `UpdateLEDs` is already
queued for the exclusive lock, `std::shared_mutex` (Windows SRW, macOS)
blocks the nested shared acquire behind the writer, and that controller never
updates again. Measured on an ENE DDR4 kit streamed at 30 fps: one stick
deadlocked within minutes while its twin on the same SMBus kept working.

**Conflict resolution:** keep our type on the `AccessMutex` line in
`RGBController.h` and the header in `OpenRGB.pro`. Call sites need nothing:
they only use `lock`, `unlock`, `lock_shared` and `unlock_shared`.

**Upstream PR candidate:** Yes. Drop this patch once upstream stops taking
`AccessMutex` recursively.

### NetworkServer.cpp - listen-thread wakeups

**What we changed:** the per-controller and ProfileManager listen threads wait
on `start_cv` with a predicate (`ListenThreadHasWork`: queue not empty, or
told to stop), release `start_mutex` as soon as they wake, and every notify
goes through `WakeListenThread`, which takes `start_mutex` before notifying.

**Why:** the threads waited with no predicate and producers notified without
`start_mutex`, so a notify between a thread's queue check and its wait was
lost. A queued packet then waited for the next packet to the same controller,
and a lost shutdown notify left `SetControllers()` hanging in `join()` with
`controller_threads_mutex` held, which stalls every client.

**Conflict resolution:** keep the two helpers above
`RGBController_UpdateCallback`, the predicate waits, and `WakeListenThread`
at every notify site; a new listen thread or enqueue site follows the same
pattern.

**Upstream PR candidate:** Yes.

### ASRockPolychromeUSBController.cpp - header RGSwap from settings, onboard keeps the hardware bit

**What we changed:** `SetDeviceInfo()` takes the `rgswap` of the RGB and ARGB
headers (zones 0-3 and 7) from the `RGSwap` settings alone (read on the first
run too, after the defaults are written) instead of `hardware bit || setting`,
and logs a warning when the hardware bit is set but the setting is off. The
onboard zones (PCH, IO Cover, PCB) keep `hardware bit || setting`, as upstream
has it. The register write at detection is `hardware byte | final flags` and
never clears a bit. `SetupZones()` in `RGBController_ASRockPolychromeUSB.cpp`
zeroes the register (`SetRGSwap(false)`) when zone 0 reports Direct, before the
first Direct frame. One warning line per device logs the raw register byte,
the available-zone mask and each available zone's final flag.

**Why:** Direct mode writes 0 to the hardware RGSwap register and swaps R and
G in software from the flag latched at detection. The register's value at
detection varied from boot to boot, so a board's ARGB header showed red for
green on alternate boots (Z790 Taichi Lite, Addressable Header 3/Audio).

**Conflict resolution:** keep the unconditional settings read loop,
`newdev_info.rgswap = rgswapconfig[zonecnt] || (onboard && hw_rgswap)` and the
OR'ed register write, plus the Direct `SetRGSwap(false)` in `SetupZones()`.

**Upstream PR candidate:** Yes.

### Controllers/AsusSuperIORGBController - fork-only controller

**What we added:** a new controller folder (no upstream equivalent) for the
12V RGB header that ASUS boards without an Aura chip drive through the Nuvoton
Super I/O (LDN 0x12/0x13/0x15). The detector matches the exact DMI baseboard
name and the chip ID before any write. On Windows each config-mode access holds
`Global\ASUS_SIO_MUTEX` and `Global\ASUS_ISABUS_MUTEX` when they exist (opened,
never created) plus `Global\Access_ISABUS.HTP.Method`, with bounded waits.

**Conflict resolution:** none expected; the folder is picked up by the
`Controllers/*` globs. If upstream adds support for the same boards, drop ours
in favor of theirs.

**Upstream PR candidate:** Yes, once confirmed on hardware.

### Controllers/EVisionKeyboardController/IroncladV3KeyboardController - fork-only controller

**What we added:** a driver of its own for the Designed By GG Ironclad V3
(320F:511E). It sends live colors only (commands 03, 12 and 13) and never
writes the keyboard's settings or stored colors, which the EVision V2 driver
does.

**Conflict resolution:** none expected; the folder is picked up by the
`Controllers/*` globs. If upstream adds 320F:511E to its EVision detectors,
keep only one registration, or both drivers open the same interface.

**Upstream PR candidate:** Yes.

### Controllers/ColorfulMBoardController - fork-only controller

**What we added:** a driver of its own for the ARGB headers of the Colorful
MBoard (2F4C:1013, interface 1). It replays the board's vendor color stream as
recorded (314 LEDs in 16 packets and an FF commit, one frame about every 63 ms)
and nothing else, with one resizable zone per header (ARGB 1-3 at stream
offsets 0, 60 and 120). After a failed write or any input from the board it
writes nothing more until the OpenRGB process restarts. On Windows it pauses
after a whole frame before the system sleeps. The board's LampArray interface
gets no detector of its own.

**Conflict resolution:** none expected; the folder is picked up by the
`Controllers/*` globs. If upstream adds 2F4C:1013, keep only one registration.

**Upstream PR candidate:** Yes.

### NetworkServer.cpp - no LED echo to the writing client

**What we changed:** `ProcessRequest_RGBController_UpdateLEDs`,
`UpdateZoneLEDs` and `UpdateSingleLED` set the thread-local
`led_write_client` around the controller call, and
`SendRequest_RGBController_SignalUpdate` skips that client for
`RGBCONTROLLER_UPDATE_REASON_UPDATELEDS`. Every other client, and every other
update reason, is queued as before.

**Why:** the writer already holds the colors it sent. Nexus streams every
controller at 30 fps and discarded the echo: on a HYTE Y70 it was 312 TCP
segments/s (26.7 KB/s) of loopback traffic and the send-thread work behind it.

**Conflict resolution:** keep the `led_write_client` set/clear around the
three `Update*LEDs` calls and the `continue` at the top of the client loop.
`RGBController::UpdateLEDs`, `UpdateZoneLEDs` and `UpdateSingleLED` must keep
raising `SignalUpdate` on the calling thread, or the skip stops matching.

**Upstream PR candidate:** Maybe (a protocol behavior change for SDK clients).

### RGBController.cpp - device call thread waits on a condition variable

**What we changed:** `DeviceCallThreadFunction()` waits on `DeviceCallCV`
(predicate: a call flag set, or `DeviceThreadRunning` cleared) instead of
`sleep_for(1ms)`. Every flag setter (`UpdateLEDs`, `UpdateMode`,
`UpdateLEDsInternal`) and both `DeviceThreadRunning = false` sites call
`WakeDeviceCallThread()`, which takes `DeviceCallMutex` before notifying. The
flag checks, flag-clear positions, mutexes and `DeviceUpdate*` calls are
unchanged.

**Why:** each controller thread woke on every 1 ms tick while idle (690-870/s
per thread measured on a HYTE Y70).
The wait also dispatches a queued update immediately instead of on the next
1 ms tick.

**Conflict resolution:** a new site that sets `CallFlag_*` or clears
`DeviceThreadRunning` must call `WakeDeviceCallThread()`, or the update waits
for the next unrelated wakeup and `join()` in `Shutdown()` hangs.

**Upstream PR candidate:** Yes.

### DetectionManager.cpp / cli.cpp - `--dump-detectors`

**What we changed:** added `DetectionManager::DumpDetectors()` and a pre-scan
for `--dump-detectors` at the top of `cli_pre_detection()`. It prints every
statically registered detector as one sorted JSON object per line with resolved
integer IDs and exits 0 before `ResourceManager` initialization, device
detection, or config directory writes. On Windows, Linux, and Apple Silicon
macOS no hardware driver runs before `cli_pre_detection()`; on macOS x86_64
builds `main_FreeBSD_Linux_MacOS.cpp` calls `InitMacUSPCIODriver()` before
`cli_pre_detection()`.

**Why:** the sync gate needs the exact compiled detector table per platform,
with `#define` constants and `#ifdef` branches resolved by the compiler.

**Conflict resolution:** keep the `--dump-detectors` pre-scan above the option
loop in `cli_pre_detection()` and the declaration/definition of
`DumpDetectors()` in `DetectionManager.h/.cpp`. If upstream adds a new detector
registration vector to `DetectionManager`, include it in `DumpDetectors()` and
add its `kind` and ID field names to `KIND_ID_FIELDS` in both
`scripts/sync/check-protected-detectors.py` and `scripts/sync/detector-diff.py`.

**Upstream PR candidate:** Maybe.

### SPDAccessor/EE1004Accessor_Linux.cpp / SPD5118Accessor_Linux.cpp - leave the DIMM on SPD page 0

**What we changed:** both `readEEPROM()` read the sysfs `eeprom` file through
`ReadSysfsEepromThenSelectPage0()` (`SPDAccessor/SysfsEepromRead_Linux.h`):
`pread` of the whole EEPROM, then a lone unbuffered 1-byte `pread` at offset 0
on every path, failed or short reads included.

**Why:** the kernel ee1004 and spd5118 drivers keep the page of the last read
selected. The full read for the JEDEC ID (byte 0x140, page 1 on DDR4) left the
DIMMs on page 1 after every DRAM detection, and a reboot from Linux handed the
BIOS the wrong SPD page (measured on a Z690 DDR4 board under Bazzite). A
buffered `ifstream` read of byte 0 would refill its buffer from offset 0 to the
end of the file and finish on the last page again. Windows uses
`DDR4DirectAccessor` and `DDR5DirectAccessor`, whose `at()` selects page 0
again before it returns (next entry).

**Conflict resolution:** keep any upstream change to how these accessors read
the file going through the helper, and keep `tests/SysfsEepromPage0Test.cpp`
wired into `tests/run-tests.sh`.

**Upstream PR candidate:** Yes.

### SPDAccessor/DDR4DirectAccessor.cpp / DDR5DirectAccessor.cpp / SPDMutex.h - SPD reads under the global SMBus mutex, back on page 0

**What we changed:** `SPDDetector::detect_memory_type()`, `isAvailable()` and
`at()` hold the bus (`ScopedTransferLock`, `i2c_smbus/i2c_smbus.h`,
re-entrant on the owning thread) and then the global SMBus mutex
(`ScopedSmbusMutex`, `SPDAccessor/SPDMutex.h`, skipped when
`shared_smbus_access` is off) across the page select, the read and the page 0
restore. The mutex wait is bounded to 1.5 s and a timeout skips the access
without writing: the detector stops before any transfer, so a busy mutex never
sends a DDR4 module into the DDR5 probe's MR11 write, and an accessor fails
every later byte at once. `SPDWrapper` holds both locks across each JEDEC ID,
part number and manufacturer byte read, so a refused wait fails the whole read
before any byte and leaves the module unreadable (JEDEC ID 0, empty part
number, manufacturer bytes 0xFF), never a partial ID. `at()` restores page 0 with retries whenever the page
moved. A DDR4 page write that is not acknowledged still reads the byte unless
byte 0 shows the module on page 0; DDR5 retries a failed page write once and
reads the byte either way. `SMBusMutexLock()`
(`i2c_smbus/Windows/SMBusExitGate.cpp`) is re-entrant on the owning thread, so
the transfers inside an SPD read take the mutex again without touching the exit
gate's shared lock, and the exit waits for the outer SPD lock.

**Why:** an SPD read switches the page in one transfer and reads in another,
so iCUE or Libre Hardware Monitor taking the bus in between read the wrong
page, and a read that stopped midway could leave the DIMMs off page 0. Taking the bus lock before the mutex matches a PawnIO transfer's
order, so the two cannot deadlock.

**Conflict resolution:** keep both locks in the accessors in that order and
the page 0 restore before they are released. Keep `ScopedSmbusMutex` going
through `SMBusMutexLock()`, never a plain wait, or the exit gate cannot see
it. Keep `tests/SPDPageResetTest.cpp` wired into `tests/run-tests.sh`.

**Upstream PR candidate:** Maybe (the exit gate is fork-only).

## Held upstream changes

Upstream changes this fork deliberately does not carry yet. Each entry names the commit on our branch that holds it out. Reverting that commit takes the upstream change when ready, except where the entry says otherwise.

- **`8e12f5b6` (MSIMotherboard761Controller: Gen1 port init, JRGB1, and hardware modes):** Held out by `8d9ae735`. Conflicts with our MSI 761 hardware modes implementation: it exposes unverified modes `0x04` and `0x05`, maps 185-byte `MSI_MODE` enums and scaled brightness instead of native 761 mode values and 1..5 brightness, initializes `direct_mode = true` without non-clobbering 0x50 readback, and adds unverified `EnsureGen1Ready()` HID writes (`0xBA`/`0xBB`/`0x84`) on the first `Update()` for all MSI 761 boards. Keeps staying held out; MS-7E83 JRGB1 support would need to be cherry-picked separately after hardware verification.
- **`53edb1e3` (NollieController: Nollie 8 Plus moved from HID to USB CDC serial):** Held out by `4248310b` (the rest of `53edb1e3` for Nollie 16 Plus and NollieOS 3 serial controllers is kept). `nexus-service` has no native driver for Nollie 8 Plus (`0x3A59:0x92A8`), so moving it off HID would drop detection for existing HID firmware users. Upstream comments in `NollieDevices.cpp` and `NollieCDCController.cpp` still list Nollie 8 Plus under the serial controller; in this fork no serial detector is registered for it.
- **`efb08570` (MSIGPUv2Controller: `"MSI GeForce RTX 5060 Ti 8G Gaming Trio OC"`, `0x5360`):** Held out by `556c73d2`. Duplicates our existing `"MSI GeForce RTX 5060 Ti Gaming Trio OC"` (`MSI_RTX5060TI_GAMING_TRIO_OC_SUB_DEV`, `0x5360`) on the same PCI ID and I2C address `0x68`. Do not take this one by reverting `556c73d2`: that would register the card twice. To follow upstream's name, remove our registration and define in the same commit that restores upstream's.
- **`a4244aba` (GigabyteRGBFusion2USBController: IT5711 LED10/LED11 counts, lid-keyed defaults, and ambiguous-board generic fallback):** Held out by `f0940220`. Saved per-zone state in `nexus-service` is keyed by zone position and would shift onto wrong zones for the boards that fall back to the generic layout, fixed single-LED zones switching to multi-LED direct strips lack hardware verification, and grown zones require the service to ignore stale saved counts on fixed zones first.

## Verifying after a merge

The CI workflow at `.github/workflows/headless.yml` runs four jobs on every pull
request and push to `headless`: `sync-gate`, `windows`, `linux`, and
`known-devices` (which runs after the two builds). There is no
macOS CI job; macOS (arm64) is built locally from source. Branch protection on
`headless` enforces `sync-gate`, `windows`, and `linux` as required status checks
(repository admins can still bypass).

On any normal fork commit that changes detector registrations or adds a test:
- Regenerate `sync/detectors.lock` (`python3 scripts/sync/list-detectors.py > sync/detectors.lock`) and commit it.
- Wire every new `tests/*.cpp` file into `tests/run-tests.sh` (unwired files fail the test runner).

### Gate checks and how to handle a red check

- **Detector table lock (`sync/detectors.lock`)**: `scripts/sync/list-detectors.py`
  parses every `REGISTER_*_DETECTOR*` registration under `Controllers/` as source
  text and compares the output to `sync/detectors.lock`. It runs fast without a
  build and catches added, removed, or renamed registration macros across all OS
  source files, but symbolic `#define` values stay unevaluated and `#ifdef`
  branches are not resolved. If this fails, regenerate the lock with
  `python3 scripts/sync/list-detectors.py > sync/detectors.lock`, review the diff,
  and commit the updated lock.
- **Compiled detector dumps (not committed)**: after building, the `linux` and
  `windows` jobs run the binary with `--dump-detectors` and upload the dump as
  an artifact (`detectors-linux-jsonl` / `detectors-windows-jsonl`, kept 1
  day). Unlike `sync/detectors.lock`, a dump holds the compiler-resolved
  numeric IDs (so a changed `#define` constant is caught) and the exact per-OS
  `#ifdef` registration set. Each job then compares its dump against the dump of
  the base commit: the previous `headless` commit on a push, the base-branch
  commit the pull request is merged onto on a pull request (the first parent of
  the merge commit CI builds), and the merge base with `headless` on a manual
  run (or the `base_sha` input). `scripts/sync/fetch-base-dump.py` takes the
  base dump only from the artifact of a push run of this workflow on exactly
  that commit; a pull request run is filed under the pull request's head commit
  but builds the merge result, so its artifact is never used. With no such
  artifact, which includes a base whose push run is more than a day old because
  the artifact has expired, the job rebuilds the base commit and dumps it (this
  roughly doubles the job time), and fails when the rebuild does not compile or
  cannot dump: start a manual run with `base_sha` set to the last good commit
  to get the comparison for the fixing commit. A manual run does not satisfy a
  required check, so that fixing commit lands by an admin with the manual run
  as its evidence. The comparison is left out in two cases
  only, both stated on the run page: the base is the commit being built, or the
  base is listed in `sync/detector-comparison-start.txt` and its `cli.cpp` has
  no `--dump-detectors` (the last `headless` commit without the option; a
  listed commit that has the option is compared as usual). Delete that file
  once a commit with the option is on `headless`.
- **Detector table diff (`scripts/sync/detector-diff.py`)**: writes added,
  removed, renamed, re-identified, and default-changed registrations between the
  base dump and the fresh dump to the job summary of the `linux` and `windows`
  jobs, marking any in `sync/known-devices.json`. It always exits 0. Added
  detectors are reported here and never fail a build.
- **Protected detectors (`scripts/sync/check-protected-detectors.py`)**: fails
  the `linux` or `windows` job when a registration present in the base dump is
  removed, renamed, re-identified, or disabled by default in the fresh dump and
  it belongs to a detector the Nexus service relies on
  (`sync/required-detectors.txt`) or to an entry of `sync/known-devices.json`.
  The `known-devices` job runs the same script over both fresh dumps and fails
  when a known device resolves on no platform, or when the list is empty. If the
  change is intended, acknowledge it in the same commit:
  - known device: update or remove its entry in `sync/known-devices.json` (set
    `"enabled_by_default": false` on the entry for a detector that is meant to
    stay off by default);
  - required detector removed, renamed, re-identified or disabled by default:
    paste the lines the failing check prints into
    `sync/acknowledged-detector-changes.txt`. Each line names one detector, the
    base commit, and every registration of that detector at the base commit and
    in the build. It applies only when all of these are exactly what the run
    sees: a different change to the same detector fails, and the line stops
    applying once the change is on `headless`. The `linux` and `windows` jobs
    each print their own line when the detector's registrations differ per OS.
    A line is bound to the base commit, so land an acknowledged change only
    from a branch that contains the current `headless` tip: when `headless`
    moved, merge it, set `base_commit` in the lines to the new tip (or paste
    the lines the next failing run prints) and let CI run again. A change
    merged from a stale branch turns the push run on `headless` red; a manual
    run on `headless` with `base_sha` set to the commit the lines name gives
    the comparison. CI warns about lines written against another commit; delete
    them. A detector whose name is gone from the source on every OS also needs
    its old name in `sync/acknowledged-removals.txt` for the required-names
    check.
- **Known-devices list (`sync/known-devices.json`)**: evidence tags are `lab`
  (lab hardware), `confirmed` (devices verified working), and `common` (widely
  used devices). When a device fix or new support is verified working, take its
  registration line from the `detectors-windows-jsonl` or `detectors-linux-jsonl`
  artifact of a CI run (or from `--dump-detectors` of a local build) and add an
  object with `device`, `detector`, `kind`, the registration's ID fields,
  `controller` (directory under `Controllers/`), and `evidence`.
- **Required detector names (`sync/required-detectors.txt`)**:
  `scripts/sync/check-required-detectors.py` fails if any detector name the Nexus
  service depends on disappeared or was renamed, unless that name is explicitly
  listed in `sync/acknowledged-removals.txt`. CI also shallow-clones
  `hello-nexus/nexus-service` `main` at run time and builds the expected list
  against both the prior lock (the pull request base on pull requests, the
  pre-push commit on pushes, or `origin/headless` on manual runs) and the
  branch's lock so renamed detectors cannot silently drop out. Because the
  freshness check reads `nexus-service` `main`
  live, an unrelated `nexus-service` commit that adds or removes a detector name can
  turn this check red on an unrelated fork run; when that happens, regenerate
  `sync/required-detectors.txt` against `nexus-service` `main` and commit it. If an
  upstream sync renamed or removed a required detector, either restore compatibility
  in the fork or add the old name to `sync/acknowledged-removals.txt` in the sync
  pull request. An acknowledged removal means `nexus-service` must be updated for
  the new detector name in the same submodule bump. The check fails on a name in
  `sync/acknowledged-removals.txt` that acknowledges nothing (the detector is
  registered, or the name is no longer in `sync/required-detectors.txt`), so
  delete the entry in the commit that regenerates `sync/required-detectors.txt`
  without the old name.
- **Fork-delta review checklist (`scripts/sync/fork-delta.py`)**: on pull requests,
  CI compares the fork's patch against upstream before and after the merge and writes
  a Markdown checklist of every changed fork patch to the job summary. This step
  exits 0 on normal output (and non-zero if `fork-delta.py` itself fails to run); go
  through every listed file in the job summary before merging to confirm the merge
  did not silently drop or duplicate a fork patch.
- **Bundle file lists (`sync/bundle-windows-x64.txt`, `sync/bundle-linux-x64.txt`)**:
  after staging the bundle, both `windows` and `linux` jobs run
  `scripts/sync/check-bundle.py` to catch added or missing DLLs, PawnIO modules, or
  binaries. If the change is unintended, fix the build or staging step; if it is
  intended (for example, upstream replaced a DLL), update the committed list in the
  same pull request.
- **Test suite (`tests/run-tests.sh`)**: the `linux` job builds and runs the
  `tests/*.cpp` programs against the headless build objects after `make`. The
  `windows` job does not run `tests/run-tests.sh`. Fix any failing test before
  merging.
- **Sync script tests (`tests/sync/`)**: the `sync-gate` job runs
  `python3 -m unittest discover -s tests/sync` over the gate's own scripts (base
  commit resolution, artifact source, acknowledgements, dump validation). A
  change to `scripts/sync/` comes with a test there.

Local smoke test:

```bash
qmake OpenRGB.pro CONFIG+=release
make -j$(nproc) 2>&1 | tail -20
./tests/run-tests.sh .
./openrgb --server --noautoconnect &
sleep 2
nc -z 127.0.0.1 6742 && echo "ok" || echo "FAIL"
kill %1
```

## Cadence

Sync upstream **weekly**, or sooner when **30 upstream commits** are pending. Never
merge more than 30 upstream commits in one pull request; larger backlogs are merged
in slices at upstream commit boundaries so each slice stays small enough to review
and verify cleanly.
