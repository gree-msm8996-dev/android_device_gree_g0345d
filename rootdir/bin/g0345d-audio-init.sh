#!/system/bin/sh
# Wait for the ASoC sound card (registered once ADSP is up).
for i in $(seq 1 60); do
    [ -e /dev/snd/controlC0 ] && break
    sleep 1
done

TINYMIX=/vendor/bin/tinymix

# Speaker: MultiMedia1 (PCM0) -> QUAT_MI2S_RX -> TFA9890.
$TINYMIX "QUAT_MI2S_RX Audio Mixer MultiMedia1" 1

# Earpiece: MultiMedia3 (PCM2) -> SLIMBUS_0_RX -> WCD9335 AIF1_PB -> EAR.
$TINYMIX "SLIMBUS_0_RX Audio Mixer MultiMedia3" 1
$TINYMIX "SLIM RX0 MUX" "AIF1_PB"
$TINYMIX "RX INT0_1 MIX1 INP0" "RX0"
$TINYMIX "RX INT0 DEM MUX" "CLSH_DSM_OUT"
$TINYMIX "EAR PA Volume" 4

# Built-in microphone: MultiMedia2 (PCM1) -> SLIMBUS_0_TX -> AIF1_CAP ->
# SLIM TX7 -> DEC7 -> ADC7 -> AMIC6 (Gree family main analog microphone).
$TINYMIX "MultiMedia2 Mixer SLIMBUS_0_TX" 1
$TINYMIX "AIF1_CAP Mixer SLIM TX7" 1
$TINYMIX "SLIM TX7 MUX" "DEC7"
$TINYMIX "ADC MUX7" "AMIC"
$TINYMIX "AMIC MUX7" "ADC6"
$TINYMIX "ADC6 Volume" 12