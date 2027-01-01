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

# Built-in microphones (matching stock G0345D mixer_paths_tasha.xml):
#   adc5 = AMIC5 primary/bottom mic (handset-mic, voice-rec-mic, camcorder-mic)
#   adc6 = AMIC6 secondary/speaker-side mic (speaker-mic, voice-speaker-mic)
# Configure both capture chains; only TX5 is enabled by default.  The call
# route helper switches AIF1_CAP between TX5 (earpiece/general) and TX7
# (speakerphone), matching stock's voice-speaker-mic -> speaker-mic -> adc6.
# The AIDL HAL opens MultiMedia1 capture for the primary input; keep
# MultiMedia2 as well for the legacy capture device.
$TINYMIX "MultiMedia1 Mixer SLIMBUS_0_TX" 1
$TINYMIX "MultiMedia2 Mixer SLIMBUS_0_TX" 1
$TINYMIX "SLIM TX5 MUX" "DEC5"
$TINYMIX "ADC MUX5" "AMIC"
$TINYMIX "AMIC MUX5" "ADC5"
$TINYMIX "SLIM TX7 MUX" "DEC7"
$TINYMIX "ADC MUX7" "AMIC"
$TINYMIX "AMIC MUX7" "ADC6"
$TINYMIX "AIF1_CAP Mixer SLIM TX7" 0
$TINYMIX "AIF1_CAP Mixer SLIM TX5" 1
$TINYMIX "ADC5 Volume" 18
$TINYMIX "ADC6 Volume" 18

# Communication device selected by Telecom/AudioPolicy (earpiece by default).
if [ ! -e /dev/g0345d_call_route ]; then
    echo earpiece > /dev/g0345d_call_route
fi
chmod 0666 /dev/g0345d_call_route
if [ ! -e /dev/g0345d_call_volume ]; then
    echo 0 > /dev/g0345d_call_volume
fi
chmod 0666 /dev/g0345d_call_volume
