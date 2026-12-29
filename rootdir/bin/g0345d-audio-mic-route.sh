#!/system/bin/sh
# Select G0345D analog microphone path to match stock mixer_paths_tasha.xml:
#   adc5 (AMIC5, handset-mic / voice-rec-mic): primary/bottom mic, default and
#         earpiece calls.
#   adc6 (AMIC6, speaker-mic / voice-speaker-mic): secondary/speaker-side mic,
#         used for speakerphone so the mic next to the loudspeaker is not used
#         as the main talk mic (matches stock voice-speaker-mic).
TINYMIX=/vendor/bin/tinymix
case "$1" in
speaker)
    $TINYMIX "AIF1_CAP Mixer SLIM TX5" 0
    $TINYMIX "AIF1_CAP Mixer SLIM TX7" 1
    $TINYMIX "ADC6 Volume" 18
    ;;
earpiece|record|*)
    $TINYMIX "AIF1_CAP Mixer SLIM TX7" 0
    $TINYMIX "AIF1_CAP Mixer SLIM TX5" 1
    $TINYMIX "ADC5 Volume" 18
    ;;
esac
exit 0
