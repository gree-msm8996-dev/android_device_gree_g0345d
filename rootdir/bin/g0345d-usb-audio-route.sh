#!/system/bin/sh
# G0345D USB-C analog audio accessory manager.
#
# The stock audio HAL toggles board switches via /dev/tusb320.  On mainline the
# TUSB320 driver performs the board switching in-kernel and exports the result
# as /sys/bus/i2c/devices/1-0067/audio_accessory.  When an analog (no-DAC)
# USB-C headset is attached, route the primary media PCM (MultiMedia1) from
# the TFA9890 speaker path (QUAT_MI2S_RX) to WCD9335 SLIMBUS_6_RX/HPH.
TINYMIX=/vendor/bin/tinymix
SYSFS=$(ls /sys/bus/i2c/devices/*-0067/audio_accessory 2>/dev/null | head -n 1)
last=0

apply_analog() {
    # Break route before enabling headphone path.
    $TINYMIX "QUAT_MI2S_RX Audio Mixer MultiMedia1" 0
    $TINYMIX "SLIMBUS_6_RX Audio Mixer MultiMedia1" 0
    $TINYMIX "SLIMBUS_6_RX Audio Mixer MultiMedia3" 0
    $TINYMIX "SLIMBUS_6_RX Audio Mixer MultiMedia1" 1
    $TINYMIX "SLIM RX2 MUX" "AIF4_PB"
    $TINYMIX "SLIM RX3 MUX" "AIF4_PB"
    $TINYMIX "SLIM_6_RX Channels" "Two"
    $TINYMIX "RX INT1_2 MUX" "RX2"
    $TINYMIX "RX INT2_2 MUX" "RX3"
    $TINYMIX "RX INT1 DEM MUX" "CLSH_DSM_OUT"
    $TINYMIX "RX INT2 DEM MUX" "CLSH_DSM_OUT"
    $TINYMIX "HPHL Volume" 20
    $TINYMIX "HPHR Volume" 20
}

apply_default() {
    $TINYMIX "SLIMBUS_6_RX Audio Mixer MultiMedia1" 0
    $TINYMIX "SLIMBUS_6_RX Audio Mixer MultiMedia3" 0
    $TINYMIX "QUAT_MI2S_RX Audio Mixer MultiMedia1" 1
}

for i in $(seq 1 60); do
    [ -e /dev/snd/controlC0 ] && break
    sleep 1
done

while true; do
    val=0
    [ -n "$SYSFS" ] && [ -r "$SYSFS" ] && val=$(cat "$SYSFS" 2>/dev/null)
    case "$val" in 1) val=1 ;; *) val=0 ;; esac
    if [ "$val" != "$last" ]; then
        if [ "$val" = "1" ]; then
            apply_analog
        else
            apply_default
        fi
        last=$val
    fi
    sleep 1
done
