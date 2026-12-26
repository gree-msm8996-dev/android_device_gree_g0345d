#
# Copyright (C) 2026 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)

$(call inherit-product, device/gree/g0345d/device.mk)

# Bring-up: no adb authentication.
WITH_ADB_INSECURE := true

$(call inherit-product, vendor/lineage/config/common_full_phone.mk)

PRODUCT_NAME := lineage_g0345d
PRODUCT_DEVICE := g0345d
PRODUCT_BRAND := GREE
PRODUCT_MODEL := G0345D
PRODUCT_MANUFACTURER := GREE

PRODUCT_BUILD_PROP_OVERRIDES += \
    BuildDesc="GREE/G0345D/G0345D:7.1.2/N2G47H/:user/dev-keys"

BUILD_FINGERPRINT := "GREE/G0345D/G0345D:7.1.2/N2G47H/:user/dev-keys"

TARGET_VENDOR := gree

TARGET_SCREEN_HEIGHT := 2160
TARGET_SCREEN_WIDTH := 1080
PRODUCT_AAPT_CONFIG := normal
PRODUCT_AAPT_PREF_CONFIG := 400dpi
