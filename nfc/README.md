# G0345D NFC (NXP PN548, NCI PN54x)

硬件（mainline 7.3.8 DTS `arch/arm64/boot/dts/qcom/msm8996-gree-g0345d.dts` 的 `nq@28`）：
BLSP2 QUP2 (`&blsp2_i2c2`, `0x75b6000`) `0x28`；IRQ `tlmm 9`，VEN `tlmm 12`，
FIRM `pm8994_gpios 7`，CLKREQ `pm8994_gpios 10`，eSE 电源 `pm8994_gpios 12`，
参考时钟 BBCLK2（`RPM_SMD_BB_CLK2_PIN`）。内核节点 `/dev/nq-nci`。

## 实现

- 内核：`CONFIG_NFC_NQ=y`，`drivers/nfc/nq-nci.c` 提供 `/dev/nq-nci`；
  `CONFIG_NFC=y`、`qcom,nq-nci` 节点与标准 `ven-gpios`/`irq-gpios`/`firm-gpios`/
  `clkreq-gpios`/`esepwr-gpios` GPIO 属性。
- HAL：复用 AOSP generic HIDL 1.0 wrapper（`android.hardware.nfc@1.0-service` /
  `android.hardware.nfc@1.0-impl`），`hw_get_module("nfc_nci")` 加载库存
  `nfc_nci.gree.default.so`（HMI id 为 `nfc_nci`，无需像 G0215D 那样改字节）。
- `vendor.prop`：`ro.hardware.nfc_nci=gree.default`（stock 遗留的
  `ro.nfc.port` / `persist.nfc.smartcard.config` 在 mainline 无消费者，未设置）。
- 设备 manifest `vintf/manifest.xml` 声明 `android.hardware.nfc@1.0::INfc/default`。
- `device.mk` 安装 `android.hardware.nfc.xml`、`.hce.xml`、`.hcef.xml` 权限，
  `/vendor/etc/libnfc-gree.conf`（stock HAL 硬编码路径）；`/system/vendor` 指向
  `/vendor`，固件 `/vendor/firmware/libpn548ad_fw.so` 对 stock blob 可见。
- `init.qcom.rc` 创建 `/data/nfc`（`0770 nfc nfc encryption=Require`）与
  `/data/nfc/param`（`0770 nfc nfc`）；`ueventd.qcom.rc` 设置
  `/dev/nq-nci 0660 nfc nfc`；`sepolicy` 将 `/dev/nq-nci` 标为 `nfc_device`、
  `/data/nfc(/.*)?` 标为 `nfc_data_file`，并补充 `hal_nfc_default` 读取固件/配置及
  `/data/nfc` 规则。
- vendor 仓库 `Android.bp` 用 `cc_prebuilt_library_shared` 安装 stock
  `nfc_nci.gree.default.so`（module `nfc_nci.gree.default`，输出
  `/vendor/lib64/hw/nfc_nci.gree.default.so`）；`g0345d-vendor.mk` 另复制固件
  `/vendor/firmware/libpn548ad_fw.so`。stock HAL 依赖 AOSP 已提供的
  `libhardware_legacy.so` 等库。

## 实机验证结果

- `/dev/nq-nci` 由 `hal_nfc_default` 打开（`/proc/<pid>/fd/6 -> /dev/nq-nci`），
  `com.android.nfc` 以常驻进程运行，`dumpsys nfc` 首行 `mState=on`，
  `NfcService: NCI_Version: 16`，`NfcService: Enabling NFC` / `onPostExecute / result - true`，
  RF polling 已启动（A/B/F 路由注册成功）。
- `/data/nfc` 与 `/data/nfc/param` 均为 `nfc:nfc 0770`、label
  `u:object_r:nfc_data_file:s0`，init 不再报 `/data/nfc` 加密动作警告。
- 注意：若旧 userdata 是在本设备尚无 `android.hardware.nfc.any` feature 时
  首次扫描的，`/data/system/package_cache` 会缓存 `com.android.nfc` 的非
  `PERSISTENT` 解析结果（PackageCacher 不因 vendor feature 变化失效），导致
  NFC 服务不启动。删除 `/data/system/package_cache/*` 后重启 framework 即可，
  新刷机/factory reset 不受影响。

```bash
adb shell lshal | grep -i nfc              # android.hardware.nfc@1.0::INfc/default
adb shell getprop ro.hardware.nfc_nci      # gree.default
adb shell dumpsys nfc | head -1            # mState=on
adb shell ls -ldZ /data/nfc                # nfc nfc, u:object_r:nfc_data_file:s0
adb shell dmesg | grep -i -E 'nq-nci|nfc'
adb logcat -d -s NfcService android.hardware.nfc@1.0-service
```
