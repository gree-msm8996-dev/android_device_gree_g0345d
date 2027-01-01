#
# Copyright (C) 2026 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

# Base non-A/B phone configuration.
$(call inherit-product, $(SRC_TARGET_DIR)/product/non_ab_device.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/developer_gsi_keys.mk)
$(call inherit-product, frameworks/native/build/phone-xhdpi-6144-dalvik-heap.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/emulated_storage.mk)

# Soong namespaces for official mainline USB Gadget HAL APEX and Pixel
# thermal / libperfmgr power HAL.
PRODUCT_SOONG_NAMESPACES += \
    hardware/mainline \
    hardware/google/interfaces \
    hardware/google/pixel \
    hardware/google/pixel/power-libperfmgr \
    hardware/google/pixel/thermal \
    hardware/google/pixel/pixelstats \
    hardware/lineage/interfaces/power-libperfmgr

# TimeKeep: userspace persistence for the read-only PM8994 RTC
# (hardware/sony/timekeep; restore runs in init, receiver stores on TIME_SET/SHUTDOWN).
PRODUCT_PACKAGES += \
    TimeKeep

# Bluetooth profiles: AOSP disables A2DP/AVRCP/HFP by default; enable AG/target
# so paired headsets can play media and use HFP SCO for calls.
PRODUCT_PRODUCT_PROPERTIES += \
    bluetooth.profile.a2dp.source.enabled=true \
    bluetooth.profile.avrcp.target.enabled=true \
    bluetooth.profile.avrcp.controller.enabled=true \
    bluetooth.profile.hfp.ag.enabled=true

# Vendor package.
$(call inherit-product, vendor/gree/g0345d/g0345d-vendor.mk)

# G0345D-specific framework resources (default gesture navigation, low backlight minimum)
DEVICE_PACKAGE_OVERLAYS += \
    $(LOCAL_PATH)/overlay-lineage

# Permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml \
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml

# NFC (NXP PN548 on BLSP2 QUP2) and Consumer IR (Raon I2C controller).
PRODUCT_PACKAGES += \
    android.hardware.ir@1.0-service.g0345d \
    android.hardware.nfc@1.0-service \
    android.hardware.nfc@1.0-impl

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.consumerir.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.consumerir.xml \
    frameworks/native/data/etc/android.hardware.nfc.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.xml \
    frameworks/native/data/etc/android.hardware.nfc.hce.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.hce.xml \
    frameworks/native/data/etc/android.hardware.nfc.hcef.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.hcef.xml \
    $(LOCAL_PATH)/nfc/libnfc-gree.conf:$(TARGET_COPY_OUT_VENDOR)/etc/libnfc-gree.conf

# Wi-Fi: wpa_supplicant and hostapd on nl80211 (ath10k QCA6174).
PRODUCT_PACKAGES += \
    wpa_supplicant \
    hostapd \
    libwpa_client

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/wifi/wpa_supplicant.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant.conf \
    $(LOCAL_PATH)/wifi/android.hardware.wifi.supplicant-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.wifi.supplicant-service.rc

# Bluetooth: QCA6174 on hci_uart, device-local AIDL HAL over the HCI user
# channel (uses rfkill(0), required by mainline HCI user channel binding).
PRODUCT_PACKAGES += \
    android.hardware.bluetooth-service.g0345d

# Mainline graphics stack: Mesa freedreno (GLES 3.1 on Adreno 530) + minigbm
# MSM gralloc + drm_hwcomposer on /dev/dri/card0, plus Turnip A5xx Vulkan 1.1
# HAL (system UI remains on skiaglthreaded).
PRODUCT_PACKAGES += \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.graphics.allocator-service.minigbm_msm \
    mapper.minigbm \
    gralloc.minigbm_msm \
    libEGL_mesa \
    libGLESv1_CM_mesa \
    libGLESv2_mesa \
    libgallium_dri \
    libglapi \
    vulkan.freedreno \
    android.hardware.health-service.example \
    android.hardware.security.keymint-service.nonsecure \
    com.android.hardware.audio \
    android.hardware.thermal-service.pixel \
    android.hardware.power-service.lineage-libperfmgr \
    com.android.hardware.gatekeeper.nonsecure \
    com.android.hardware.memtrack \
    com.android.hardware.usb.gadget.mainline \
    g0345d-tinymix

# Advertise hardware Vulkan 1.1 (level 0) without switching UI off skiaglthreaded.
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.vulkan.level-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.level-0.xml \
    frameworks/native/data/etc/android.hardware.vulkan.version-1_1.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.version-1_1.xml

# Pixel thermal HAL and libperfmgr power HAL configuration.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/thermal/thermal_info_config.json:$(TARGET_COPY_OUT_VENDOR)/etc/thermal_info_config.json \
    $(LOCAL_PATH)/power/powerhint.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json \
    $(LOCAL_PATH)/scripts/thermal-init.sh:$(TARGET_COPY_OUT_VENDOR)/bin/thermal-init.sh

PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.vulkan=freedreno

# AIDL audio HAL with G0345D mainline policy: Speaker (MM1/TFA9890),
# Earpiece (MM3/WCD9335 EAR), Built-In Mic (AMIC5 primary, AMIC6 speaker mic).
# Device addresses pin each policy port to its ALSA PCM device.
PRODUCT_COPY_FILES += \
    hardware/interfaces/audio/aidl/default/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml \
    $(LOCAL_PATH)/rootdir/etc/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    $(LOCAL_PATH)/rootdir/etc/primary_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml \
    $(LOCAL_PATH)/rootdir/etc/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration_7_0.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_with_le_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_with_le_audio_policy_configuration_7_0.xml \
    $(LOCAL_PATH)/rootdir/etc/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml \
    frameworks/av/services/audiopolicy/config/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/usb_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/usb_audio_policy_configuration.xml \
    $(LOCAL_PATH)/rootdir/etc/permissions/privapp-permissions-g0345d.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/privapp-permissions-g0345d.xml

# Init scripts and fstab
# AIDL USB HAL (reports TUSB320 Type-C port so Settings can expose MTP/PTP/
# file transfer controls) and Dialer RRO enabling call recording.
PRODUCT_PACKAGES += \
    android.hardware.usb-service.example \
    g0345d-dialer-overlay

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/etc/fstab.qcom:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.qcom \
    $(LOCAL_PATH)/rootdir/etc/fstab.qcom:$(TARGET_COPY_OUT_RAMDISK)/fstab.qcom \
    $(LOCAL_PATH)/rootdir/etc/init.qcom.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.qcom.rc \
    $(LOCAL_PATH)/rootdir/etc/init.mainline.usb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.mainline.usb.rc \
    $(LOCAL_PATH)/rootdir/etc/ueventd.qcom.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc \
    $(LOCAL_PATH)/rootdir/bin/g0345d-audio-init.sh:$(TARGET_COPY_OUT_VENDOR)/bin/g0345d-audio-init.sh \
    $(LOCAL_PATH)/rootdir/bin/g0345d-audio-mic-route.sh:$(TARGET_COPY_OUT_VENDOR)/bin/g0345d-audio-mic-route.sh \
    $(LOCAL_PATH)/rootdir/bin/g0345d-usb-audio-route.sh:$(TARGET_COPY_OUT_VENDOR)/bin/g0345d-usb-audio-route.sh

# QCA6174 Wi-Fi / Bluetooth firmware (ath10k + hci_qca).
# board.bin is G0345D's stock bdwlan30_ch0.bin; do not ship board-2.bin so
# ath10k falls back to this device-specific board data instead of a generic one.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin \
    $(LOCAL_PATH)/prebuilt/firmware/ath10k/QCA6174/hw3.0/board.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath10k/QCA6174/hw3.0/board.bin \
    $(LOCAL_PATH)/prebuilt/firmware/qca/rampatch_00440302.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/rampatch_00440302.bin \
    $(LOCAL_PATH)/prebuilt/firmware/qca/nvm_00440302.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/nvm_00440302.bin

# Built-in ath10k/hci_qca probe before /vendor is mounted.  Bundle the same
# files in the boot ramdisk under /vendor/firmware (the first fw_path entry)
# so firmware requests at ~2.5 s succeed; otherwise ath10k probe fails with
# -ENOENT and never retries.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/ath10k/QCA6174/hw3.0/firmware-6.bin \
    $(LOCAL_PATH)/prebuilt/firmware/ath10k/QCA6174/hw3.0/board.bin:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/ath10k/QCA6174/hw3.0/board.bin \
    $(LOCAL_PATH)/prebuilt/firmware/qca/rampatch_00440302.bin:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qca/rampatch_00440302.bin \
    $(LOCAL_PATH)/prebuilt/firmware/qca/nvm_00440302.bin:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qca/nvm_00440302.bin

# ROHM BU63165 VCM/OIS firmware used by the IMX362 AF/OIS driver.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/bu63165.prog:$(TARGET_COPY_OUT_VENDOR)/firmware/bu63165.prog \
    $(LOCAL_PATH)/prebuilt/firmware/bu63165.coeff:$(TARGET_COPY_OUT_VENDOR)/firmware/bu63165.coeff

# Adreno 530 GPU firmware extracted from stock G0345D system.img.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/a530_pm4.fw:$(TARGET_COPY_OUT_VENDOR)/firmware/a530_pm4.fw \
    $(LOCAL_PATH)/prebuilt/firmware/a530_pfp.fw:$(TARGET_COPY_OUT_VENDOR)/firmware/a530_pfp.fw \
    $(LOCAL_PATH)/prebuilt/firmware/a530v3_gpmu.fw2:$(TARGET_COPY_OUT_VENDOR)/firmware/a530v3_gpmu.fw2 \
    $(LOCAL_PATH)/prebuilt/firmware/a530v3_seq.fw2:$(TARGET_COPY_OUT_VENDOR)/firmware/a530v3_seq.fw2 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/a530_zap.mdt:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/a530_zap.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/a530_zap.b00:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/a530_zap.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/a530_zap.b01:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/a530_zap.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/a530_zap.b02:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/a530_zap.b02

# SLPI remoteproc firmware and sensor registry extracted from stock G0345D
# (also bundled in the boot ramdisk so SLPI can load before /vendor mounts).
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.mdt:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b00:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b01:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b02:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b02 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b03:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b03 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b04:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b04 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b05:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b05 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b06:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b06 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b07:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b07 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b08:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b08 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b09:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b09 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b10:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b10 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b11:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b11 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b12:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b12 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b13:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b13 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b14:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/slpi.b14 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/sensors/sns.reg:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sensors/sns.reg \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/sensors/sns.reg-gree,g0345d:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sensors/sns.reg-gree,g0345d

# qcom_sns_reg probes while SLPI starts, before /vendor is mounted, and does
# not retry after -ENOENT.  Bundle the sensor registry in the boot ramdisk too
# so qcom_smgr creates its IIO devices and the sensors HAL can find them.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/sensors/sns.reg:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/sensors/sns.reg \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/sensors/sns.reg-gree,g0345d:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/sensors/sns.reg-gree,g0345d

# Bundle SLPI and ADSP firmware in the boot ramdisk so both remoteprocs
# can load before /vendor is mounted.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.mdt:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b00:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b01:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b02:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b02 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b03:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b03 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b04:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b04 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b05:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b05 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b06:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b06 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b07:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b07 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b08:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b08 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b09:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b09 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b10:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b10 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b11:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b11 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b12:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b12 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b13:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b13 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/slpi.b14:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/slpi.b14 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.mdt:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b00:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b01:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b02:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b02 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b03:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b03 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b04:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b04 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b05:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b05 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b06:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b06 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b08:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b08 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b09:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/adsp.b09

# ADSP remoteproc firmware extracted from stock G0345D.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.mdt:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b00:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b01:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b02:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b02 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b03:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b03 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b04:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b04 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b05:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b05 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b06:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b06 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b08:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b08 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/adsp.b09:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/adsp.b09

# Mainline seccomp policy additions: sys.use_memfd=true requires memfd_create
# (and ftruncate/fallocate) for media.extractor and media swcodec.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/seccomp/mediaextractor.policy:$(TARGET_COPY_OUT_VENDOR)/etc/seccomp_policy/mediaextractor.policy \
    $(LOCAL_PATH)/seccomp/mediaswcodec.policy:$(TARGET_COPY_OUT_VENDOR)/etc/seccomp_policy/mediaswcodec.policy

# Security: software KeyMint (no trusted OS used yet).
# KeyMint requires a valid vendor security patch level or keystore2 aborts.
VENDOR_SECURITY_PATCH := 2026-12-01

# Kernel 7.3 is newer than the kernel releases listed in Android 15 FCM.
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# Screen density
PRODUCT_VENDOR_PROPERTIES += \
    ro.sf.lcd_density=400 \
    ro.hw_timeout_multiplier=4 \
    ro.vendor.boot_security_patch=2026-12-01 \
    wifi.interface=wlan0 \
    bluetooth.core.le.vendor_capabilities.enabled=false

# Lights HAL (AIDL ILights v2) and sensors multihal + IIO sub-HAL for the
# SLPI PA22A ambient light sensor: exposes android.sensor.light and lets
# Android drive /sys/class/backlight/g0345d-dcs for automatic brightness.
PRODUCT_PACKAGES += \
    android.hardware.lights-service.g0345d \
    android.hardware.sensors-service.multihal \
    android.hardware.sensors@2.1-g0345d-iio-subhal

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/hal/sensors/hals.conf:$(TARGET_COPY_OUT_VENDOR)/etc/sensors/hals.conf

# Static RRO enabling framework auto-brightness and the LCD lux curve.
PRODUCT_PACKAGES += \
    g0345d-autobrightness-overlay \
    g0345d-gesture-nav-overlay
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.compass.xml

# Legacy HIDL runtime required by camera provider 2.4. Keep installed
# explicitly because PRODUCT_SHIPPING_API_LEVEL is not set to <=34.
PRODUCT_PACKAGES += \
    hwservicemanager \
    android.hidl.allocator@1.0-service \
    android.hidl.memory@1.0-impl \
    android.hidl.memory@1.0-impl.vendor

# Camera: libcamera Android HAL (simple pipeline + software ISP) under the
# legacy HIDL camera provider 2.4 (passthrough hw_get_module("camera")).
PRODUCT_PACKAGES += \
    android.hardware.camera.provider@2.4-service_64 \
    android.hardware.camera.provider@2.4-impl \
    camera.libcamera_hal \
    libcamera \
    libcamera-base \
    ipa_soft_simple \
    libcamera_camera_hal_yaml \
    libcamera_ipa_soft_simple_yaml

PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.camera=libcamera_hal

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.camera.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.xml \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash.xml

# Start the camera provider on boot (its AOSP rc only declares the service).
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/etc/init.camera.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.camera.rc

# Venus V4L2 hardware video codec (Codec2 AIDL HAL), OMX InputSurface shim, and firmware
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service.venus \
    android.hardware.media.omx@1.0-service.g0345d \
    libstagefright_bufferqueue_helper \
    android.hidl.token@1.0-utils \
    android.hidl.token@1.0

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/hal/c2venus/media_codecs.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs.xml \
    $(LOCAL_PATH)/hal/c2venus/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.mdt:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/venus.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b00:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/venus.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b01:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/venus.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b02:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/venus.b02 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b03:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/venus.b03 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b04:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/msm8996/gree/g0345d/venus.b04 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.mdt:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/venus.mdt \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b00:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/venus.b00 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b01:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/venus.b01 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b02:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/venus.b02 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b03:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/venus.b03 \
    $(LOCAL_PATH)/prebuilt/firmware/qcom/msm8996/gree/g0345d/venus.b04:$(TARGET_COPY_OUT_RAMDISK)/vendor/firmware/qcom/msm8996/gree/g0345d/venus.b04

# Mainline Modem bring-up (read-only rmtfs -r -P, qrtr, modem_ctl) and Radio AIDL v3 HAL
PRODUCT_PACKAGES += \
    android.hardware.radio-service.g0345d \
    modem_ctl \
    g0345d-rmtfs \
    g0345d-qrtr-lookup \
    g0345d-qrtr-cfg

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/hal/radio/rild.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/rild.rc \
    $(LOCAL_PATH)/hal/radio/android.hardware.telephony.gsm.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.gsm.xml

# Read-only /vendor mountpoints required by fstab.qcom.
PRODUCT_PACKAGES += \
    g0345d_vendor_firmware_mnt_mountpoint \
    g0345d_vendor_bt_firmware_mountpoint \
    g0345d_vendor_dsp_mountpoint

# Symlink modem ELF segments from the read-only /vendor/firmware_mnt/image mount.
PRODUCT_PACKAGES += \
    g0345d_firmware_mba.mbn_symlink \
    g0345d_firmware_modem.mdt_symlink \
    g0345d_firmware_modem.b00_symlink \
    g0345d_firmware_modem.b01_symlink \
    g0345d_firmware_modem.b02_symlink \
    g0345d_firmware_modem.b03_symlink \
    g0345d_firmware_modem.b04_symlink \
    g0345d_firmware_modem.b05_symlink \
    g0345d_firmware_modem.b06_symlink \
    g0345d_firmware_modem.b07_symlink \
    g0345d_firmware_modem.b08_symlink \
    g0345d_firmware_modem.b09_symlink \
    g0345d_firmware_modem.b10_symlink \
    g0345d_firmware_modem.b11_symlink \
    g0345d_firmware_modem.b12_symlink \
    g0345d_firmware_modem.b13_symlink \
    g0345d_firmware_modem.b15_symlink \
    g0345d_firmware_modem.b16_symlink \
    g0345d_firmware_modem.b17_symlink \
    g0345d_firmware_modem.b18_symlink \
    g0345d_firmware_modem.b19_symlink \
    g0345d_firmware_modem.b20_symlink

# Lightweight vendor ImsService bridge and VoLTE/CarrierConfig RRO overlays
PRODUCT_PACKAGES += \
    G0345dIms \
    g0345d-ims-framework-overlay \
    g0345d-carrierconfig-overlay

# Vibrator HAL (AIDL IVibrator v2) for mainline GPIO 119 LDO vibrator
# and GNSS HAL (AIDL IGnss v3) over QMI LOC / QRTR.
PRODUCT_PACKAGES += \
    android.hardware.vibrator-service.g0345d \
    android.hardware.gnss-service.g0345d

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.location.gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.location.gps.xml

# Goodix Fingerprint (QSEECom + gx_fpd + HIDL 2.1 bridge + RRO)
# The legacy Goodix binder bridge talks over /dev/vndbinder, so include the
# vendor servicemanager pair (base_vendor only ships it for API<=29).
PRODUCT_PACKAGES += \
    android.hardware.biometrics.fingerprint@2.0-service \
    g0345d-fingerprint-overlay \
    librpmb \
    vndservicemanager \
    vndservice

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/etc/vendor.g0345d-fp.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.g0345d-fp.rc \
    frameworks/native/data/etc/android.hardware.fingerprint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.fingerprint.xml
