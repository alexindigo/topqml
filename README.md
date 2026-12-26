# topqml

A Qt6/QML module (URI `Top`) providing system-monitoring collectors with QML
bindings: CPU, memory, disks, network, GPU, sensors, and the full process
table — for any QML app. The collector core is derived from
[btop](https://github.com/aristocratos/btop) and extracted from
[vostop](https://github.com/alexindigo/vostop) into a standalone,
policy-free library (no persistence, no theming — consumers own both).

One shared collector engine (QThread + poll timer) starts when the first
singleton is touched and feeds every widget in the process. No setup code:

```qml
import QtQuick
import Top

Text { text: "CPU " + CpuMonitor.usage + "%" }
```

## QML API

Singletons: `CpuMonitor`, `MemMonitor`, `DiskMonitor`, `NetIfacesModel`,
`GpuMonitor`, `SensorsMonitor`, `ProcessModel`, `TopConfig`.
Instantiable: `ProcFilterProxyModel`.

### Bar widget (CPU% + sparkline + MEM%)

```qml
import QtQuick
import Top

Rectangle {
    id: root
    implicitWidth: 220; implicitHeight: 28
    color: "#cc000000"; radius: 6

    Row {
        anchors.centerIn: parent
        spacing: 10

        Text {                            // "CPU 12%"
            text: "CPU " + CpuMonitor.usage + "%"
            color: CpuMonitor.usage > 85 ? "#ff6b6b" : "#e6e6e6"
            font.pixelSize: 12
        }

        Canvas {
            id: spark
            width: 60; height: 16
            anchors.verticalCenter: parent.verticalCenter
            property var pts: CpuMonitor.history
            onPtsChanged: requestPaint()
            onPaint: {
                const ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)
                if (pts.length < 2) return
                ctx.strokeStyle = "#4dd0a6"; ctx.lineWidth = 1
                ctx.beginPath()
                for (let i = 0; i < pts.length; i++) {
                    const x = i * width / (pts.length - 1)
                    const y = height - (pts[i] / 100) * height
                    i ? ctx.lineTo(x, y) : ctx.moveTo(x, y)
                }
                ctx.stroke()
            }
        }

        Text {                            // "MEM 41%"
            text: "MEM " + Math.round(100 * MemMonitor.used
                                      / Math.max(1, MemMonitor.total)) + "%"
            color: "#e6e6e6"
            font.pixelSize: 12
        }
    }
}
```

### Optional config + process list

```qml
import QtQuick
import Top

ListView {
    Component.onCompleted: TopConfig.pollIntervalMs = 2000
    model: ProcFilterProxyModel { sourceModel: ProcessModel; filter: "qs" }
    delegate: Text {
        required property string name
        required property double cpuPct
        text: name + "  " + cpuPct + "%"
    }
}
```

### Selected properties

- `CpuMonitor`: `usage` (int %), `perCore`, `coreHistories`, `history`,
  `freqText`, `load1/5/15`, `cpuName`, `handles`, `uptimeSec`, pressure set
- `MemMonitor`: `total`, `used`, `free`, `available`, `cached`, `swapTotal`,
  `swapUsed`, `hasSwap`, commit/kernel stats, `history`, `swapHistory`,
  pressure set
- `DiskMonitor`: `mounts` (QVariantList), io pressure set
- `NetIfacesModel`: one row per interface, ordered by total traffic.
  Roles: `name`, `ipv4`, `ipv6`, `connected`, `linkSpeed`, `downSpeed`,
  `upSpeed`, `downTotal`, `upTotal`, `downHistory`, `upHistory`.
- `ProcessModel`: table model — roles `pid`, `name`, `cmd`, `cpuPct`,
  `memBytes`, `user`, `threads`, `state`, `ppid`, `ioReadRate`,
  `ioWriteRate`, `ioKnown`, `category`, `gpuPct`, `identity`.
  Use `selectIdentity(identity)` to select a row. `openFilesValid` and
  `openFilesError` distinguish an empty file list from a failed request.
  Compatibility methods: `killProcess(pid, signal)`, `renice(pid, priority)`,
  `requestOpenFiles(pid)`.
- `ProcFilterProxyModel`: `filter` (writable string), `sortBy(column,
  descending)`
- `TopConfig`: typed properties for the consumer-facing subset
  (`pollIntervalMs`, `procIoReads`, `gpuFdinfoWalk`, `showBattery`,
  `showCpuWatts`, `netIface`, and the proc sorting/filter group); every
  other collector key is reachable from C++ via the static
  `TopConfig::getB/getS/getI` + `setB/setS/setI` API. Nothing is persisted
  — policy belongs to the consumer.

### Process actions

Capture `ProcessModel.captureSelectedTarget()` when opening a confirmation and
pass its `identity` and `name` to `endProcess(identity, capturedName)` when accepted.
The name is display-only. `endProcess` returns whether a new operation was
accepted, not whether the process exited. Each operation lives in the backend,
sends TERM, and escalates after 3000 ms through the same retained pidfd if still
alive. Duplicate pending requests return false without restarting that deadline.

`lastActionResult` is a notified map containing `operationId` (an opaque string),
`identity`, `pid`, `name`, `phase`, `ok` and `message`. Phases are `accepted`,
`signal-sent`, `exited` and `failed`; signal delivery is not proof of exit.
Results survive panel recreation. Stale identities and kernel permission or
unsupported-syscall failures are reported visibly, without PID-only signaling
or privilege elevation. Numeric `killProcess` and `renice` calls resolve the
current live model identity and use the same action service.

`reniceIdentity(identity, priority)` accepts -20 through 19. It checks identity
and liveness immediately before `setpriority`. Linux has no pidfd equivalent
for that syscall, so a residual PID-reuse race remains between validation and
the priority change; renice is not atomic with respect to process identity.

## Requirements

Linux (collectors read `/proc` and `/sys`), Qt 6.9 or newer (`Core`, `Qml`),
CMake 3.16 or newer and a C++20 compiler. The example uses Qt Quick and
Quick Controls. Tests need Qt Test, and the smoke test uses the QML runner.

## Build

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Install

```sh
cmake --install build --prefix /usr
```

The module installs to `<prefix>/<libdir>/qt6/qml/Top`. For a private
prefix, add `<prefix>/<libdir>/qt6/qml` to `QML_IMPORT_PATH` and
`<prefix>/<libdir>` to `LD_LIBRARY_PATH`.

## Example app

`examples/minimal` is a small read-only monitor (CPU %, per-core count,
Mem used/total, process count, filterable process list) built as its own
CMake project:

```sh
cmake -B examples/minimal/build -S examples/minimal
cmake --build examples/minimal/build
# against the build tree:
QML_IMPORT_PATH=$PWD/build examples/minimal/build/minimal
```

## Testing

```sh
ctest --test-dir build --output-on-failure
```

`test/smoke.qml` loads the module offscreen, lets the engine tick, and
asserts the singletons populate (`CpuMonitor.perCore` non-empty,
`MemMonitor.total > 0`, `ProcessModel.totalProcs > 0`) and that
`ProcFilterProxyModel.filter` narrows the table.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE); btop-derived collector portions
carry their Apache-2.0 attribution in [THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES).
