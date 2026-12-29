# G0345D Consumer IR (Raon / /dev/remote_ctrl_dev)

硬件：mainline 7.3.8 DTS `raon_remote_ctrl@50` 挂在 `&blsp2_i2c2`（BLSP2 QUP2，
`0x75b6000`，400kHz，删除 DMA 属性走 QUP FIFO/block 模式）；INIT `tlmm 126`，
EN `tlmm 50`，RESET `tlmm 11`；内核 `CONFIG_RAON_REMOTE_CTRL_SOC=y`
（`drivers/input/misc/raon_remote_ctrl.c`），字符设备 `/dev/remote_ctrl_dev`。

## 实现

- HAL：`android.hardware.ir@1.0-service.g0345d`，服务名 `ir-hal-1-0`，
  ABI `android.hardware.ir@1.0::IConsumerIr/default`，`user system group system`。
- `ConsumerIr.cpp` 采用 stock G0345D 的 `write()` 协议（不是 G0215D 的 ioctl
  微秒协议）：header 为 `0x00` + 24-bit 大端载波（就近取 30/33/36/38/40/56kHz）；
  pattern 每项换算成 16-bit 大端载波周期数并 clamp 到 1..65535；按 250 字节
  payload 分帧（`[seq][len+2][payload][checksum hi/lo]`，整帧末尾补零长度终止帧）；
  每帧 `write()` 后在 HAL 侧等待总时长 + 80ms，确保控制器播放完整个 burst。
- 内核 `raon_write()` 按 stock 驱动在每次 I2C 发送前给 INIT GPIO 一个低 10ms →
  高 10ms 的锁存脉冲；缺少该脉冲时芯片在上一帧 busy 状态下会 NACK
  （`ENXIO`）。`raon_i2c_send()` 保留最多 16 次 NACK 重试。
- `ueventd.qcom.rc`：`/dev/remote_ctrl_dev 0660 system system`；
  `sepolicy/file_contexts` 标记 `remote_ctrl_device` 与自定义 HAL 可执行文件
  `hal_ir_default_exec`；`hal_ir_default.te` 允许读写/ioctl；
  `device.mk` 安装 `android.hardware.consumerir.xml` 权限并打包 HAL 与 vintf fragment。

## 验证结果

```bash
adb shell lshal | grep -i consumerir      # android.hardware.ir@1.0::IConsumerIr/default
adb shell ls -lZ /dev/remote_ctrl_dev     # system system, u:object_r:remote_ctrl_device:s0
adb shell service call consumer_ir 1      # 返回 true（hasIrEmitter）
adb logcat -s ConsumerIrService.g0345d
# 实机通过框架 ConsumerIrService 发送 38000Hz/8 段 NEC 头 pattern：
# I/ConsumerIrService.g0345d: Sent IR pattern: requested 38000 Hz, using 38000 Hz, 8 intervals
```
