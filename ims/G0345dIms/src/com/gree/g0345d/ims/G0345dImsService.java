package com.gree.g0345d.ims;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioDeviceAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsService;
import android.telephony.ims.feature.CapabilityChangeRequest;
import android.telephony.ims.feature.ImsFeature;
import android.telephony.ims.feature.MmTelFeature;
import android.telephony.ims.stub.ImsConfigImplBase;
import android.telephony.ims.stub.ImsFeatureConfiguration;
import android.telephony.ims.stub.ImsRegistrationImplBase;
import android.util.Log;

import java.io.BufferedReader;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Lightweight vendor ImsService bridge for Gree G0345D mainline Radio HAL.
 * Connects to @g0345d_ims (ImsDcmManager) to reflect modem VoLTE registration
 * state and forward user VoLTE toggle changes to QMI_IMSS(18) 0x0053.
 * Actual voice call setup/audio stays on IRadioVoice + QMI_VOICE + q6voice
 * via shouldProcessCall() -> PROCESS_CALL_CSFB.
 */
public class G0345dImsService extends ImsService {
    private static final String TAG = "G0345dIms";
    private static final String IPC_SOCKET_NAME = "g0345d_ims";

    // ProvisioningManager keys (ProvisioningManager.KEY_*)
    private static final int KEY_VLT_SETTING_ENABLED = 10;
    private static final int KEY_VOICE_OVER_LTE_ENABLED = 68;

    private final Object mLock = new Object();
    private final G0345dMmTelFeature mMmTel = new G0345dMmTelFeature();
    private final G0345dImsRegistration mRegistration = new G0345dImsRegistration();
    private final G0345dImsConfig mConfig = new G0345dImsConfig();

    private volatile boolean mRunning = false;
    private volatile boolean mVolteEnabled = true;
    private volatile int mRegState = 0;   // 0=NOT_REG, 1=REGISTERING, 2=REGISTERED, 3=LIMITED
    private volatile int mVoipState = 0;  // 0=UNAVAIL, 1=LIMITED, 2=AVAIL
    private volatile int mLastPublishedReg = -1;
    private volatile boolean mLastPublishedVoiceCap = false;

    private Thread mIpcThread;
    private volatile OutputStream mIpcOut;
    private AudioManager mAudioManager;
    private AudioManager.OnCommunicationDeviceChangedListener mCommDeviceListener;
    private volatile int mCommDeviceType = -1;
    private volatile boolean mVolumeRunning = false;
    private volatile int mLastVolumeStep = -1;
    private volatile boolean mRouteRunning = false;
    private volatile String mLastRoute = "";

    @Override
    public void onCreate() {
        super.onCreate();
        Log.i(TAG, "onCreate");
        startCallRouteMonitor();
        startCallVolumeMonitor();
        startIpcLoop();
    }

    @Override
    public void onDestroy() {
        Log.i(TAG, "onDestroy");
        if (mAudioManager != null && mCommDeviceListener != null) {
            try {
                mAudioManager.removeOnCommunicationDeviceChangedListener(mCommDeviceListener);
            } catch (Throwable ignored) {
            }
        }
        mRunning = false;
        mVolumeRunning = false;
        mRouteRunning = false;
        Thread t = mIpcThread;
        if (t != null) {
            t.interrupt();
        }
        super.onDestroy();
    }

    @Override
    public ImsFeatureConfiguration querySupportedImsFeatures() {
        Log.i(TAG, "querySupportedImsFeatures -> slot0 FEATURE_MMTEL");
        return new ImsFeatureConfiguration.Builder()
                .addFeature(0, ImsFeature.FEATURE_MMTEL)
                .build();
    }

    @Override
    public void readyForFeatureCreation() {
        Log.i(TAG, "readyForFeatureCreation");
        startIpcLoop();
    }

    @Override
    public MmTelFeature createMmTelFeature(int slotId) {
        Log.i(TAG, "createMmTelFeature slot=" + slotId);
        mMmTel.setFeatureState(ImsFeature.STATE_READY);
        publishState(true);
        return mMmTel;
    }

    @Override
    public MmTelFeature createMmTelFeatureForSubscription(int slotId, int subscriptionId) {
        Log.i(TAG, "createMmTelFeatureForSubscription slot=" + slotId + " sub=" + subscriptionId);
        mMmTel.setFeatureState(ImsFeature.STATE_READY);
        publishState(true);
        return mMmTel;
    }

    @Override
    public ImsRegistrationImplBase getRegistration(int slotId) {
        return mRegistration;
    }

    @Override
    public ImsRegistrationImplBase getRegistrationForSubscription(int slotId, int subscriptionId) {
        return mRegistration;
    }

    @Override
    public ImsConfigImplBase getConfig(int slotId) {
        return mConfig;
    }

    @Override
    public ImsConfigImplBase getConfigForSubscription(int slotId, int subscriptionId) {
        return mConfig;
    }

    @Override
    public void enableIms(int slotId) {
        Log.i(TAG, "enableIms slot=" + slotId);
        startIpcLoop();
        sendIpcCommand("GET\n");
    }

    @Override
    public void enableImsForSubscription(int slotId, int subscriptionId) {
        Log.i(TAG, "enableImsForSubscription slot=" + slotId + " sub=" + subscriptionId);
        enableIms(slotId);
    }

    @Override
    public void disableIms(int slotId) {
        Log.i(TAG, "disableIms slot=" + slotId);
    }

    @Override
    public void disableImsForSubscription(int slotId, int subscriptionId) {
        Log.i(TAG, "disableImsForSubscription slot=" + slotId + " sub=" + subscriptionId);
    }

    /**
     * Publish the framework-selected communication device (earpiece/speaker)
     * to the Radio HAL so q6voice routes calls to the matching AFE port.
     */
    private void startCallRouteMonitor() {
        try {
            mAudioManager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
            if (mAudioManager == null) {
                Log.w(TAG, "AudioManager unavailable, keeping earpiece route");
                writeCallRoute(null);
                return;
            }
            /* Avoid getCommunicationDevice()/isBluetoothScoOn() in the monitor:
             * both synchronously enter AudioDeviceBroker under mDeviceStateLock
             * (the latter also binds to BluetoothHeadset audio state).  Calling
             * them from IMS' 100 ms poller or listener stalls AudioDeviceBroker
             * message handling, delaying SCO route updates and call switches. */
            mCommDeviceListener = new AudioManager.OnCommunicationDeviceChangedListener() {
                @Override
                public void onCommunicationDeviceChanged(AudioDeviceInfo device) {
                    mCommDeviceType = device != null ? device.getType() : -1;
                    writeCallRouteType(mCommDeviceType);
                }
            };
            mAudioManager.addOnCommunicationDeviceChangedListener(
                    getMainExecutor(), mCommDeviceListener);
            // Poll the native AudioPolicy device list for USAGE_VOICE_COMMUNICATION;
            // this queries AudioSystem/APM directly and never takes the
            // AudioDeviceBroker lock or BluetoothHeadset binder lock.
            mRouteRunning = true;
            final AudioAttributes voiceAttrs = new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                    .build();
            Thread routeThread = new Thread(new Runnable() {
                @Override
                public void run() {
                    while (mRouteRunning) {
                        try {
                            List<AudioDeviceAttributes> routed =
                                    mAudioManager.getDevicesForAttributes(voiceAttrs);
                            boolean speaker = (mCommDeviceType == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER);
                            if (routed != null) {
                                for (AudioDeviceAttributes attr : routed) {
                                    if (attr.getType() == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) {
                                        speaker = true;
                                    }
                                }
                            }
                            writeCallRouteType(speaker
                                    ? AudioDeviceInfo.TYPE_BUILTIN_SPEAKER : -1);
                        } catch (Throwable ignored) {
                        }
                        try {
                            Thread.sleep(100);
                        } catch (InterruptedException ignored) {
                            if (!mRouteRunning) break;
                        }
                    }
                }
            }, "G0345dImsRoute");
            routeThread.setDaemon(true);
            routeThread.start();
        } catch (Throwable t) {
            Log.w(TAG, "call route monitor setup failed", t);
            writeCallRoute(null);
        }
    }

    /**
     * Publish the active STREAM_VOICE_CALL volume as a 0..5 ADSP CVP step.
     * 0 is maximum volume, 5 is the lowest gain step (matching stock's
     * inverted VSS_IVOLUME_CMD_SET_STEP mapping).
     */
    private void startCallVolumeMonitor() {
        mVolumeRunning = true;
        Thread t = new Thread(new Runnable() {
            @Override
            public void run() {
                while (mVolumeRunning) {
                    writeCallVolume();
                    try {
                        Thread.sleep(150);
                    } catch (InterruptedException ignored) {
                        if (!mVolumeRunning) break;
                    }
                }
            }
        }, "G0345dImsVolume");
        t.setDaemon(true);
        t.start();
    }

    private void writeCallVolume() {
        if (mAudioManager == null) return;
        try {
            int idx = mAudioManager.getStreamVolume(AudioManager.STREAM_VOICE_CALL);
            int max = mAudioManager.getStreamMaxVolume(AudioManager.STREAM_VOICE_CALL);
            int min = mAudioManager.getStreamMinVolume(AudioManager.STREAM_VOICE_CALL);
            int step = 0;
            if (max > min) {
                step = Math.round((max - idx) * 5.0f / (max - min));
            }
            if (step < 0) step = 0;
            if (step > 5) step = 5;
            if (step == mLastVolumeStep) return;
            try (FileOutputStream fos = new FileOutputStream("/dev/g0345d_call_volume")) {
                fos.write((step + "\n").getBytes(StandardCharsets.UTF_8));
                mLastVolumeStep = step;
                Log.i(TAG, "call volume index=" + idx + "/" + max + " -> step " + step);
            }
        } catch (Throwable t) {
            Log.w(TAG, "write call volume failed: " + t.getMessage());
        }
    }

    private boolean isAnalogUsbAudioAttached() {
        String[] paths = {
            "/sys/bus/i2c/devices/3-0067/audio_accessory",
            "/sys/bus/i2c/devices/1-0067/audio_accessory"
        };
        for (String path : paths) {
            try (java.io.FileInputStream fis = new java.io.FileInputStream(path)) {
                return fis.read() == '1';
            } catch (Throwable ignored) {
            }
        }
        return false;
    }

    private void writeCallRoute(AudioDeviceInfo device) {
        writeCallRouteType(device != null ? device.getType() : -1);
    }

    private synchronized void writeCallRouteType(int type) {
        /* Keep all headset call audio on the phone's own earpiece/speaker
         * and body microphones, matching the unplugged call path.  Bluetooth
         * SCO and USB/wired headsets are still selected by Telecom as the
         * communication device, but the cellular voice path stays on
         * earpiece/speaker so call setup and earpiece<->speaker switching are
         * fast and do not depend on SCO or USB audio plumbing. */
        String route = "earpiece";
        if (type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) {
            route = "speaker";
        }
        if (route.equals(mLastRoute)) {
            return;
        }
        mLastRoute = route;
        Log.i(TAG, "call route -> " + route + " (type=" + type + ")");
        try (FileOutputStream fos = new FileOutputStream("/dev/g0345d_call_route")) {
            fos.write((route + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.w(TAG, "write call route failed: " + e.getMessage());
        }
    }

    private void startIpcLoop() {
        synchronized (mLock) {
            if (mRunning) return;
            mRunning = true;
            mIpcThread = new Thread(new Runnable() {
                @Override
                public void run() {
                    ipcLoop();
                }
            }, "G0345dImsIpc");
            mIpcThread.setDaemon(true);
            mIpcThread.start();
        }
    }

    private void sendIpcCommand(final String cmd) {
        final OutputStream out = mIpcOut;
        if (out != null) {
            Thread sender = new Thread(new Runnable() {
                @Override
                public void run() {
                    try {
                        synchronized (out) {
                            out.write(cmd.getBytes(StandardCharsets.UTF_8));
                            out.flush();
                        }
                    } catch (IOException e) {
                        Log.w(TAG, "IPC write failed: " + cmd.trim() + " err=" + e.getMessage());
                    }
                }
            }, "G0345dImsCmd");
            sender.setDaemon(true);
            sender.start();
        } else {
            Log.w(TAG, "IPC not connected, cannot send: " + cmd.trim());
        }
    }

    private void ipcLoop() {
        while (mRunning) {
            LocalSocket sock = null;
            try {
                sock = new LocalSocket();
                sock.connect(new LocalSocketAddress(IPC_SOCKET_NAME, LocalSocketAddress.Namespace.ABSTRACT));
                OutputStream out = sock.getOutputStream();
                BufferedReader in = new BufferedReader(
                        new InputStreamReader(sock.getInputStream(), StandardCharsets.UTF_8));
                mIpcOut = out;
                Log.i(TAG, "Connected to @" + IPC_SOCKET_NAME);
                synchronized (out) {
                    out.write("GET\n".getBytes(StandardCharsets.UTF_8));
                    out.flush();
                }

                String line;
                while (mRunning && (line = in.readLine()) != null) {
                    handleIpcLine(line.trim());
                }
            } catch (IOException e) {
                Log.w(TAG, "IPC loop error: " + e.getMessage());
            } finally {
                mIpcOut = null;
                if (sock != null) {
                    try {
                        sock.close();
                    } catch (IOException ignored) {
                    }
                }
            }
            if (mRunning) {
                try {
                    Thread.sleep(2000);
                } catch (InterruptedException ignored) {
                    if (!mRunning) break;
                }
            }
        }
    }

    private void handleIpcLine(String line) {
        if (line.isEmpty() || line.equals("OK")) return;
        if (!line.startsWith("STATE ")) {
            Log.i(TAG, "IPC msg: " + line);
            return;
        }

        int reg = mRegState;
        int voip = mVoipState;
        boolean enabled = mVolteEnabled;
        String[] parts = line.substring(6).split("\\s+");
        for (String p : parts) {
            int eq = p.indexOf('=');
            if (eq <= 0) continue;
            String k = p.substring(0, eq);
            String v = p.substring(eq + 1);
            try {
                int iv = Integer.parseInt(v);
                if (k.equals("reg")) reg = iv;
                else if (k.equals("voip")) voip = iv;
                else if (k.equals("enabled")) enabled = (iv != 0);
            } catch (NumberFormatException ignored) {
            }
        }
        Log.i(TAG, "IPC state: reg=" + reg + " voip=" + voip + " enabled=" + enabled);
        mRegState = reg;
        mVoipState = voip;
        mVolteEnabled = enabled;
        publishState(false);
    }

    private void publishState(boolean force) {
        boolean volteUp = mVolteEnabled && mRegState == 2 && mVoipState == 2;
        boolean registering = mVolteEnabled && mRegState == 1;
        int pubReg = volteUp ? 2 : (registering ? 1 : 0);

        if (!force && pubReg == mLastPublishedReg && volteUp == mLastPublishedVoiceCap) {
            return;
        }
        mLastPublishedReg = pubReg;
        mLastPublishedVoiceCap = volteUp;

        try {
            mMmTel.setFeatureState(ImsFeature.STATE_READY);
            if (volteUp) {
                mRegistration.onRegistered(ImsRegistrationImplBase.REGISTRATION_TECH_LTE);
                mMmTel.notifyCapabilitiesStatusChanged(
                        new MmTelFeature.MmTelCapabilities(MmTelFeature.MmTelCapabilities.CAPABILITY_TYPE_VOICE));
                Log.i(TAG, "Published IMS: REGISTERED(LTE) VOICE=ON");
            } else if (registering) {
                mMmTel.notifyCapabilitiesStatusChanged(new MmTelFeature.MmTelCapabilities(0));
                mRegistration.onRegistering(ImsRegistrationImplBase.REGISTRATION_TECH_LTE);
                Log.i(TAG, "Published IMS: REGISTERING(LTE)");
            } else {
                mMmTel.notifyCapabilitiesStatusChanged(new MmTelFeature.MmTelCapabilities(0));
                mRegistration.onDeregistered(
                        new ImsReasonInfo(ImsReasonInfo.CODE_LOCAL_IMS_SERVICE_DOWN, 0, "VoLTE off"));
                Log.i(TAG, "Published IMS: DEREGISTERED VOICE=OFF");
            }
        } catch (Throwable t) {
            Log.w(TAG, "publishState failed: " + t.getMessage());
        }
    }

    private final class G0345dMmTelFeature extends MmTelFeature {
        @Override
        public void onFeatureReady() {
            Log.i(TAG, "MmTelFeature onFeatureReady -> STATE_READY");
            setFeatureState(ImsFeature.STATE_READY);
            startIpcLoop();
            publishState(true);
        }

        @Override
        public void onFeatureRemoved() {
            Log.i(TAG, "MmTelFeature onFeatureRemoved");
            setFeatureState(ImsFeature.STATE_UNAVAILABLE);
        }

        @Override
        public boolean queryCapabilityConfiguration(int capability, int radioTech) {
            boolean res = mVolteEnabled
                    && capability == MmTelCapabilities.CAPABILITY_TYPE_VOICE
                    && radioTech == ImsRegistrationImplBase.REGISTRATION_TECH_LTE;
            Log.i(TAG, "queryCapabilityConfiguration cap=" + capability + " tech=" + radioTech + " -> " + res);
            return res;
        }

        @Override
        public void changeEnabledCapabilities(CapabilityChangeRequest request, CapabilityCallbackProxy callback) {
            if (request == null) return;
            List<CapabilityChangeRequest.CapabilityPair> toEnable = request.getCapabilitiesToEnable();
            if (toEnable != null) {
                for (CapabilityChangeRequest.CapabilityPair pair : toEnable) {
                    if (pair.getCapability() == MmTelCapabilities.CAPABILITY_TYPE_VOICE
                            && pair.getRadioTech() == ImsRegistrationImplBase.REGISTRATION_TECH_LTE) {
                        Log.i(TAG, "changeEnabledCapabilities: ENABLE VoLTE LTE");
                        mVolteEnabled = true;
                        mConfig.setLocalInt(KEY_VLT_SETTING_ENABLED, 1);
                        mConfig.setLocalInt(KEY_VOICE_OVER_LTE_ENABLED, 1);
                        sendIpcCommand("SET_VOLTE 1\n");
                        publishState(true);
                    }
                }
            }
            List<CapabilityChangeRequest.CapabilityPair> toDisable = request.getCapabilitiesToDisable();
            if (toDisable != null) {
                for (CapabilityChangeRequest.CapabilityPair pair : toDisable) {
                    if (pair.getCapability() == MmTelCapabilities.CAPABILITY_TYPE_VOICE
                            && pair.getRadioTech() == ImsRegistrationImplBase.REGISTRATION_TECH_LTE) {
                        Log.i(TAG, "changeEnabledCapabilities: DISABLE VoLTE LTE");
                        mVolteEnabled = false;
                        mConfig.setLocalInt(KEY_VLT_SETTING_ENABLED, 0);
                        mConfig.setLocalInt(KEY_VOICE_OVER_LTE_ENABLED, 0);
                        sendIpcCommand("SET_VOLTE 0\n");
                        publishState(true);
                    }
                }
            }
        }

        @Override
        public int shouldProcessCall(String[] numbers) {
            // Keep actual call setup/receive/audio on IRadioVoice + QMI_VOICE + q6voice.
            return MmTelFeature.PROCESS_CALL_CSFB;
        }
    }

    private final class G0345dImsRegistration extends ImsRegistrationImplBase {
    }

    private final class G0345dImsConfig extends ImsConfigImplBase {
        private final Map<Integer, Integer> mIntValues = new HashMap<Integer, Integer>();
        private final Map<Integer, String> mStrValues = new HashMap<Integer, String>();

        G0345dImsConfig() {
            mIntValues.put(KEY_VLT_SETTING_ENABLED, 1);
            mIntValues.put(KEY_VOICE_OVER_LTE_ENABLED, 1);
        }

        synchronized void setLocalInt(int item, int value) {
            mIntValues.put(item, value);
        }

        @Override
        public synchronized int getConfigInt(int item) {
            Integer v = mIntValues.get(item);
            if (v != null) return v;
            if (item == KEY_VLT_SETTING_ENABLED || item == KEY_VOICE_OVER_LTE_ENABLED) {
                return 1;
            }
            return CONFIG_RESULT_UNKNOWN;
        }

        @Override
        public synchronized int setConfig(int item, int value) {
            mIntValues.put(item, value);
            Log.i(TAG, "ImsConfig setConfig(" + item + ", " + value + ")");
            if (item == KEY_VLT_SETTING_ENABLED || item == KEY_VOICE_OVER_LTE_ENABLED) {
                boolean en = (value != 0);
                mVolteEnabled = en;
                sendIpcCommand(en ? "SET_VOLTE 1\n" : "SET_VOLTE 0\n");
                publishState(true);
            }
            notifyProvisionedValueChanged(item, value);
            return CONFIG_RESULT_SUCCESS;
        }

        @Override
        public synchronized String getConfigString(int item) {
            return mStrValues.get(item);
        }

        @Override
        public synchronized int setConfig(int item, String value) {
            mStrValues.put(item, value);
            notifyProvisionedValueChanged(item, value);
            return CONFIG_RESULT_SUCCESS;
        }
    }
}
