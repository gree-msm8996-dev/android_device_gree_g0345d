#include <aidl/android/hardware/gnss/BnGnss.h>
#include <aidl/android/hardware/gnss/BnGnssConfiguration.h>
#include <aidl/android/hardware/gnss/IGnssCallback.h>
#include <aidl/android/hardware/gnss/GnssConstellationType.h>
#include <aidl/android/hardware/gnss/GnssLocation.h>
#include <aidl/android/hardware/gnss/GnssSignalType.h>
#include <aidl/android/hardware/gnss/ElapsedRealtime.h>
#include <android/binder_interface_utils.h>
#include <android/log.h>

extern "C" {
void ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <linux/qrtr.h>
#include <mutex>
#include <poll.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define LOG_TAG "GnssG0345D"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace aidl::android::hardware::gnss {

using ndk::ScopedAStatus;

// Accepts the framework's settings: they are for SUPL and the like, which this
// standalone engine does not use.
class GnssConfiguration : public BnGnssConfiguration {
public:
    ndk::ScopedAStatus setSuplVersion(int) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus setSuplMode(int) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus setLppProfile(int) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus setGlonassPositioningProtocol(int) override {
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus setEmergencySuplPdn(bool) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus setEsExtensionSec(int) override { return ndk::ScopedAStatus::ok(); }
    ndk::ScopedAStatus setBlocklist(const std::vector<BlocklistedSource>&) override {
        return ndk::ScopedAStatus::ok();
    }
};

namespace {

constexpr uint32_t QMI_SVC_LOC               = 16;
constexpr uint32_t QMI_LOC_VERSION           = 2;
constexpr size_t   QMI_HEADER_SIZE           = 7;

constexpr uint16_t QMI_LOC_REG_EVENTS_REQ    = 0x0021;
constexpr uint16_t QMI_LOC_START_REQ         = 0x0022;
constexpr uint16_t QMI_LOC_STOP_REQ          = 0x0023;
constexpr uint16_t QMI_LOC_POS_REPORT_IND    = 0x0024;
constexpr uint16_t QMI_LOC_SV_INFO_IND       = 0x0025;
constexpr uint16_t QMI_LOC_NMEA_IND          = 0x0026;
constexpr uint16_t QMI_LOC_INJECT_TIME_REQ_IND = 0x0028;
constexpr uint16_t QMI_LOC_INJECT_POS_REQ_IND  = 0x002A;
constexpr uint16_t QMI_LOC_ENGINE_STATE_IND  = 0x002B;
constexpr uint16_t QMI_LOC_INJECT_UTC_REQ    = 0x0038;
constexpr uint16_t QMI_LOC_INJECT_POS_REQ    = 0x0039;
constexpr uint16_t QMI_LOC_SET_ENGINE_LOCK   = 0x003A;
constexpr uint16_t QMI_LOC_DELETE_ASSIST_REQ = 0x0044;
constexpr uint16_t QMI_LOC_SET_OP_MODE_REQ   = 0x004A;

// QMI LOC event mask: position report, satellite info, NMEA, time and
// position requests, engine and session state.
constexpr uint64_t LOC_EVENTS = (1ULL << 0) | (1ULL << 1) | (1ULL << 2) |
                                (1ULL << 4) | (1ULL << 6) | (1ULL << 7) |
                                (1ULL << 8);

constexpr uint32_t LOC_OP_MODE_STANDALONE = 4;
constexpr uint8_t  LOC_SESSION_ID = 1;
constexpr uint32_t LOC_LOCK_TYPE_NONE = 1;
constexpr uint8_t  QMI_IND_TYPE = 4;
constexpr uint8_t  QMI_RSP_TYPE = 2;
constexpr uint8_t  QMI_REQ_TYPE = 0;

struct TlvView {
    uint8_t type;
    const uint8_t* data;
    uint16_t len;
};

template <typename T>
static std::string tlvOf(const T& value) {
    return std::string(reinterpret_cast<const char*>(&value), sizeof(value));
}

static void appendTlv(std::vector<uint8_t>& buf, uint8_t type, const void* data, uint16_t len) {
    buf.push_back(type);
    buf.push_back(static_cast<uint8_t>(len & 0xFF));
    buf.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
    auto* p = reinterpret_cast<const uint8_t*>(data);
    buf.insert(buf.end(), p, p + len);
}

template <typename T>
static void appendTlv(std::vector<uint8_t>& buf, uint8_t type, const T& value) {
    appendTlv(buf, type, &value, static_cast<uint16_t>(sizeof(T)));
}

static std::vector<TlvView> parseTlvs(const uint8_t* p, size_t len) {
    std::vector<TlvView> out;
    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = p[off];
        uint16_t l = static_cast<uint16_t>(p[off + 1] | (p[off + 2] << 8));
        off += 3;
        if (off + l > len) break;
        out.push_back({t, p + off, l});
        off += l;
    }
    return out;
}

static const TlvView* findTlv(const std::vector<TlvView>& tlvs, uint8_t type) {
    for (const auto& t : tlvs) {
        if (t.type == type) return &t;
    }
    return nullptr;
}

template <typename T>
static bool tlvGet(const std::vector<TlvView>& tlvs, uint8_t type, T* out) {
    auto* t = findTlv(tlvs, type);
    if (!t || t->len != sizeof(T)) return false;
    memcpy(out, t->data, sizeof(T));
    return true;
}

static int64_t nowWallMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

static int64_t nowBoottimeNs() {
    struct timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

// QMI LOC v02 qmiLocSvInfoStructT_v02 (packed 28 bytes on wire)
#pragma pack(push, 1)
struct QmiLocSvInfoWire {
    uint32_t validMask;
    uint32_t system;         // 1=GPS, 2=GALILEO, 3=SBAS, 4=BDS/COMPASS, 5=GLONASS
    uint16_t gnssSvId;
    uint8_t  healthStatus;
    uint32_t svStatus;
    uint8_t  svInfoMask;     // 0x01=ephemeris, 0x02=almanac
    float    elevation;
    float    azimuth;
    float    snr;
};
#pragma pack(pop)

// QMI LOC satellite numbers to Android constellation and number.
static bool mapQmiSv(uint32_t system, uint16_t id, GnssConstellationType* c, int32_t* svid) {
    switch (system) {
        case 1:  // GPS, QZSS at 193-200
            *c = (id >= 193 && id <= 200) ? GnssConstellationType::QZSS
                                          : GnssConstellationType::GPS;
            *svid = id;
            return true;
        case 2:  // Galileo, 301-336
            *c = GnssConstellationType::GALILEO;
            *svid = id > 300 ? id - 300 : id;
            return true;
        case 3:  // SBAS, 33-64 for PRN 120-151
            *c = GnssConstellationType::SBAS;
            *svid = id < 120 ? id + 87 : id;
            return true;
        case 4:  // BeiDou, 201-237
            *c = GnssConstellationType::BEIDOU;
            *svid = id > 200 ? id - 200 : id;
            return true;
        case 5:  // GLONASS, 65-96 for slots 1-32
            *c = GnssConstellationType::GLONASS;
            *svid = id > 64 ? id - 64 : id;
            return true;
        default:
            return false;
    }
}

static int64_t defaultCarrierFreqHz(GnssConstellationType c) {
    switch (c) {
        case GnssConstellationType::GPS:     return 1575420000LL;
        case GnssConstellationType::GLONASS: return 1602000000LL;
        case GnssConstellationType::BEIDOU:  return 1561098000LL;
        case GnssConstellationType::GALILEO: return 1575420000LL;
        case GnssConstellationType::QZSS:    return 1575420000LL;
        case GnssConstellationType::SBAS:    return 1575420000LL;
        default:                             return 0;
    }
}

}  // namespace

class GnssG0345D : public BnGnss {
public:
    GnssG0345D() {
        running_ = true;
        readerThread_ = std::thread([this]() { qrtrLoop(); });
    }

    ~GnssG0345D() override {
        running_ = false;
        {
            std::lock_guard<std::mutex> lk(txMu_);
            if (fd_ >= 0) {
                shutdown(fd_, SHUT_RDWR);
                ::close(fd_);
                fd_ = -1;
            }
            connected_ = false;
        }
        if (readerThread_.joinable()) readerThread_.join();
    }

    ScopedAStatus setCallback(const std::shared_ptr<IGnssCallback>& callback) override {
        if (!callback) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        {
            std::lock_guard<std::mutex> lk(cbMu_);
            cb_ = callback;
        }
        ALOGI("IGnss::setCallback");

        int32_t caps = IGnssCallback::CAPABILITY_SCHEDULING |
                       IGnssCallback::CAPABILITY_MSB |
                       IGnssCallback::CAPABILITY_MSA |
                       IGnssCallback::CAPABILITY_SINGLE_SHOT |
                       IGnssCallback::CAPABILITY_ON_DEMAND_TIME;
        callback->gnssSetCapabilitiesCb(caps);

        IGnssCallback::GnssSystemInfo sysInfo{};
        sysInfo.yearOfHw = 2016;
        sysInfo.name = "G0345D Mainline QMI-LOC GNSS";
        callback->gnssSetSystemInfoCb(sysInfo);

        std::vector<GnssSignalType> sigs;
        auto addSig = [&](GnssConstellationType c, double hz, const char* code) {
            GnssSignalType s{};
            s.constellation = c;
            s.carrierFrequencyHz = hz;
            s.codeType = code;
            sigs.push_back(s);
        };
        addSig(GnssConstellationType::GPS, 1575.42e6, "C");
        addSig(GnssConstellationType::GLONASS, 1602.0e6, "C");
        addSig(GnssConstellationType::BEIDOU, 1561.098e6, "I");
        addSig(GnssConstellationType::GALILEO, 1575.42e6, "C");
        callback->gnssSetSignalTypeCapabilitiesCb(sigs);
        return ScopedAStatus::ok();
    }

    ScopedAStatus close() override {
        ALOGI("IGnss::close");
        stop();
        std::lock_guard<std::mutex> lk(cbMu_);
        cb_.reset();
        return ScopedAStatus::ok();
    }

    ScopedAStatus start() override {
        bool wasActive = sessionActive_.exchange(true);
        ALOGI("IGnss::start (interval=%dms, recurrence=%d)", minIntervalMs_.load(),
              recurrence_.load());
        if (!wasActive && isConnected()) {
            startSession();
        }
        auto cb = getCb();
        if (cb) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::SESSION_BEGIN);
        return ScopedAStatus::ok();
    }

    ScopedAStatus stop() override {
        if (!sessionActive_.exchange(false)) {
            return ScopedAStatus::ok();
        }
        ALOGI("IGnss::stop");
        std::vector<uint8_t> tlv;
        uint8_t sid = LOC_SESSION_ID;
        appendTlv(tlv, 0x01, sid);
        sendQmi(QMI_LOC_STOP_REQ, tlv);

        auto cb = getCb();
        if (cb) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::SESSION_END);
        return ScopedAStatus::ok();
    }

    ScopedAStatus injectTime(int64_t timeMs, int64_t timeReferenceMs,
                             int32_t uncertaintyMs) override {
        if (timeMs <= 0) return ScopedAStatus::ok();
        int64_t elapsedMs = 0;
        if (timeReferenceMs > 0) {
            elapsedMs = nowBoottimeNs() / 1000000LL - timeReferenceMs;
            if (elapsedMs < 0) elapsedMs = 0;
        }
        uint64_t utc = static_cast<uint64_t>(timeMs + elapsedMs);
        uint32_t unc = static_cast<uint32_t>(uncertaintyMs > 0 ? uncertaintyMs : 0);
        std::vector<uint8_t> tlv;
        appendTlv(tlv, 0x01, utc);
        appendTlv(tlv, 0x02, unc);
        sendQmi(QMI_LOC_INJECT_UTC_REQ, tlv);
        ALOGI("injectTime utc=%llu ms unc=%u ms", static_cast<unsigned long long>(utc), unc);
        return ScopedAStatus::ok();
    }

    ScopedAStatus injectLocation(const GnssLocation& loc) override {
        if (!(loc.gnssLocationFlags & GnssLocation::HAS_LAT_LONG) ||
            !(loc.gnssLocationFlags & GnssLocation::HAS_HORIZONTAL_ACCURACY)) {
            return ScopedAStatus::ok();
        }
        double lat = loc.latitudeDegrees;
        double lon = loc.longitudeDegrees;
        float acc = static_cast<float>(loc.horizontalAccuracyMeters);
        uint8_t confidence = 68;
        uint64_t utc = loc.timestampMillis > 0 ? static_cast<uint64_t>(loc.timestampMillis)
                                               : static_cast<uint64_t>(nowWallMs());
        std::vector<uint8_t> tlv;
        appendTlv(tlv, 0x10, lat);
        appendTlv(tlv, 0x11, lon);
        appendTlv(tlv, 0x12, acc);
        appendTlv(tlv, 0x13, confidence);
        appendTlv(tlv, 0x1B, utc);
        sendQmi(QMI_LOC_INJECT_POS_REQ, tlv);
        ALOGI("injectLocation acc=%.0fm", acc);
        return ScopedAStatus::ok();
    }

    ScopedAStatus injectBestLocation(const GnssLocation& loc) override {
        return injectLocation(loc);
    }

    ScopedAStatus deleteAidingData(GnssAidingData aidingDataFlags) override {
        ALOGI("IGnss::deleteAidingData flags=0x%x", static_cast<int>(aidingDataFlags));
        std::vector<uint8_t> tlv;
        if (aidingDataFlags == GnssAidingData::ALL) {
            uint8_t delAll = 1;
            appendTlv(tlv, 0x01, delAll);
            sendQmi(QMI_LOC_DELETE_ASSIST_REQ, tlv);
            return ScopedAStatus::ok();
        }
        const int f = static_cast<int>(aidingDataFlags);
        uint64_t mask = 0;
        if (f & static_cast<int>(GnssAidingData::POSITION)) mask |= 1 << 10;
        if (f & static_cast<int>(GnssAidingData::TIME)) mask |= (1ULL << 11) | (1ULL << 2) | (1ULL << 6);
        if (f & static_cast<int>(GnssAidingData::IONO)) mask |= 1 << 12;
        if (f & static_cast<int>(GnssAidingData::UTC)) mask |= 1 << 13;
        if (f & static_cast<int>(GnssAidingData::HEALTH)) mask |= 1 << 14;
        if (f & static_cast<int>(GnssAidingData::SVDIR)) mask |= (1ULL << 0) | (1ULL << 4) | (1ULL << 8);
        if (f & static_cast<int>(GnssAidingData::SVSTEER)) mask |= (1ULL << 1) | (1ULL << 5) | (1ULL << 9);
        if (f & static_cast<int>(GnssAidingData::SADATA)) mask |= 1 << 15;
        if (f & static_cast<int>(GnssAidingData::RTI)) mask |= 1 << 16;
        if (mask) {
            uint8_t delAll = 0;
            appendTlv(tlv, 0x01, delAll);
            appendTlv(tlv, 0x11, mask);
            sendQmi(QMI_LOC_DELETE_ASSIST_REQ, tlv);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus setPositionMode(const PositionModeOptions& options) override {
        int32_t interval = std::max(options.minIntervalMs, 100);
        int32_t recurrence = (options.recurrence == GnssPositionRecurrence::RECURRENCE_SINGLE) ? 1 : 0;
        bool intervalChanged = (interval != minIntervalMs_.load());
        minIntervalMs_ = interval;
        recurrence_ = recurrence;
        ALOGI("IGnss::setPositionMode interval=%dms recurrence=%d", interval, recurrence);
        if (intervalChanged && sessionActive_.load() && isConnected()) {
            std::vector<uint8_t> tlv;
            uint8_t sid = LOC_SESSION_ID;
            appendTlv(tlv, 0x01, sid);
            sendQmi(QMI_LOC_STOP_REQ, tlv);
            startSession();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus startSvStatus() override {
        svEnabled_ = true;
        return ScopedAStatus::ok();
    }
    ScopedAStatus stopSvStatus() override {
        svEnabled_ = false;
        return ScopedAStatus::ok();
    }
    ScopedAStatus startNmea() override {
        nmeaEnabled_ = true;
        return ScopedAStatus::ok();
    }
    ScopedAStatus stopNmea() override {
        nmeaEnabled_ = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getExtensionGnssConfiguration(
            std::shared_ptr<IGnssConfiguration>* _aidl_return) override {
        static auto configuration = ndk::SharedRefBase::make<GnssConfiguration>();
        *_aidl_return = configuration;
        return ScopedAStatus::ok();
    }

    // Optional extensions: report EX_UNSUPPORTED_OPERATION so framework skips them cleanly
    ScopedAStatus getExtensionPsds(std::shared_ptr<IGnssPsds>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssMeasurement(std::shared_ptr<IGnssMeasurementInterface>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssPowerIndication(std::shared_ptr<IGnssPowerIndication>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssBatching(std::shared_ptr<IGnssBatching>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssGeofence(std::shared_ptr<IGnssGeofence>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssNavigationMessage(std::shared_ptr<IGnssNavigationMessageInterface>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionAGnss(std::shared_ptr<IAGnss>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionAGnssRil(std::shared_ptr<IAGnssRil>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssDebug(std::shared_ptr<IGnssDebug>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssVisibilityControl(std::shared_ptr<visibility_control::IGnssVisibilityControl>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssAntennaInfo(std::shared_ptr<IGnssAntennaInfo>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionMeasurementCorrections(std::shared_ptr<measurement_corrections::IMeasurementCorrectionsInterface>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

private:
    std::shared_ptr<IGnssCallback> getCb() {
        std::lock_guard<std::mutex> lk(cbMu_);
        return cb_;
    }

    bool isConnected() {
        std::lock_guard<std::mutex> lk(txMu_);
        return connected_ && fd_ >= 0;
    }

    void sendQmi(uint16_t msgId, const std::vector<uint8_t>& tlv) {
        std::lock_guard<std::mutex> lk(txMu_);
        if (!connected_ || fd_ < 0) {
            return;
        }
        uint16_t txn = nextTxn_++;
        if (txn == 0) txn = nextTxn_++;

        std::vector<uint8_t> pkt(QMI_HEADER_SIZE + tlv.size());
        pkt[0] = QMI_REQ_TYPE;
        pkt[1] = static_cast<uint8_t>(txn & 0xFF);
        pkt[2] = static_cast<uint8_t>((txn >> 8) & 0xFF);
        pkt[3] = static_cast<uint8_t>(msgId & 0xFF);
        pkt[4] = static_cast<uint8_t>((msgId >> 8) & 0xFF);
        uint16_t tlen = static_cast<uint16_t>(tlv.size());
        pkt[5] = static_cast<uint8_t>(tlen & 0xFF);
        pkt[6] = static_cast<uint8_t>((tlen >> 8) & 0xFF);
        if (!tlv.empty()) memcpy(&pkt[7], tlv.data(), tlv.size());

        ssize_t n = sendto(fd_, pkt.data(), pkt.size(), 0,
                           reinterpret_cast<const struct sockaddr*>(&locAddr_), sizeof(locAddr_));
        if (n < 0) {
            ALOGW("send QMI 0x%04x failed: %s", msgId, strerror(errno));
        }
    }

    void sendEngineLockNone() {
        std::vector<uint8_t> tlv;
        uint32_t lock = LOC_LOCK_TYPE_NONE;
        appendTlv(tlv, 0x01, lock);
        sendQmi(QMI_LOC_SET_ENGINE_LOCK, tlv);
    }

    void sendRegEvents() {
        std::vector<uint8_t> tlv;
        uint64_t mask = LOC_EVENTS;
        appendTlv(tlv, 0x01, mask);
        sendQmi(QMI_LOC_REG_EVENTS_REQ, tlv);
    }

    void sendOpModeStandalone() {
        std::vector<uint8_t> tlv;
        uint32_t mode = LOC_OP_MODE_STANDALONE;
        appendTlv(tlv, 0x01, mode);
        sendQmi(QMI_LOC_SET_OP_MODE_REQ, tlv);
    }

    void setupOnService() {
        // On the LTE modem the location engine comes up locked (GET_ENGINE_LOCK
        // returns ALL); standalone sessions are rejected with SESSION_STATUS_ENGINE_LOCKED
        // until the lock is cleared.  Do this before registering events/starting.
        sendEngineLockNone();
        sendRegEvents();
        sendOpModeStandalone();
    }

    void startSession() {
        std::vector<uint8_t> tlv;
        uint8_t sid = LOC_SESSION_ID;
        uint32_t rec = (recurrence_.load() == 1) ? 2 : 1;  // 1=PERIODIC, 2=SINGLE
        uint32_t intermediate = 1;
        uint32_t interval = static_cast<uint32_t>(std::max(100, minIntervalMs_.load()));
        appendTlv(tlv, 0x01, sid);
        appendTlv(tlv, 0x10, rec);
        appendTlv(tlv, 0x12, intermediate);
        appendTlv(tlv, 0x13, interval);
        sendQmi(QMI_LOC_START_REQ, tlv);
        ALOGI("session start requested every %u ms", interval);
    }

    void handleResponse(uint16_t msgId, const std::vector<TlvView>& tlvs) {
        uint16_t result[2] = {0, 0};
        auto* t = findTlv(tlvs, 0x02);
        if (t && t->len >= 4) {
            memcpy(result, t->data, 4);
            if (result[0] != 0) {
                ALOGW("QMI response 0x%04x failed: result=%u error=%u",
                      msgId, result[0], result[1]);
            }
        }
    }

    void handlePositionInd(const std::vector<TlvView>& tlvs) {
        uint32_t status = 0;
        if (!tlvGet(tlvs, 0x01, &status) || status != 0) return;
        double lat = 0, lon = 0;
        if (!tlvGet(tlvs, 0x10, &lat) || !tlvGet(tlvs, 0x11, &lon)) return;

        GnssLocation loc{};
        loc.gnssLocationFlags = GnssLocation::HAS_LAT_LONG;
        loc.latitudeDegrees = lat;
        loc.longitudeDegrees = lon;

        float f = 0;
        if (tlvGet(tlvs, 0x12, &f)) {
            loc.horizontalAccuracyMeters = f;
            loc.gnssLocationFlags |= GnssLocation::HAS_HORIZONTAL_ACCURACY;
        }
        uint8_t altAssumed = 0;
        bool hasAltAssumed = tlvGet(tlvs, 0x2D, &altAssumed);
        if (!hasAltAssumed || !altAssumed) {
            if (tlvGet(tlvs, 0x1A, &f)) {
                loc.altitudeMeters = f;
                loc.gnssLocationFlags |= GnssLocation::HAS_ALTITUDE;
            }
            if (tlvGet(tlvs, 0x1C, &f)) {
                loc.verticalAccuracyMeters = f;
                loc.gnssLocationFlags |= GnssLocation::HAS_VERTICAL_ACCURACY;
            }
        }
        if (tlvGet(tlvs, 0x18, &f)) {
            loc.speedMetersPerSec = f;
            loc.gnssLocationFlags |= GnssLocation::HAS_SPEED;
        }
        if (tlvGet(tlvs, 0x19, &f)) {
            loc.speedAccuracyMetersPerSecond = f;
            loc.gnssLocationFlags |= GnssLocation::HAS_SPEED_ACCURACY;
        }
        if (tlvGet(tlvs, 0x20, &f)) {
            loc.bearingDegrees = f;
            loc.gnssLocationFlags |= GnssLocation::HAS_BEARING;
        }
        if (tlvGet(tlvs, 0x21, &f)) {
            loc.bearingAccuracyDegrees = f;
            loc.gnssLocationFlags |= GnssLocation::HAS_BEARING_ACCURACY;
        }
        uint64_t utc = 0;
        loc.timestampMillis = tlvGet(tlvs, 0x25, &utc)
                                  ? static_cast<int64_t>(utc)
                                  : nowWallMs();
        loc.elapsedRealtime.flags = ElapsedRealtime::HAS_TIMESTAMP_NS;
        loc.elapsedRealtime.timestampNs = nowBoottimeNs();

        // Satellites used in this fix: count followed by QMI SV numbers.
        std::set<uint16_t> used;
        auto* u = findTlv(tlvs, 0x2C);
        if (u && u->len >= 1) {
            size_t n = std::min<size_t>(u->data[0], (u->len - 1) / 2);
            for (size_t i = 0; i < n; i++) {
                uint16_t sv = 0;
                memcpy(&sv, u->data + 1 + 2 * i, 2);
                used.insert(sv);
            }
        }
        {
            std::lock_guard<std::mutex> lk(usedMu_);
            used_ = std::move(used);
        }

        uint32_t count = ++fixCount_;
        if (count == 1 || (count % 10) == 0) {
            ALOGI("position fix #%u", count);
        }
        auto cb = getCb();
        if (cb) cb->gnssLocationCb(loc);
    }

    void handleSvInfoInd(const std::vector<TlvView>& tlvs) {
        if (!sessionActive_.load() || !svEnabled_.load()) return;
        auto* listTlv = findTlv(tlvs, 0x10);
        if (!listTlv || listTlv->len < 1) return;

        uint8_t count = listTlv->data[0];
        size_t avail = listTlv->len - 1;
        size_t entrySize = sizeof(QmiLocSvInfoWire);
        if (count == 0 || avail < entrySize) return;
        if (static_cast<size_t>(count) * entrySize > avail) {
            count = static_cast<uint8_t>(avail / entrySize);
        }

        std::set<uint16_t> used;
        {
            std::lock_guard<std::mutex> lk(usedMu_);
            used = used_;
        }

        std::vector<IGnssCallback::GnssSvInfo> svs;
        svs.reserve(count);
        for (uint8_t i = 0; i < count; i++) {
            QmiLocSvInfoWire w{};
            memcpy(&w, listTlv->data + 1 + i * entrySize, entrySize);
            // gts3 requires both valid bits (SV id and system) set.
            if (!(w.validMask & 0x01) || !(w.validMask & 0x02)) continue;

            GnssConstellationType constellation = GnssConstellationType::UNKNOWN;
            int32_t svid = 0;
            if (!mapQmiSv(w.system, w.gnssSvId, &constellation, &svid)) continue;

            IGnssCallback::GnssSvInfo info{};
            info.svid = svid;
            info.constellation = constellation;
            info.cN0Dbhz = (w.validMask & 0x80) ? w.snr : 0.0f;
            info.basebandCN0DbHz = info.cN0Dbhz;
            info.elevationDegrees = (w.validMask & 0x20) ? w.elevation : 0.0f;
            info.azimuthDegrees = (w.validMask & 0x40) ? w.azimuth : 0.0f;
            info.carrierFrequencyHz = defaultCarrierFreqHz(constellation);

            int32_t flags = 0;
            if (w.validMask & 0x10) {
                if (w.svInfoMask & 0x01) flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_EPHEMERIS_DATA);
                if (w.svInfoMask & 0x02) flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA);
            }
            if (used.count(w.gnssSvId)) {
                flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::USED_IN_FIX);
            }
            if (info.carrierFrequencyHz > 0) {
                flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_CARRIER_FREQUENCY);
            }
            info.svFlag = flags;
            svs.push_back(info);
        }

        auto cb = getCb();
        if (cb) cb->gnssSvStatusCb(svs);
    }

    void handleNmeaInd(const std::vector<TlvView>& tlvs) {
        if (!sessionActive_.load() || !nmeaEnabled_.load()) return;
        auto* t = findTlv(tlvs, 0x01);
        if (!t || t->len == 0) return;
        size_t len = 0;
        while (len < t->len && t->data[len] != '\0') ++len;
        std::string text(reinterpret_cast<const char*>(t->data), len);
        std::istringstream lines(text);
        std::string line;
        auto cb = getCb();
        if (!cb) return;
        int64_t now = nowWallMs();
        while (std::getline(lines, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && (line[0] == '$' || line[0] == '!')) {
                cb->gnssNmeaCb(now, line);
            }
        }
    }

    void handleEngineStateInd(const std::vector<TlvView>& tlvs) {
        uint32_t st = 0;
        if (!tlvGet(tlvs, 0x01, &st)) return;
        engineOn_ = (st == 1);
        ALOGI("engine %s", st == 1 ? "on" : "off");
        auto cb = getCb();
        if (!cb) return;
        if (st == 1) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::ENGINE_ON);
        else if (st == 2) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::ENGINE_OFF);
    }

    void handleControl(const uint8_t* data, size_t len) {
        if (len < sizeof(struct qrtr_ctrl_pkt)) return;
        struct qrtr_ctrl_pkt pkt;
        memcpy(&pkt, data, sizeof(pkt));
        const uint32_t service = pkt.server.service;
        const uint32_t version = pkt.server.instance & 0xFF;
        if (pkt.cmd == QRTR_TYPE_NEW_SERVER && service == QMI_SVC_LOC) {
            if (version != QMI_LOC_VERSION) {
                ALOGW("QMI_SVC_LOC version %u, expected %u: ignored", version, QMI_LOC_VERSION);
                return;
            }
            bool changed = false;
            {
                std::lock_guard<std::mutex> lk(txMu_);
                if (!connected_) {
                    locAddr_.sq_family = AF_QIPCRTR;
                    locAddr_.sq_node = pkt.server.node;
                    locAddr_.sq_port = pkt.server.port;
                    connected_ = true;
                    changed = true;
                }
            }
            if (changed) {
                ALOGI("Connected to QMI_SVC_LOC at node=%u port=%u version=%u",
                      pkt.server.node, pkt.server.port, version);
                setupOnService();
                if (sessionActive_.load()) startSession();
            }
        } else if (pkt.cmd == QRTR_TYPE_DEL_SERVER && service == QMI_SVC_LOC) {
            bool changed = false;
            {
                std::lock_guard<std::mutex> lk(txMu_);
                if (connected_ && pkt.server.node == locAddr_.sq_node &&
                    pkt.server.port == locAddr_.sq_port) {
                    connected_ = false;
                    locAddr_ = {};
                    changed = true;
                }
            }
            if (changed) {
                engineOn_ = false;
                ALOGI("QMI_SVC_LOC gone (modem restart?), waiting for it to come back");
            }
        }
    }

    void sendLookup() {
        struct qrtr_ctrl_pkt pkt{};
        pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
        pkt.server.service = QMI_SVC_LOC;
        pkt.server.instance = 0;
        struct sockaddr_qrtr ctrl{};
        ctrl.sq_family = AF_QIPCRTR;
        ctrl.sq_node = localNode_;
        ctrl.sq_port = QRTR_PORT_CTRL;
        std::lock_guard<std::mutex> lk(txMu_);
        if (fd_ >= 0) {
            sendto(fd_, &pkt, sizeof(pkt), 0,
                   reinterpret_cast<struct sockaddr*>(&ctrl), sizeof(ctrl));
        }
    }

    void qrtrLoop() {
        int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            ALOGE("socket(AF_QIPCRTR) failed: %s", strerror(errno));
            return;
        }
        struct sockaddr_qrtr me{};
        socklen_t slen = sizeof(me);
        if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&me), &slen) == 0) {
            localNode_ = me.sq_node;
        }
        {
            std::lock_guard<std::mutex> lk(txMu_);
            fd_ = fd;
        }
        sendLookup();
        auto lastLookup = std::chrono::steady_clock::now();

        uint8_t buf[8192];
        while (running_) {
            struct pollfd pfd{fd, POLLIN, 0};
            int pr = poll(&pfd, 1, 500);
            if (pr < 0) {
                if (errno == EINTR) continue;
                ALOGE("poll failed: %s", strerror(errno));
                break;
            }
            if (pr == 0) {
                if (!isConnected() &&
                    std::chrono::steady_clock::now() - lastLookup > std::chrono::seconds(2)) {
                    sendLookup();
                    lastLookup = std::chrono::steady_clock::now();
                }
                continue;
            }

            struct sockaddr_qrtr src{};
            socklen_t srclen = sizeof(src);
            ssize_t n = recvfrom(fd, buf, sizeof(buf), 0,
                                 reinterpret_cast<struct sockaddr*>(&src), &srclen);
            if (n < 0) {
                if (errno == EINTR) continue;
                ALOGW("recvfrom failed: %s", strerror(errno));
                continue;
            }
            if (src.sq_port == QRTR_PORT_CTRL) {
                handleControl(buf, static_cast<size_t>(n));
                continue;
            }
            if (n < static_cast<ssize_t>(QMI_HEADER_SIZE)) continue;
            {
                std::lock_guard<std::mutex> lk(txMu_);
                if (!connected_ || src.sq_node != locAddr_.sq_node ||
                    src.sq_port != locAddr_.sq_port) {
                    continue;
                }
            }

            uint8_t type = buf[0];
            uint16_t msgId = static_cast<uint16_t>(buf[3] | (buf[4] << 8));
            uint16_t tlen = static_cast<uint16_t>(buf[5] | (buf[6] << 8));
            if (QMI_HEADER_SIZE + tlen > static_cast<size_t>(n)) continue;

            auto tlvs = parseTlvs(buf + QMI_HEADER_SIZE, tlen);
            if (type == QMI_RSP_TYPE) {
                handleResponse(msgId, tlvs);
            } else if (type == QMI_IND_TYPE) {
                switch (msgId) {
                    case QMI_LOC_POS_REPORT_IND:
                        handlePositionInd(tlvs);
                        break;
                    case QMI_LOC_SV_INFO_IND:
                        handleSvInfoInd(tlvs);
                        break;
                    case QMI_LOC_NMEA_IND:
                        handleNmeaInd(tlvs);
                        break;
                    case QMI_LOC_INJECT_TIME_REQ_IND:
                        if (auto cb = getCb()) cb->gnssRequestTimeCb();
                        break;
                    case QMI_LOC_INJECT_POS_REQ_IND:
                        if (auto cb = getCb()) cb->gnssRequestLocationCb(false, false);
                        break;
                    case QMI_LOC_ENGINE_STATE_IND:
                        handleEngineStateInd(tlvs);
                        break;
                    default:
                        break;
                }
            }
        }
    }

    std::mutex cbMu_;
    std::shared_ptr<IGnssCallback> cb_;

    std::mutex txMu_;
    int fd_ = -1;
    bool connected_ = false;
    struct sockaddr_qrtr locAddr_{};
    uint16_t nextTxn_ = 1;
    uint32_t localNode_ = 0;

    std::mutex usedMu_;
    std::set<uint16_t> used_;

    std::atomic<bool> running_{false};
    std::atomic<bool> sessionActive_{false};
    std::atomic<bool> engineOn_{false};
    std::atomic<bool> svEnabled_{true};
    std::atomic<bool> nmeaEnabled_{true};
    std::atomic<int32_t> minIntervalMs_{1000};
    std::atomic<int32_t> recurrence_{0};
    std::atomic<uint32_t> fixCount_{0};

    std::thread readerThread_;
};

}  // namespace aidl::android::hardware::gnss

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    auto gnss = ndk::SharedRefBase::make<aidl::android::hardware::gnss::GnssG0345D>();
    const std::string instance = std::string(aidl::android::hardware::gnss::IGnss::descriptor) + "/default";
    binder_status_t status = AServiceManager_addService(gnss->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        ALOGE("Failed to register %s: %d", instance.c_str(), status);
        return 1;
    }
    ALOGI("Registered %s", instance.c_str());
    ABinderProcess_joinThreadPool();
    return 0;
}
