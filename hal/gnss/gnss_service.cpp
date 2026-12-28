#include <aidl/android/hardware/gnss/BnGnss.h>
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

namespace {

constexpr uint32_t QMI_SVC_LOC               = 16;
constexpr uint16_t QMI_LOC_REG_EVENTS_REQ    = 0x0021;
constexpr uint16_t QMI_LOC_START_REQ         = 0x0022;
constexpr uint16_t QMI_LOC_STOP_REQ          = 0x0023;
constexpr uint16_t QMI_LOC_POS_REPORT_IND    = 0x0024;
constexpr uint16_t QMI_LOC_SV_INFO_IND       = 0x0025;
constexpr uint16_t QMI_LOC_NMEA_IND          = 0x0026;
constexpr uint16_t QMI_LOC_ENGINE_STATE_IND  = 0x002B;
constexpr uint16_t QMI_LOC_INJECT_UTC_REQ    = 0x0038;
constexpr uint16_t QMI_LOC_INJECT_POS_REQ    = 0x0039;
constexpr uint16_t QMI_LOC_DELETE_ASSIST_REQ = 0x0047;

constexpr uint64_t LOC_EVENT_POS_REPORT   = 0x00000001ULL;
constexpr uint64_t LOC_EVENT_SV_INFO      = 0x00000002ULL;
constexpr uint64_t LOC_EVENT_NMEA         = 0x00000004ULL;
constexpr uint64_t LOC_EVENT_ENGINE_STATE = 0x00000080ULL;

struct TlvView {
    uint8_t type;
    const uint8_t* data;
    uint16_t len;
};

static void appendTlv(std::vector<uint8_t>& buf, uint8_t type, const void* data, uint16_t len) {
    buf.push_back(type);
    buf.push_back(static_cast<uint8_t>(len & 0xFF));
    buf.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
    auto* p = reinterpret_cast<const uint8_t*>(data);
    buf.insert(buf.end(), p, p + len);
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
    uint32_t system;         // 1=GPS, 2=GALILEO, 3=SBAS, 4=COMPASS/BDS, 5=GLONASS, 6=BDS
    uint16_t gnssSvId;
    uint8_t  healthStatus;
    uint32_t svStatus;       // 1=IDLE, 2=SEARCH, 3=TRACK
    uint8_t  svInfoMask;     // 0x01=ephemeris, 0x02=almanac
    float    elevation;
    float    azimuth;
    float    snr;
};
#pragma pack(pop)

static GnssConstellationType mapQmiConstellation(uint32_t sys, uint16_t* svid) {
    switch (sys) {
        case 1:  // GPS
            return GnssConstellationType::GPS;
        case 2:  // GALILEO
            if (*svid >= 301 && *svid <= 336) *svid -= 300;
            return GnssConstellationType::GALILEO;
        case 3:  // SBAS
            return GnssConstellationType::SBAS;
        case 4:  // COMPASS / BDS
        case 6:  // BDS
            if (*svid >= 201 && *svid <= 263) *svid -= 200;
            return GnssConstellationType::BEIDOU;
        case 5:  // GLONASS
            if (*svid >= 65 && *svid <= 96) *svid -= 64;
            return GnssConstellationType::GLONASS;
        default:
            if (*svid >= 193 && *svid <= 202) return GnssConstellationType::QZSS;
            return GnssConstellationType::UNKNOWN;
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
        if (fd_ >= 0) {
            shutdown(fd_, SHUT_RDWR);
            ::close(fd_);
            fd_ = -1;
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
                       IGnssCallback::CAPABILITY_SINGLE_SHOT;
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
        ALOGI("IGnss::start (interval=%dms, recurrence=%d)", minIntervalMs_.load(), recurrence_.load());
        sessionActive_ = true;
        sendRegEvents();

        std::vector<uint8_t> tlv;
        uint8_t sid = 1;
        uint32_t rec = (recurrence_.load() == 1) ? 2 : 1;  // QMI: 1=PERIODIC, 2=SINGLE
        uint32_t interval = static_cast<uint32_t>(std::max(100, minIntervalMs_.load()));
        appendTlv(tlv, 0x01, &sid, 1);
        appendTlv(tlv, 0x10, &rec, 4);
        appendTlv(tlv, 0x13, &interval, 4);
        sendQmi(QMI_LOC_START_REQ, tlv);

        auto cb = getCb();
        if (cb) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::SESSION_BEGIN);
        return ScopedAStatus::ok();
    }

    ScopedAStatus stop() override {
        ALOGI("IGnss::stop");
        sessionActive_ = false;
        std::vector<uint8_t> tlv;
        uint8_t sid = 1;
        appendTlv(tlv, 0x01, &sid, 1);
        sendQmi(QMI_LOC_STOP_REQ, tlv);

        auto cb = getCb();
        if (cb) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::SESSION_END);
        return ScopedAStatus::ok();
    }

    ScopedAStatus injectTime(int64_t timeMs, int64_t /*timeReferenceMs*/, int32_t uncertaintyMs) override {
        if (timeMs <= 0) return ScopedAStatus::ok();
        uint64_t utc = static_cast<uint64_t>(timeMs);
        uint32_t unc = static_cast<uint32_t>(uncertaintyMs > 0 ? uncertaintyMs : 3500);
        std::vector<uint8_t> tlv;
        appendTlv(tlv, 0x01, &utc, 8);
        appendTlv(tlv, 0x02, &unc, 4);
        sendQmi(QMI_LOC_INJECT_UTC_REQ, tlv);
        return ScopedAStatus::ok();
    }

    ScopedAStatus injectLocation(const GnssLocation& loc) override {
        if (!(loc.gnssLocationFlags & GnssLocation::HAS_LAT_LONG)) return ScopedAStatus::ok();
        std::vector<uint8_t> tlv;
        double lat = loc.latitudeDegrees;
        double lon = loc.longitudeDegrees;
        float acc = (loc.gnssLocationFlags & GnssLocation::HAS_HORIZONTAL_ACCURACY)
                        ? static_cast<float>(loc.horizontalAccuracyMeters)
                        : 5000.0f;
        appendTlv(tlv, 0x10, &lat, 8);
        appendTlv(tlv, 0x11, &lon, 8);
        appendTlv(tlv, 0x12, &acc, 4);
        sendQmi(QMI_LOC_INJECT_POS_REQ, tlv);
        return ScopedAStatus::ok();
    }

    ScopedAStatus injectBestLocation(const GnssLocation& loc) override {
        return injectLocation(loc);
    }

    ScopedAStatus deleteAidingData(GnssAidingData aidingDataFlags) override {
        ALOGI("IGnss::deleteAidingData flags=0x%x", static_cast<int>(aidingDataFlags));
        std::vector<uint8_t> tlv;
        uint8_t delAll = (aidingDataFlags == GnssAidingData::ALL) ? 1 : 0;
        appendTlv(tlv, 0x01, &delAll, 1);
        sendQmi(QMI_LOC_DELETE_ASSIST_REQ, tlv);
        return ScopedAStatus::ok();
    }

    ScopedAStatus setPositionMode(const PositionModeOptions& options) override {
        minIntervalMs_ = std::max(100, options.minIntervalMs);
        recurrence_ = (options.recurrence == GnssPositionRecurrence::RECURRENCE_SINGLE) ? 1 : 0;
        ALOGI("IGnss::setPositionMode interval=%dms recurrence=%d",
              minIntervalMs_.load(), recurrence_.load());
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

    // Optional extensions: report EX_UNSUPPORTED_OPERATION so framework skips them cleanly
    ScopedAStatus getExtensionPsds(std::shared_ptr<IGnssPsds>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
    ScopedAStatus getExtensionGnssConfiguration(std::shared_ptr<IGnssConfiguration>* r) override { *r = nullptr; return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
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

    bool ensureConnected() {
        std::lock_guard<std::mutex> lk(txMu_);
        if (connected_ && fd_ >= 0) return true;

        if (fd_ < 0) {
            fd_ = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
            if (fd_ < 0) {
                ALOGE("socket(AF_QIPCRTR) failed: %s", strerror(errno));
                return false;
            }
        }

        struct sockaddr_qrtr me{};
        socklen_t slen = sizeof(me);
        if (getsockname(fd_, reinterpret_cast<struct sockaddr*>(&me), &slen) < 0 || me.sq_port == 0) {
            struct sockaddr_qrtr bindAddr{};
            bindAddr.sq_family = AF_QIPCRTR;
            bind(fd_, reinterpret_cast<struct sockaddr*>(&bindAddr), sizeof(bindAddr));
            slen = sizeof(me);
            getsockname(fd_, reinterpret_cast<struct sockaddr*>(&me), &slen);
        }

        struct qrtr_ctrl_pkt pkt{};
        pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
        pkt.server.service = QMI_SVC_LOC;
        pkt.server.instance = 0;

        struct sockaddr_qrtr ctrl{};
        ctrl.sq_family = AF_QIPCRTR;
        ctrl.sq_node = me.sq_node;
        ctrl.sq_port = QRTR_PORT_CTRL;

        if (sendto(fd_, &pkt, sizeof(pkt), 0,
                   reinterpret_cast<struct sockaddr*>(&ctrl), sizeof(ctrl)) < 0) {
            return false;
        }

        uint8_t buf[4096];
        struct pollfd pfd{fd_, POLLIN, 0};
        while (poll(&pfd, 1, 1000) > 0) {
            struct sockaddr_qrtr src{};
            socklen_t srclen = sizeof(src);
            ssize_t n = recvfrom(fd_, buf, sizeof(buf), 0,
                                 reinterpret_cast<struct sockaddr*>(&src), &srclen);
            if (n < static_cast<ssize_t>(sizeof(struct qrtr_ctrl_pkt))) continue;
            if (src.sq_port == QRTR_PORT_CTRL) {
                auto* r = reinterpret_cast<struct qrtr_ctrl_pkt*>(buf);
                if (r->cmd == QRTR_TYPE_NEW_SERVER) {
                    if (r->server.service == 0 && r->server.node == 0 && r->server.port == 0) break;
                    if (r->server.service == QMI_SVC_LOC) {
                        locAddr_.sq_family = AF_QIPCRTR;
                        locAddr_.sq_node = r->server.node;
                        locAddr_.sq_port = r->server.port;
                        connected_ = true;
                        ALOGI("Connected to QMI_SVC_LOC at node=%u port=%u",
                              locAddr_.sq_node, locAddr_.sq_port);
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void sendQmi(uint16_t msgId, const std::vector<uint8_t>& tlv) {
        if (!connected_ && !ensureConnected()) {
            ALOGW("QMI_SVC_LOC not ready for msg 0x%04x", msgId);
            return;
        }
        std::lock_guard<std::mutex> lk(txMu_);
        if (fd_ < 0 || !connected_) return;
        uint16_t txn = nextTxn_++;
        if (txn == 0) txn = nextTxn_++;

        std::vector<uint8_t> pkt(7 + tlv.size());
        pkt[0] = 0x00;  // REQ
        pkt[1] = static_cast<uint8_t>(txn & 0xFF);
        pkt[2] = static_cast<uint8_t>((txn >> 8) & 0xFF);
        pkt[3] = static_cast<uint8_t>(msgId & 0xFF);
        pkt[4] = static_cast<uint8_t>((msgId >> 8) & 0xFF);
        uint16_t tlen = static_cast<uint16_t>(tlv.size());
        pkt[5] = static_cast<uint8_t>(tlen & 0xFF);
        pkt[6] = static_cast<uint8_t>((tlen >> 8) & 0xFF);
        if (!tlv.empty()) memcpy(&pkt[7], tlv.data(), tlv.size());

        sendto(fd_, pkt.data(), pkt.size(), 0,
               reinterpret_cast<const struct sockaddr*>(&locAddr_), sizeof(locAddr_));
    }

    void sendRegEvents() {
        std::vector<uint8_t> tlv;
        uint64_t mask = LOC_EVENT_POS_REPORT | LOC_EVENT_SV_INFO |
                        LOC_EVENT_NMEA | LOC_EVENT_ENGINE_STATE;
        appendTlv(tlv, 0x01, &mask, 8);
        sendQmi(QMI_LOC_REG_EVENTS_REQ, tlv);
    }

    void handlePositionInd(const std::vector<TlvView>& tlvs) {
        auto* stTlv = findTlv(tlvs, 0x01);
        if (!stTlv || stTlv->len < 4) return;
        uint32_t status = 0;
        memcpy(&status, stTlv->data, 4);
        // 0 = QMI_LOC_SESS_STATUS_SUCCESS (only report completed fixes!)
        if (status != 0) return;

        auto* latTlv = findTlv(tlvs, 0x10);
        auto* lonTlv = findTlv(tlvs, 0x11);
        if (!latTlv || latTlv->len != 8 || !lonTlv || lonTlv->len != 8) return;

        GnssLocation loc{};
        loc.gnssLocationFlags = GnssLocation::HAS_LAT_LONG;
        memcpy(&loc.latitudeDegrees, latTlv->data, 8);
        memcpy(&loc.longitudeDegrees, lonTlv->data, 8);

        if (auto* t = findTlv(tlvs, 0x12); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.horizontalAccuracyMeters = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_HORIZONTAL_ACCURACY;
        }
        if (auto* t = findTlv(tlvs, 0x16); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.altitudeMeters = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_ALTITUDE;
        } else if (auto* t = findTlv(tlvs, 0x17); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.altitudeMeters = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_ALTITUDE;
        }
        if (auto* t = findTlv(tlvs, 0x18); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.speedMetersPerSec = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_SPEED;
        }
        if (auto* t = findTlv(tlvs, 0x1A); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.bearingDegrees = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_BEARING;
        }
        if (auto* t = findTlv(tlvs, 0x1C); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.verticalAccuracyMeters = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_VERTICAL_ACCURACY;
        }
        if (auto* t = findTlv(tlvs, 0x1D); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.speedAccuracyMetersPerSecond = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_SPEED_ACCURACY;
        }
        if (auto* t = findTlv(tlvs, 0x1E); t && t->len == 4) {
            float v = 0; memcpy(&v, t->data, 4);
            loc.bearingAccuracyDegrees = v;
            loc.gnssLocationFlags |= GnssLocation::HAS_BEARING_ACCURACY;
        }
        if (auto* t = findTlv(tlvs, 0x22); t && t->len == 8) {
            uint64_t ts = 0; memcpy(&ts, t->data, 8);
            loc.timestampMillis = static_cast<int64_t>(ts);
        } else {
            loc.timestampMillis = nowWallMs();
        }

        loc.elapsedRealtime.flags = ElapsedRealtime::HAS_TIMESTAMP_NS |
                                    ElapsedRealtime::HAS_TIME_UNCERTAINTY_NS;
        loc.elapsedRealtime.timestampNs = nowBoottimeNs();
        loc.elapsedRealtime.timeUncertaintyNs = 1000000.0;

        auto cb = getCb();
        if (cb) cb->gnssLocationCb(loc);
    }

    void handleSvInfoInd(const std::vector<TlvView>& tlvs) {
        if (!svEnabled_.load()) return;
        auto* listTlv = findTlv(tlvs, 0x10);
        if (!listTlv || listTlv->len < 1) return;

        uint8_t count = listTlv->data[0];
        size_t avail = listTlv->len - 1;
        size_t entrySize = sizeof(QmiLocSvInfoWire);
        if (count == 0 || avail < entrySize) return;
        if (count * entrySize > avail) {
            count = static_cast<uint8_t>(avail / entrySize);
        }

        std::vector<IGnssCallback::GnssSvInfo> svs;
        svs.reserve(count);

        for (uint8_t i = 0; i < count; i++) {
            QmiLocSvInfoWire w{};
            memcpy(&w, listTlv->data + 1 + i * entrySize, entrySize);
            if (!(w.validMask & 0x02)) continue;  // gnssSvId valid

            uint16_t svid = w.gnssSvId;
            GnssConstellationType c = mapQmiConstellation(w.system, &svid);

            IGnssCallback::GnssSvInfo info{};
            info.svid = svid;
            info.constellation = c;
            info.cN0Dbhz = (w.validMask & 0x80) ? w.snr : 0.0f;
            info.basebandCN0DbHz = info.cN0Dbhz;
            info.elevationDegrees = (w.validMask & 0x20) ? w.elevation : 0.0f;
            info.azimuthDegrees = (w.validMask & 0x40) ? w.azimuth : 0.0f;
            info.carrierFrequencyHz = defaultCarrierFreqHz(c);

            int32_t flags = static_cast<int32_t>(IGnssCallback::GnssSvFlags::NONE);
            if (w.validMask & 0x10) {
                if (w.svInfoMask & 0x01) flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_EPHEMERIS_DATA);
                if (w.svInfoMask & 0x02) flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA);
            }
            if ((w.validMask & 0x08) && w.svStatus == 3) {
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
        if (!nmeaEnabled_.load()) return;
        auto* t = findTlv(tlvs, 0x01);
        if (!t || t->len == 0) return;
        std::string nmea(reinterpret_cast<const char*>(t->data), t->len);
        while (!nmea.empty() && nmea.back() == '\0') nmea.pop_back();
        if (nmea.empty()) return;
        auto cb = getCb();
        if (cb) cb->gnssNmeaCb(nowWallMs(), nmea);
    }

    void handleEngineStateInd(const std::vector<TlvView>& tlvs) {
        auto* t = findTlv(tlvs, 0x01);
        if (!t || t->len < 4) return;
        uint32_t st = 0;
        memcpy(&st, t->data, 4);
        auto cb = getCb();
        if (!cb) return;
        if (st == 1) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::ENGINE_ON);
        else if (st == 2) cb->gnssStatusCb(IGnssCallback::GnssStatusValue::ENGINE_OFF);
    }

    void qrtrLoop() {
        uint8_t buf[8192];
        while (running_) {
            if (!connected_) {
                if (!ensureConnected()) {
                    std::this_thread::sleep_for(std::chrono::seconds(2));
                    continue;
                }
                sendRegEvents();
            }

            struct pollfd pfd{fd_, POLLIN, 0};
            int pr = poll(&pfd, 1, 500);
            if (pr <= 0) continue;

            struct sockaddr_qrtr src{};
            socklen_t slen = sizeof(src);
            ssize_t n = recvfrom(fd_, buf, sizeof(buf), 0,
                                 reinterpret_cast<struct sockaddr*>(&src), &slen);
            if (n < 7) continue;
            if (src.sq_port == QRTR_PORT_CTRL) continue;

            uint8_t type = buf[0];
            uint16_t msgId = static_cast<uint16_t>(buf[3] | (buf[4] << 8));
            uint16_t tlen = static_cast<uint16_t>(buf[5] | (buf[6] << 8));
            if (7 + tlen > static_cast<size_t>(n)) continue;
            if (type != 0x04) continue;  // IND only

            auto tlvs = parseTlvs(buf + 7, tlen);
            switch (msgId) {
                case QMI_LOC_POS_REPORT_IND:   handlePositionInd(tlvs); break;
                case QMI_LOC_SV_INFO_IND:      handleSvInfoInd(tlvs); break;
                case QMI_LOC_NMEA_IND:         handleNmeaInd(tlvs); break;
                case QMI_LOC_ENGINE_STATE_IND: handleEngineStateInd(tlvs); break;
                default: break;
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

    std::atomic<bool> running_{false};
    std::atomic<bool> sessionActive_{false};
    std::atomic<bool> svEnabled_{true};
    std::atomic<bool> nmeaEnabled_{true};
    std::atomic<int32_t> minIntervalMs_{1000};
    std::atomic<int32_t> recurrence_{0};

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
