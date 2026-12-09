# OplusRpmh — subsystem sleep-state telemetry for `vendor.oplus.hardware.rpmh.IRpmh`

ColorOS 17.0.1 (Android 17) RPMH HAL adapted for the Samsung Galaxy A52s
5G (`a52sxq`, SM7325).

The framework/dumpstate half is unchanged: clients talk to
`vendor.oplus.hardware.rpmh.IRpmh/default` version 1 (hash
`acf5f9a3960fb9a2f76f86947dff5ca9e0c86e05`, 3 RPCs). The donor daemon is
not a standalone rpmh service — on the Ace 6 it is registered by
`android.hardware.power.stats-impl.oplus` (clean-room semantics recovered
by reverse engineering; see
`patches/Decompilation/oplus-rpmh/oplus-rpmh_V1/RE_SUMMARY.md`).

> Status: source implemented, built, host-tested, and **live on the A52s**
> as of `v18` (2026-12-09): `vendor.rpmh-aidl-1` runs as
> `u:r:oplus_hal_rpmh:s0` with `0` AVCs (AIDL+HIDL); a live binder probe
> returns real `/sys/power/rpmh_stats/master_stats` values (APSS + 5
> subsystems, donor-raw hex). Details in
> `patches/Documentation/HALS-rdMap.md` (HAL-M11) and
> `analyzing/logcat-p2/md/logcat_v18_hal_m11_report.md`.

## Interface (V1, transaction codes 1–3)

| # | Method | Returns |
| --- | --- | --- |
| 1 | `getPowerStateSubsystemSleepState(String, out PowerStateSubsystemSleepState)` | `Result` |
| 2 | `getPowerStateSubsystemSleepStateList(out List<PowerStateSubsystemSleepState>)` | `Result` |
| 3 | `triggerDumpType(int32_t)` | `int32_t` |

`Result`: `OK=0`, `UN_SUPPORTED=-1`, `PERMISSION_DENIED=-2`,
`BAD_VALUE=-3`, `INVALID_OPERATION=-4`.

## A52s adaptation (donor-faithful semantics, A52s node)

- The donor parses OPlus-custom hex nodes (`oplus_rpmh_master_stats`) that
  do not exist on A52s. This implementation parses the real A52s node
  `/sys/power/rpmh_stats/master_stats` (block format) into the same fields:
  `name` = block header, `totalTransitions` = `Sleep Count`,
  `residencyInMsecSinceBoot` = `Sleep Accumulated Duration` (raw hex values,
  no unit conversion — mirroring the donor parser). `version`,
  `lastEntryTimestampMs` and `supportedOnlyInSuspend` stay `0/false`
  exactly as the donor parser leaves them.
- Subsystems present on A52s: `APSS`, `MPSS`, `WPSS`, `ADSP`,
  `ADSP_ISLAND`, `CDSP`. Unknown names return `UN_SUPPORTED`;
  `getPowerStateSubsystemSleepStateList` returns them alphabetically and
  always `OK` (donor behavior), with the donor's 5 s cache.
- Gates mirrored from the donor binary: getters require caller UID < 1001
  (else `PERMISSION_DENIED`); `vendor.oplus.rpmh.support` property
  (default `"true"`) gates both getters; `triggerDumpType` requires
  UID 1000 and both `sys.oplus.rpmh.trigger_dump` and
  `persist.version.confidential` == `"true"` (both unset on A52s, so dump
  triggering stays inert), with the donor's exception codes
  (-1 UID / -7 props off / -3 bad type) and write-failure semantics.

## Layout

- `aidl/` — the interface, parcelable and result-enum definitions (reused).
- `src/RpmhBackend.{h,cpp}` — AIDL-free backend: master_stats parser,
  5 s cache, trigger-dump writer.
- `src/RpmhService.cpp` — `BnRpmh` service, UID/property gates, main().
- `src/compat_include/` — NDK binder header shims (`android/*`).
- `include/log/log.h` — logging shim.
- `standalone/build.sh` — NDK 27 + build-tools 34 `aidl` build (API 30,
  LL-NDK only); emits binary + `.rc` + VINTF manifest (donor-exact, no
  `<version>` element) into `standalone/dist/` and runs host tests +
  `standalone/verify.sh` (incl. BpRpmh ABI parity vs the donor `V1-ndk.so`).
- `standalone/selinux/vendor_rpmh_sepolicy.cil.fragment` — SELinux fragment.
- `rust/` — upstream reference implementation, kept for reference only.
  Not used: its hand-rolled binder writes the parcelable before the
  `Result` (wrong wire order vs the donor), its Qcom parser does not
  match the donor or the A52s node format, and it carries MTK
  parsers/subsystems that must not ship on SM7325.

## Build

```bash
bash standalone/build.sh
```

Requires NDK 27 and build-tools 34 `aidl` (paths in `standalone/build.sh`,
overridable via `NDK`/`AIDL` env vars) and
`patches/Decompilation/oplus-rpmh/oplus-rpmh_V1/bin/vendor.oplus.hardware.rpmh-V1-ndk.so`
for the Bp parity check in `verify.sh`.
