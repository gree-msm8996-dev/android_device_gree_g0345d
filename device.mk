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

# Vendor package.
$(call inherit-product, vendor/gree/g0345d/g0345d-vendor.mk)

# Permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml

# Mainline graphics stack: Mesa freedreno (GLES 3.1 on Adreno 530) + minigbm
# MSM gralloc + drm_hwcomposer on /dev/dri/card0. Vulkan is intentionally not
# advertised (Turnip does not support a5xx).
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
    android.hardware.health-service.example \
    android.hardware.security.keymint-service.nonsecure \
    com.android.hardware.audio \
    com.android.hardware.power \
    com.android.hardware.gatekeeper.nonsecure \
    com.android.hardware.memtrack

# Minimal mainline AIDL audio HAL + cuttlefish-compatible policy (stub/no codec
# hardware yet, but lets audioserver and AudioService start instead of crashing).
PRODUCT_COPY_FILES += \
    hardware/interfaces/audio/aidl/default/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml \
    device/google/cuttlefish/shared/config/audio/policy/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    device/google/cuttlefish/shared/config/audio/policy/primary_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration_7_0.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_with_le_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_with_le_audio_policy_configuration_7_0.xml \
    frameworks/av/services/audiopolicy/config/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml \
    frameworks/av/services/audiopolicy/config/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml

# Init scripts and fstab
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/etc/fstab.qcom:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.qcom \
    $(LOCAL_PATH)/rootdir/etc/fstab.qcom:$(TARGET_COPY_OUT_RAMDISK)/fstab.qcom \
    $(LOCAL_PATH)/rootdir/etc/init.qcom.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.qcom.rc \
    $(LOCAL_PATH)/rootdir/etc/ueventd.qcom.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc

# G0345D mainline has no Bluetooth controller or HAL: hide the generic
# android.hardware.bluetooth feature so SystemServer does not start
# BluetoothManagerService and the Bluetooth stack does not abort in a crash
# loop. SystemConfig applies unavailable-feature after reading all permission
# XMLs, so this overrides full_base_telephony's handheld_core_hardware.xml.
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/config/g0345d_excluded_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/g0345d_excluded_hardware.xml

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

# Security: software KeyMint (no trusted OS used yet).
# KeyMint requires a valid vendor security patch level or keystore2 aborts.
VENDOR_SECURITY_PATCH := 2026-12-01

# Kernel 7.3 is newer than the kernel releases listed in Android 15 FCM.
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# Screen density
PRODUCT_VENDOR_PROPERTIES += \
    ro.sf.lcd_density=400 \
    ro.hw_timeout_multiplier=4 \
    ro.vendor.boot_security_patch=2026-12-01
