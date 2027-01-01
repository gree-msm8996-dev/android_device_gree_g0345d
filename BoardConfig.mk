#
# Copyright (C) 2026 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

DEVICE_PATH := device/gree/g0345d

# Architecture
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_ABI2 :=
TARGET_CPU_VARIANT := generic
TARGET_CPU_VARIANT_RUNTIME := kryo

TARGET_2ND_ARCH := arm
TARGET_2ND_ARCH_VARIANT := armv8-a
TARGET_2ND_CPU_ABI := armeabi-v7a
TARGET_2ND_CPU_ABI2 := armeabi
TARGET_2ND_CPU_VARIANT := generic
TARGET_2ND_CPU_VARIANT_RUNTIME := kryo

# Bootloader / platform
TARGET_BOOTLOADER_BOARD_NAME := msm8996
TARGET_NO_BOOTLOADER := true
# Neutral platform name (as gts3 mainline): "msm8996" would pull in
# Qualcomm legacy hardware/qcom/* display/media HALs we do not use.
TARGET_BOARD_PLATFORM := g0345d

# Mainline Linux 7.3.8 kernel, built from source with the G0345D DTB appended.
BOARD_KERNEL_BASE := 0x80000000
BOARD_KERNEL_PAGESIZE := 4096
BOARD_KERNEL_IMAGE_NAME := Image.gz
BOARD_KERNEL_APPEND_DTBS := qcom/msm8996-gree-g0345d.dtb
BOARD_KERNEL_TAGS_OFFSET := 0x00000100
BOARD_RAMDISK_OFFSET := 0x01000000
BOARD_RAMDISK_USE_XZ := true
BOARD_BOOT_HEADER_VERSION := 0
BOARD_KERNEL_CMDLINE := console=ttyMSM0,115200n8 androidboot.console=ttyMSM0 androidboot.hardware=qcom androidboot.selinux=permissive firmware_class.path=/vendor/firmware/ androidboot.boot_devices=soc@0/624000.ufshc androidboot.usbcontroller=6a00000.usb loop.max_part=7 panic=5 loglevel=7 androidboot.init_fatal_reboot_target=recovery
TARGET_KERNEL_SOURCE := kernel/gree/msm8996-mainline
TARGET_KERNEL_CONFIG := g0345d_defconfig
TARGET_KERNEL_VERSION := 7.3

# Use the device's AIDL radio service instead of AOSP's legacy rild.
ENABLE_VENDOR_RIL_SERVICE := true
TARGET_VENDOR_PROP := $(DEVICE_PATH)/vendor.prop

# Partitions (G0345D stock GPT; vendor from sde entry 34, 691798016 bytes)
BOARD_BOOTIMAGE_PARTITION_SIZE := 67108864
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 99614720
BOARD_CACHEIMAGE_PARTITION_SIZE := 268435456
BOARD_USERDATAIMAGE_PARTITION_SIZE := 59212771328
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 3221225472
BOARD_VENDORIMAGE_PARTITION_SIZE := 691798016
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_FLASH_BLOCK_SIZE := 262144
TARGET_COPY_OUT_VENDOR := vendor
TARGET_USES_MKE2FS := true
TARGET_USERIMAGES_USE_EXT4 := true
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := ext4

# A/B
AB_OTA_UPDATER := false

# Graphics / bring-up: Mesa freedreno on Adreno 530, GLES 3.1 + experimental
# Turnip A5xx Vulkan 1.1 HAL (system UI remains on skiaglthreaded).
USE_OPENGL_RENDERER := true
TARGET_USES_ION := false
BOARD_MESA3D_USES_MESON_BUILD := true
BOARD_MESA3D_GALLIUM_DRIVERS := freedreno
BOARD_MESA3D_VULKAN_DRIVERS := freedreno
BOARD_MESA3D_MESON_ARGS := -Dfreedreno-kmds=msm

# Wi-Fi: ath10k (QCA6174) through the kernel's nl80211. No vendor Wi-Fi HAL:
# the framework drives wpa_supplicant and hostapd directly.
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_HOSTAPD_DRIVER := NL80211
WPA_SUPPLICANT_VERSION := VER_0_8_X

# SELinux (permissive during initial mainline bring-up)
BOARD_VENDOR_SEPOLICY_DIRS += external/minigbm/cros_gralloc/sepolicy
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy
include device/lineage/sepolicy/libperfmgr/sepolicy.mk
include hardware/sony/timekeep/sepolicy/SEPolicy.mk

# VINTF
DEVICE_MANIFEST_FILE := $(DEVICE_PATH)/vintf/manifest.xml
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/vintf/android.hardware.audio.service-usb.xml

# Recovery fstab
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/rootdir/etc/fstab.qcom

# Vendor blobs makefile
-include vendor/gree/g0345d/BoardConfigVendor.mk
