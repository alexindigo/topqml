# Changelog

## [0.3.0] - 2026-12-26

### 2026-12-26

#### Fix

A saved Pause now freezes the first successful process list instead of
starting with no rows. When a process disappears during a read, the caller
receives an error instead of an exception. End Task gives the process the
full three seconds to exit before escalating.

- Handle errors after opening a process file and use a precise timer (`8a81990`).
- Populate the process list before applying a saved pause (`bcde20e`).

#### Build

The collectors require Qt 6.9 for string formatting. Both the build and
the installed CMake package now check that minimum before compiling.

- Require Qt 6.9 and update the QML API examples (`0f1f1eb`).

### 2026-12-25

#### Breaking

Rebuild C++ consumers against the new headers and update versioned CMake
lookups to `find_package(topqml 0.3.0 REQUIRED)`. Process snapshots now
carry Linux start ticks so the model can distinguish processes that reuse
a PID. The engine owns the collector worker: `CollectorWorker::instance()`
is gone, and `gatherOpenFiles` takes an identity and selection generation.
Use `ProcessModel` for selection and file requests.

- Tie selection, details, files and cached readings to process identity (`76cd84f`).

#### Fix

Disk rates now use elapsed time, so changing the polling interval no longer
scales the reported throughput. Pressure graphs retain samples between
ticks, and QML receives updates when history or availability changes on its
own. The process model exposes `gpuPct`, and NVIDIA readings use the NVML
record layout.

- Read NVIDIA process usage with the NVML ABI (`091b8b2`).
- Report disk throughput in bytes per second (`50d1609`).
- Keep pressure history and notify QML of monitor changes (`d7e80cc`).
- Fall back to 1000 ms for invalid polling intervals (`a6352d6`).

#### Feature

Use `captureSelectedTarget()` before showing a confirmation and pass the
captured identity to `endProcess()` or `reniceIdentity()`. End Task signals
the same process through a Linux pidfd even if selection changes. Read
`lastActionResult` to distinguish a sent signal from confirmed exit. Linux
still takes a PID for `setpriority`, so a PID can be reused between the
last identity check and the priority change.

- Add identity-aware process actions and report outcomes (`5c66fdc`).

## [0.2.0] — 2026-09-25

### Breaking

The single-interface selection concept leaves the library: `NetMonitor`
(and its `iface`/`selectIface`/`ifaces` API) is removed, and the
`net_iface` config key becomes vestigial — topqml no longer picks an
interface for you. The collector already tracked every interface; the
only change is what reaches QML. Only known consumer is vostop, which
migrates in lockstep.

- Expose all network interfaces via NetIfacesModel, drop selection (head commit of this release)

### Feature

`NetIfacesModel` (singleton `QAbstractListModel`) exposes one row per
interface the collector tracks — roles one-to-one with the collector's
`net_info`: `name`, `ipv4`, `ipv6`, `connected`, `linkSpeed`,
`downSpeed`, `upSpeed`, `downTotal`, `upTotal`, `downHistory`,
`upHistory` (per-interface history rings included, exactly as collected).
Rows are ordered busiest-first (total down+up bytes descending,
deterministic). The library holds no selection, no aggregate, and no
persistence — consumers decide what to display. `DiskMonitor` and all
other monitors are unchanged. Also fixes the CMake `VERSION` missed by
the 0.1.1 bump.

- Expose all network interfaces via NetIfacesModel, drop selection (head commit of this release)

## [0.1.1] — 2026-09-24

### Feature

topqml becomes the family's first C++-consumable library: the public
backend headers install to `include/topqml/`, the CMake export is
completed (`topqml::topqml` target, `topqmlConfig.cmake` +
version file), and Qt6::Core/Qml move to the public link interface so
`find_package(topqml)` consumers compile and link against the installed
package. `ProcFilterProxyModel` gains a static `matchesFilterRow`
wrapper over the btop matcher — the one collector symbol vostop's
`ProcGrouped` calls directly. No behavior changes; the QML surface is
identical. Rides along: the `TopConfig.h` comment now attributes the
defaults table to `Settings.h` (extraction addendum item B1).

- Ship C++ headers and CMake package config (head commit of this release)

## [0.1.0] — 2026-09-24

### Feature

Initial release: vostop's system-monitoring collector stack and QML
bindings extracted into a standalone, reusable Qt6/QML module (URI
`Top`), so any QML app can bind to CPU, memory, disk, network, GPU,
sensor, and process-table singletons with zero setup code. The collector
core is btop-derived and reads `/proc` + `/sys` on a worker thread; the
library is policy-free — a `TopConfig` singleton replaces vostop's
`Settings` coupling (same string-keyed API over the btop defaults table,
typed properties for the consumer-facing subset, no persistence), and a
`TopEngine` bootstrap starts the shared collector engine when the first
data singleton is touched. A minimal read-only example app (CPU %,
memory, process count, filterable process list) ships as the
verification vehicle and consumer reference.

- Import btop-derived collectors and QML bindings from vostop (`25148da`)
- Minimal example app (`1ab1365`)

### Docs

The README documents the module for consumers: bar-widget and
process-list QML examples, the singleton and property surface, build and
install instructions, and the example app. Alongside it, an offscreen
QML smoke test asserts the engine self-starts, the singletons populate,
and the filter proxy narrows — wired into CTest so it runs everywhere
the module builds.

- Readme and offscreen smoke test (`92f3e1a`)

### CI

GitHub Actions workflow on an Arch Linux container: dependency install,
Release build, qmllint over the QML files, and the CTest smoke test.
Every push to `master` and every pull request runs the full gate.

- Arch-container build, qmllint, ctest (`4763dcd`)
