# OplusTouch — Samsung `sec/tsp` backend for `vendor.oplus.hardware.touch.IOplusTouch`

ColorOS 17.0.1 (Android 17) touch-node HAL adapted for the Samsung Galaxy A52s
5G (`a52sxq`, SM7325, STM `fts5cu56a` panel).

The framework half is unchanged: system_server talks to
`vendor.oplus.hardware.touch.IOplusTouch/default` version 2 (hash
`ef41c5fab372bb5ad6a417f606845c87cf0e9b17`, 9 RPCs). The vendor half is a new
implementation that drives the Samsung touch controller through
`/sys/class/sec/tsp/cmd` instead of the donor's `/proc/touchpanel/*`.

> Status: **live on the A52s** (`v14`/`v15`, re-verified `v19`/`v20`/`v21` on
> 2026-12-10): `vendor.touch-aidl-1` runs as `u:r:oplus_hal_touch:s0` with
> `0` AVCs (total `avc: denied` = 0 across early dmesg, logcat and late dmesg
> in every capture), emits `set_fod_rect,421,2018,659,2256` at `t=6.83s`, and
> the framework's `aot_enable` write round-trips `OK`.
>
> **Double-tap-to-wake (`v19`–`v21`, history):** ColorOS never closes the
> touch input device on screen off, so the STM controller never entered
> low-power mode and the gesture was never reported. The backend polls the
> display state every 250 ms and writes `0`/`1` to
> `/sys/class/sec/tsp/input/enabled`, which makes the controller enter/leave
> AOT low-power mode. Reopening is debounced (4 consecutive on-polls ≈ 1 s)
> so an AOD tap brightening cannot reopen the device between the two taps of
> a double-tap. Physically verified in `v19`/`v20`: `ENTER(20)` → user double
> tap → `SINGLE TAP: 8` / `gesture_event: AOT` → screen wakes
> (`mLastWakeReason=6`); 7 AOD wakes in one boot in `v20`.
>
> **`v55` — AOD DT2W fix; the `screen_state` mapping in `v20`/`v21` was
> inverted:** `debug.tracing.screen_state` carries the `Display.STATE_*`
> int — `1`=OFF, `2`=ON, `3`=DOZE, `4`=DOZE_SUSPEND. `v20`/`v21` assumed
> `1`=ON / `2`=DOZE, so the `v21` dpms-only monitor reopened the device
> during steady AOD (DOZE/DOZE_SUSPEND with the panel lit, `dpms=On`) and
> DT2W was dead while AOD showed (works only with the screen totally off).
> The `v21` "post-wake deadlock" was the same misreading: after a gesture
> wake the prop reads `2`, which already *is* interactive ON — no promoting
> touch is required. The monitor now gates on `screen_state == "2"`
> (falling back to `dpms` only when the prop is empty/garbled, and
> requiring `dpms != Off` for ON), entering low-power for every
> non-interactive state and reopening after 4 consecutive ON polls.
> Measured live on `v54` before the fix: interactive = `2`, AOD-showing =
> `3`/`4` with `dpms=On` while `input/enabled` wrongly returned to `1`.
> User report also clears the old "must be slow" field note: fast
> double-taps work with the screen totally off.
>
> **Known limitations (documented, not scheduled):** fingerprint enrollment
> does not complete against the Samsung HIDL 3.0 HAL (no lock-screen FOD icon;
> the `sensor_type=optical` prop only changes the framework's reported sensor
> type).

## What it does

- Registers the V2 AIDL service as a VINTF-stable vendor daemon.
- Maps the two ColorOS nodes that have a real Samsung equivalent.
- Emits the mandatory FOD rectangle on startup and before every FOD request.
- Reports every other ColorOS node as unsupported, matching the donor's
  "missing node path" behaviour. No gesture data or coordinates are invented.

## Node mapping

| OPlus flag | Donor name | A52s action |
| --- | --- | --- |
| `1` | `double_tap_enable` | `aot_enable,<0\|1>` |
| `21` | `double_tap_enable_indep` | accepted silent no-op (no command; node 1 carries the state) |
| `34` | `fp_enable` | `set_fod_rect,...` + `fod_enable,<0\|1>` |
| all others | — | unsupported: `isTouchNodeSupport = -1`, read `""`, write `-1` |

Notes:

- Only `deviceId 0` is backed. `deviceId != 0` (ColorOS hard-codes a second
  touch device) is accepted as a successful no-op since `v50`.
- `0x27` (39) is `pencil_opp` in the donor table, not a gesture-support flag.
- Node 21 (`double_tap_enable_indep`) has no A52s register of its own: the
  framework writes it (an opaque hex gesture bitmask) alongside node 1 on
  every screen-off registration, and node 1 (`aot_enable`) already carries
  the real double-tap state. Since `v56` the write is accepted as a silent
  no-op (like `deviceId != 0`) instead of returning `-1`, which removes both
  our `node 21 is not backed` warning and the framework's
  `touchWriteNodeFile failed` error. `isTouchNodeSupport(0, 21)` still
  reports `-1` and reads still return `""` rather than fabricated state.
  Node 167 (`gesture_support`) likewise has no A52s command and stays
  unsupported.
- Fingerprint-related flags 160/189/198/199/679 re-pin the FOD rectangle but
  still report `-1`.

## FOD invariant

The A52s panel only works with exactly this rectangle:

```
set_fod_rect,421,2018,659,2256
```

It is written once at daemon startup (with a short retry if the controller is
not ready yet) and again before every fingerprint-related write. Changing any
coordinate breaks touch input; omitting it makes cold-boot touch take about
three minutes to activate.

## Command protocol

`/sys/class/sec/tsp/cmd` is write-only. A command is accepted as
comma-separated decimal parameters (max 256 bytes). The driver may queue a
command, so the backend:

1. writes the command;
2. polls `cmd_status` until it leaves `WAITING`/`RUNNING` (2 s timeout);
3. reads `cmd_result` last, which also resets the driver to `WAITING`.

`cmd_status` values: `WAITING`, `RUNNING`, `OK`, `FAIL`, `EXPAND`,
`NOT_APPLICABLE`. Only `OK` is treated as success. `NOT_APPLICABLE` is
reported as a failure, not fabricated support.

Live permissions on `R5CR9221AAW`:

```
--w--w---- system radio u:object_r:sysfs_sec:s0  /sys/class/sec/tsp/cmd
-r--r--r-- root   root  u:object_r:sysfs_sec:s0  .../cmd_status
-r--r--r-- root   root  u:object_r:sysfs_sec:s0  .../cmd_result
```

The daemon therefore runs as `user system`, `group system radio`.

## Build

Requires Android NDK 27 and SDK build-tools 34 `aidl`:

```sh
./standalone/build.sh
```

The script:

- resolves NDK 27, `aidl` 34, and an LL-NDK `libbinder_ndk.so` from the ROM
  tree (`$ROM_TREE`, read-only);
- regenerates VINTF-stable AIDL with `--version=2 --hash=ef41c5...`;
- compiles with `-std=c++20 -fno-exceptions -fno-rtti -Wall -Wextra -Werror`;
- links a static libc++ against `libbinder_ndk.so`, `liblog`, `libdl`;
- runs the host tests with a mocked sysfs;
- writes the daemon, init RC, and VINTF manifest under `standalone/dist/`.

Outputs:

```
standalone/dist/vendor/bin/hw/vendor.oplus.hardware.touch-V2-service
standalone/dist/vendor/etc/init/vendor.oplus.hardware.touch-V2-service.rc
standalone/dist/vendor/etc/vintf/manifest/manifest_oplus_touch_aidl.xml
```

`./standalone/verify.sh` checks the ELF, LL-NDK-only dependencies, the VINTF
stability import, the interface descriptor/hash/instance, the exact Samsung
commands, forbidden legacy strings, and `BpOplusTouch` ABI parity against the
donor `V2-ndk.so`.

## Host tests

`standalone/tests/backend_test.cpp` replaces every sysfs access with an
in-memory mock. It verifies:

- the support matrix (`1`/`-1`, device 0 only);
- empty reads for every node;
- strict `aot_enable` and `fod_enable` argument validation;
- byte-exact `set_fod_rect,421,2018,659,2256` on startup and before FOD;
- `FAIL`, `NOT_APPLICABLE`, and timeout handling;
- no writes for unsupported nodes.

No test writes to the real device.

## SELinux

`standalone/selinux/vendor_touch_sepolicy.cil.fragment` contains the reference
CIL for the A52s `30.0` policy:

- domain `oplus_hal_touch`, executable `oplus_hal_touch_exec`, service type
  `oplus_hal_touch_service`;
- `system_server_30_0` as the client;
- `sysfs` traversal, `sysfs_ss_writable` directory search, and
  `sysfs_sec` file read/write for the command node;
- two `dontaudit` rules for probes that must stay denied:
  `(dontaudit stats oplus_hal_touch_service (service_manager (find)))` — the OPlus
  stats puller reads a refresh-rate atom for which the A52s panel has no readable
  node, and the donor policy also omits `stats` from the client set — and
  `(dontaudit shell oplus_hal_touch_exec (file (read)))` for adb integrity probes.
  Neither grants access; they only stop the audit noise.

Staging into `target/vendor/etc/selinux/` is intentionally not automated; do it
only with explicit approval for a vendor image integration.

## Repository layout

```
aidl/vendor/oplus/hardware/touch/   V2 interface, callback, info, status enum
src/TouchNodeBackend.{h,cpp}        Samsung command backend and validation
src/OplusTouchService.cpp           V2 service, callback registry, startup FOD
src/TouchClient.cpp                 optional on-device probe client
src/compat_include/android/         NDK 27 declarations (binder stability etc.)
standalone/build.sh                 reproducible NDK 27 + AIDL 34 build
standalone/verify.sh                offline artifact and ABI verification
standalone/tests/backend_test.cpp   host tests with mock sysfs
standalone/selinux/                 reference CIL fragment
```

---

## Target device & community

Ported for **ColorOS 17.0.1 (Android 17) on the Samsung Galaxy A52s 5G
(`a52sxq`, SM7325)** — clean-room implementation bound to the real A52s
sysfs/hardware nodes; no donor-only nodes and no fabricated values.

**Telegram**
- Main channel: [@CoreXports](https://t.me/CoreXports)
- Discussion group: [@CoreXHubb](https://t.me/CoreXHubb)
