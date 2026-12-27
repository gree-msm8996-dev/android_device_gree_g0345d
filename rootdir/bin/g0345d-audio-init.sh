#!/system/bin/sh
# Wait for the ASoC sound card (registered once ADSP is up), then connect
# MultiMedia1 playback to the QUAT_MI2S_RX backend driving the TFA9890.
for i in $(seq 1 60); do
    [ -e /dev/snd/controlC0 ] && break
    sleep 1
done

/vendor/bin/tinymix "QUAT_MI2S_RX Audio Mixer MultiMedia1" 1
