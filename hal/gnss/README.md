# GNSS HAL (G0345D mainline)

AIDL `android.hardware.gnss.IGnss/default` backed by the MSM8996 LTE modem's
QMI LOC service (QRTR service 16, version 2).

## Diagnosis (2026-12-29)

The HAL process, binder registration, framework start/stop and QRTR lookup were
healthy, but the modem never produced satellite info, NMEA or a fix.  A direct
QMI client against `/dev/qrtr` showed why:

- `GET_ENGINE_LOCK` (`0x3B`) returned `QmiLocLockType = 4` (ALL).
- `START` (`0x22`) returned position reports with
  `QmiLocSessionStatus = 7` (`ENGINE_LOCKED`) and no position/SV/NMEA payloads.
- `SET_ENGINE_LOCK` (`0x3A`, TLV `0x01 = 1` NONE) unlocked the engine: NMEA,
  SV info (16 GPS SVs seen indoors), engine/fix-session indications and
  position reports started flowing.

Additional HAL protocol bugs found against the proven gts3 mainline QMI LOC
implementation and libqmi definitions:

- `START` lacked TLV `0x12` (`intermediate report = 1`), and the HAL never sent
  `SET_OPERATION_MODE` (`0x4A`, standalone = 4).
- Event mask only enabled POS/SV/NMEA/ENGINE; missing time request (`0x28`),
  position request (`0x2A`) and fix session state (`0x2C`) handling.
- `injectTime` ignored `timeReferenceMs`; `injectLocation` lacked confidence
  `0x13` and UTC timestamp `0x1B`.
- Position indication TLVs used wrong numbers (altitude `0x1A`, bearing `0x20`,
  speed accuracy `0x19`, vertical accuracy `0x1C`, bearing accuracy `0x21`,
  UTC `0x25`, used-SV list `0x2C`, altitude-assumed `0x2D`).
- SV info did not use the position report's used-SV list; NMEA handling did not
  split sentences/trim `\r`; QRTR control/response messages were ignored and
  modem restarts were not handled.
- SELinux: the binary had no `hal_gnss_default_exec` label/domain transition
  and no `qipcrtr_socket` allow rule.

## Changes

- On every QRTR service connection: send `SET_ENGINE_LOCK NONE`, register
  events (`0x1D7`), set standalone operation mode, and restart the framework
  session if it was active.  Re-setup on `DEL_SERVER` + `NEW_SERVER`.
- Correct `START`/`STOP`, time/position injection, position and SV parsing,
  per-line NMEA callback, QMI response logging and engine-state callbacks.
- Report `CAPABILITY_ON_DEMAND_TIME` and expose `IGnssConfiguration`.
- sepolicy: `file_contexts` labels the GNSS HAL binary `hal_gnss_default_exec`;
  `hal_gnss_default.te` allows `self:qipcrtr_socket create_socket_perms_no_ioctl`.

## Files

- `gnss_service.cpp` — HAL implementation
- `android.hardware.gnss-service.g0345d.rc` — init service
- `../../sepolicy/hal_gnss_default.te`, `../../sepolicy/file_contexts`
