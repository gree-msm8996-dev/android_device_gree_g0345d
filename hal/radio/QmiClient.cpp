#include "QmiClient.h"

#include <android/log.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#define LOG_TAG "RadioG0345D"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace g0345d::radio {

static inline uint16_t rdU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
static inline void wrU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

void TlvWriter::addU8(uint8_t type, uint8_t val) {
    addBytes(type, &val, 1);
}

void TlvWriter::addU16(uint8_t type, uint16_t val) {
    uint8_t b[2] = {
        static_cast<uint8_t>(val & 0xFF),
        static_cast<uint8_t>((val >> 8) & 0xFF),
    };
    addBytes(type, b, 2);
}

void TlvWriter::addU32(uint8_t type, uint32_t val) {
    uint8_t b[4] = {
        static_cast<uint8_t>(val & 0xFF),
        static_cast<uint8_t>((val >> 8) & 0xFF),
        static_cast<uint8_t>((val >> 16) & 0xFF),
        static_cast<uint8_t>((val >> 24) & 0xFF),
    };
    addBytes(type, b, 4);
}

void TlvWriter::addU64(uint8_t type, uint64_t val) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>((val >> (8 * i)) & 0xFF);
    addBytes(type, b, 8);
}

void TlvWriter::addBytes(uint8_t type, const uint8_t* data, size_t len) {
    buf_.push_back(type);
    buf_.push_back(static_cast<uint8_t>(len & 0xFF));
    buf_.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
    if (len > 0 && data) {
        buf_.insert(buf_.end(), data, data + len);
    }
}

void TlvWriter::addRaw(uint8_t type, const std::vector<uint8_t>& data) {
    addBytes(type, data.data(), data.size());
}

std::vector<TlvView> parseTlvs(const uint8_t* buf, size_t len) {
    std::vector<TlvView> out;
    size_t off = 0;
    while (off + 3 <= len) {
        uint8_t t = buf[off];
        uint16_t l = rdU16(buf + off + 1);
        off += 3;
        if (off + l > len) break;
        out.push_back(TlvView{t, buf + off, l});
        off += l;
    }
    return out;
}

const TlvView* findTlv(const std::vector<TlvView>& tlvs, uint8_t type) {
    for (const auto& t : tlvs) {
        if (t.type == type) return &t;
    }
    return nullptr;
}

bool parseResultTlv(const std::vector<TlvView>& tlvs, uint16_t* outRes, uint16_t* outErr) {
    const TlvView* t = findTlv(tlvs, 0x02);
    if (!t || t->len < 4) return false;
    *outRes = t->u16(0);
    *outErr = t->u16(2);
    return true;
}

std::string bytesToHex(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

std::vector<uint8_t> hexToBytes(const std::string& hex) {
    auto nyb = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        int hi = nyb(hex[i]);
        int lo = nyb(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string maskSerial(const std::string& s) {
    if (s.empty()) return "<empty>";
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        if (i >= 4 && i + 2 < out.size()) out[i] = '*';
    }
    return out;
}

QmiClient::QmiClient() = default;

QmiClient::~QmiClient() {
    shutdown();
}

int QmiClient::lookupServices(std::map<uint32_t, struct sockaddr_qrtr>& out) {
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
    if (fd < 0) {
        ALOGE("socket(AF_QIPCRTR) failed: %s", strerror(errno));
        return -1;
    }
    struct timeval tv{ .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_qrtr local{};
    socklen_t llen = sizeof(local);
    if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&local), &llen) < 0) {
        ALOGE("getsockname(AF_QIPCRTR) failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    struct sockaddr_qrtr ctrl{};
    ctrl.sq_family = AF_QIPCRTR;
    ctrl.sq_node = local.sq_node;
    ctrl.sq_port = QRTR_PORT_CTRL;

    struct qrtr_ctrl_pkt pkt{};
    pkt.cmd = QRTR_TYPE_NEW_LOOKUP;
    if (sendto(fd, &pkt, sizeof(pkt), 0,
               reinterpret_cast<struct sockaddr*>(&ctrl), sizeof(ctrl)) < 0) {
        ALOGE("sendto(NEW_LOOKUP) failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    int count = 0;
    for (int i = 0; i < 256; ++i) {
        struct qrtr_ctrl_pkt rp{};
        struct sockaddr_qrtr src{};
        socklen_t slen = sizeof(src);
        ssize_t n = recvfrom(fd, &rp, sizeof(rp), 0,
                             reinterpret_cast<struct sockaddr*>(&src), &slen);
        if (n < 0) break;
        if (n >= 20 && rp.cmd == QRTR_TYPE_NEW_SERVER) {
            if (rp.server.node == 0 && rp.server.port == 0 && rp.server.service == 0) break;
            count++;
            if (out.find(rp.server.service) == out.end()) {
                struct sockaddr_qrtr a{};
                a.sq_family = AF_QIPCRTR;
                a.sq_node = rp.server.node;
                a.sq_port = rp.server.port;
                out[rp.server.service] = a;
            }
        }
    }
    close(fd);
    return count;
}

bool QmiClient::init(int maxWaitSec) {
    shutdown();

    const uint32_t targetSvcs[] = {
        QMI_SVC_DMS, QMI_SVC_UIM, QMI_SVC_NAS, QMI_SVC_WMS,
        QMI_SVC_VOICE, QMI_SVC_WDS, QMI_SVC_WDA, QMI_SVC_DPM,
        QMI_SVC_IMSS, QMI_SVC_IMSA
    };
    std::map<uint32_t, struct sockaddr_qrtr> found;

    int coreReadySec = -1;
    for (int sec = 0; sec < maxWaitSec; ++sec) {
        found.clear();
        int total = lookupServices(found);
        bool haveCore = found.count(QMI_SVC_DMS) && found.count(QMI_SVC_UIM) &&
                        found.count(QMI_SVC_NAS) && found.count(QMI_SVC_WMS);
        bool haveIms = found.count(QMI_SVC_IMSS) && found.count(QMI_SVC_IMSA);
        if (haveCore && coreReadySec < 0) coreReadySec = sec;
        if (haveCore && (haveIms || (sec - coreReadySec) >= 5)) {
            ALOGI("QRTR lookup ready (%d total): DMS=%zu UIM=%zu NAS=%zu WMS=%zu VOICE=%zu WDS=%zu WDA=%zu DPM=%zu IMSS=%zu IMSA=%zu",
                  total, found.count(QMI_SVC_DMS), found.count(QMI_SVC_UIM),
                  found.count(QMI_SVC_NAS), found.count(QMI_SVC_WMS),
                  found.count(QMI_SVC_VOICE), found.count(QMI_SVC_WDS),
                  found.count(QMI_SVC_WDA), found.count(QMI_SVC_DPM),
                  found.count(QMI_SVC_IMSS), found.count(QMI_SVC_IMSA));
            break;
        }
        ALOGI("Waiting for MPSS QRTR services (%d/%ds, found=%d, core=%d, ims=%d)...",
              sec + 1, maxWaitSec, total, haveCore ? 1 : 0, haveIms ? 1 : 0);
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    if (!found.count(QMI_SVC_DMS)) {
        ALOGE("Timed out waiting for QMI DMS service");
        return false;
    }

    if (pipe2(wakePipe_, O_NONBLOCK | O_CLOEXEC) < 0) {
        ALOGE("pipe2 failed: %s", strerror(errno));
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        for (uint32_t svc : targetSvcs) {
            auto it = found.find(svc);
            if (it == found.end()) continue;
            int fd = socket(AF_QIPCRTR, SOCK_DGRAM, 0);
            if (fd < 0) {
                ALOGE("socket(AF_QIPCRTR) for svc %u failed: %s", svc, strerror(errno));
                continue;
            }
            int flags = fcntl(fd, F_GETFL, 0);
            if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            auto* ch = new ServiceChannel();
            ch->svc = svc;
            ch->fd = fd;
            ch->addr = it->second;
            channels_[svc] = ch;
            ALOGI("Opened QMI svc=%u node=%u port=%u fd=%d",
                  svc, ch->addr.sq_node, ch->addr.sq_port, fd);
        }
    }

    running_.store(true);
    indThread_ = std::thread(&QmiClient::indLoop, this);
    readerThread_ = std::thread(&QmiClient::readerLoop, this);
    return true;
}

void QmiClient::shutdown() {
    bool wasRunning = running_.exchange(false);
    if (wasRunning && wakePipe_[1] >= 0) {
        uint8_t b = 1;
        ssize_t ignored = write(wakePipe_[1], &b, 1);
        (void)ignored;
    }
    indCv_.notify_all();
    if (readerThread_.joinable()) readerThread_.join();
    if (indThread_.joinable()) indThread_.join();

    if (wakePipe_[0] >= 0) { close(wakePipe_[0]); wakePipe_[0] = -1; }
    if (wakePipe_[1] >= 0) { close(wakePipe_[1]); wakePipe_[1] = -1; }

    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        for (auto& kv : pending_) {
            std::lock_guard<std::mutex> plk(kv.second->mu);
            kv.second->done = false;
            kv.second->cv.notify_all();
        }
        pending_.clear();
    }

    std::lock_guard<std::mutex> lk(stateMu_);
    for (auto& kv : channels_) {
        if (kv.second->fd >= 0) close(kv.second->fd);
        delete kv.second;
    }
    channels_.clear();
}

bool QmiClient::hasService(uint32_t svc) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    return channels_.count(svc) > 0;
}

bool QmiClient::getServiceAddr(uint32_t svc, struct sockaddr_qrtr* out) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    auto it = channels_.find(svc);
    if (it == channels_.end()) return false;
    if (out) *out = it->second->addr;
    return true;
}

void QmiClient::setIndicationCallback(IndCallback cb) {
    std::lock_guard<std::mutex> lk(cbMu_);
    indCb_ = std::move(cb);
}

QmiResult QmiClient::sendRecv(uint32_t svc, uint16_t msgId,
                              const std::vector<uint8_t>& reqTlv,
                              int timeoutMs) {
    QmiResult result;
    ServiceChannel* ch = nullptr;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        auto it = channels_.find(svc);
        if (it == channels_.end()) return result;
        ch = it->second;
    }

    uint16_t txn = 0;
    std::vector<uint8_t> pkt(7 + reqTlv.size());
    pkt[0] = 0x00;  // QMI Request
    wrU16(pkt.data() + 3, msgId);
    wrU16(pkt.data() + 5, static_cast<uint16_t>(reqTlv.size()));
    if (!reqTlv.empty()) memcpy(pkt.data() + 7, reqTlv.data(), reqTlv.size());

    auto pending = std::make_shared<PendingTxn>();
    uint64_t key = 0;

    {
        std::lock_guard<std::mutex> tlk(ch->txMu);
        txn = ch->nextTxn++;
        if (ch->nextTxn == 0) ch->nextTxn = 1;
        wrU16(pkt.data() + 1, txn);
        key = txnKey(svc, txn);

        {
            std::lock_guard<std::mutex> plk(pendingMu_);
            pending_[key] = pending;
        }

        ssize_t n = sendto(ch->fd, pkt.data(), pkt.size(), 0,
                           reinterpret_cast<struct sockaddr*>(&ch->addr), sizeof(ch->addr));
        if (n < 0) {
            ALOGE("QMI sendto svc=%u msg=0x%04x failed: %s", svc, msgId, strerror(errno));
            std::lock_guard<std::mutex> plk(pendingMu_);
            pending_.erase(key);
            return result;
        }
    }

    std::unique_lock<std::mutex> ulk(pending->mu);
    bool signaled = pending->cv.wait_for(ulk, std::chrono::milliseconds(timeoutMs),
                                         [&] { return pending->done || !running_.load(); });
    {
        std::lock_guard<std::mutex> plk(pendingMu_);
        pending_.erase(key);
    }

    if (!signaled || !pending->done) {
        ALOGW("QMI timeout svc=%u msg=0x%04x txn=%u", svc, msgId, txn);
        return result;
    }

    result.transportOk = true;
    result.tlvPayload = std::move(pending->tlvPayload);
    auto tlvs = parseTlvs(result.tlvPayload.data(), result.tlvPayload.size());
    parseResultTlv(tlvs, &result.res, &result.err);
    return result;
}

void QmiClient::readerLoop() {
    std::vector<struct pollfd> pfds;
    std::vector<uint32_t> svcMap;

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        pfds.push_back(pollfd{wakePipe_[0], POLLIN, 0});
        svcMap.push_back(0xFFFFFFFFu);
        for (const auto& kv : channels_) {
            pfds.push_back(pollfd{kv.second->fd, POLLIN, 0});
            svcMap.push_back(kv.first);
        }
    }

    uint8_t buf[4096];
    while (running_.load()) {
        int rc = poll(pfds.data(), pfds.size(), 1000);
        if (rc <= 0) continue;
        if (pfds[0].revents & POLLIN) break;

        for (size_t i = 1; i < pfds.size(); ++i) {
            if (!(pfds[i].revents & POLLIN)) continue;
            for (;;) {
                struct sockaddr_qrtr src{};
                socklen_t slen = sizeof(src);
                ssize_t n = recvfrom(pfds[i].fd, buf, sizeof(buf), 0,
                                     reinterpret_cast<struct sockaddr*>(&src), &slen);
                if (n <= 0) break;
                handlePacket(svcMap[i], buf, static_cast<size_t>(n));
            }
        }
    }
}

void QmiClient::handlePacket(uint32_t svc, const uint8_t* data, size_t len) {
    if (len < 7) return;
    uint8_t ctrl = data[0];
    uint16_t txn = rdU16(data + 1);
    uint16_t msgId = rdU16(data + 3);
    uint16_t tlvLen = rdU16(data + 5);
    if (7u + tlvLen > len) return;

    if (ctrl == 0x02) {  // Response
        std::shared_ptr<PendingTxn> p;
        {
            std::lock_guard<std::mutex> plk(pendingMu_);
            auto it = pending_.find(txnKey(svc, txn));
            if (it != pending_.end()) p = it->second;
        }
        if (p) {
            std::lock_guard<std::mutex> ulk(p->mu);
            p->tlvPayload.assign(data + 7, data + 7 + tlvLen);
            p->done = true;
            p->cv.notify_one();
        }
    } else if (ctrl == 0x04) {  // Indication: enqueue for dedicated indThread_ (avoid readerLoop self-deadlock!)
        std::lock_guard<std::mutex> ilk(indMu_);
        indQueue_.push_back(IndEvent{svc, msgId, std::vector<uint8_t>(data + 7, data + 7 + tlvLen)});
        indCv_.notify_one();
    }
}

void QmiClient::indLoop() {
    while (running_.load()) {
        IndEvent ev;
        {
            std::unique_lock<std::mutex> ilk(indMu_);
            indCv_.wait(ilk, [&] { return !indQueue_.empty() || !running_.load(); });
            if (!running_.load()) break;
            ev = std::move(indQueue_.front());
            indQueue_.pop_front();
        }
        IndCallback cb;
        {
            std::lock_guard<std::mutex> lk(cbMu_);
            cb = indCb_;
        }
        if (cb) cb(ev.svc, ev.msgId, ev.payload);
    }
}

void QmiClient::registerIndications() {
    if (hasService(QMI_SVC_DMS)) {
        // DMS_SET_EVENT_REPORT (0x0001): TLV 0x14 operating mode reporting=1
        TlvWriter w;
        w.addU8(0x14, 1);
        auto r = sendRecv(QMI_SVC_DMS, 0x0001, w.bytes(), 2000);
        ALOGI("DMS_SET_EVENT_REPORT: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
    }
    if (hasService(QMI_SVC_UIM)) {
        // UIM_EVENT_REG (0x002E): TLV 0x01 event_mask uint32 bit0 = card status
        TlvWriter w;
        w.addU32(0x01, 0x00000001u);
        auto r = sendRecv(QMI_SVC_UIM, 0x002E, w.bytes(), 2000);
        ALOGI("UIM_EVENT_REG: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
    }
    if (hasService(QMI_SVC_NAS)) {
        // NAS_INDICATION_REGISTER (0x0003) per libqmi qmi-service-nas.json:
        //   0x10 system_selection_preference
        //   0x13 serving_system_events
        //   0x15 subscription_info
        //   0x18 system_info
        //   0x19 signal_info
        TlvWriter w;
        w.addU8(0x10, 1);
        w.addU8(0x13, 1);
        w.addU8(0x15, 1);
        w.addU8(0x18, 1);
        w.addU8(0x19, 1);
        auto r = sendRecv(QMI_SVC_NAS, 0x0003, w.bytes(), 2000);
        ALOGI("NAS_INDICATION_REGISTER: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
    }
    if (hasService(QMI_SVC_WMS)) {
        // WMS_SET_PRIMARY_CLIENT (0x0045): TLV 0x01 primary_client = 1
        {
            TlvWriter w;
            w.addU8(0x01, 1);
            auto r = sendRecv(QMI_SVC_WMS, 0x0045, w.bytes(), 2000);
            __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
                "WMS_SET_PRIMARY_CLIENT: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
        }
        // WMS_SET_EVENT_REPORT (0x0001): TLV 0x10 mt_msg=1, TLV 0x14 sms_on_ims=1
        {
            TlvWriter w;
            w.addU8(0x10, 1);
            w.addU8(0x14, 1);
            auto r = sendRecv(QMI_SVC_WMS, 0x0001, w.bytes(), 2000);
            __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
                "WMS_SET_EVENT_REPORT(10=1,14=1): ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
        }
        // WMS_INDICATOR_REG (0x0047): TLV 0x10 transport_nw_reg_info = 1
        {
            TlvWriter w;
            w.addU8(0x10, 1);
            auto r = sendRecv(QMI_SVC_WMS, 0x0047, w.bytes(), 2000);
            __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
                "WMS_INDICATOR_REG: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
        }
        // WMS_SET_DOMAIN_PREF (0x0041): TLV 0x01 = 0x03 (PS_PREFERRED)
        {
            TlvWriter w;
            w.addU8(0x01, 0x03);
            auto r = sendRecv(QMI_SVC_WMS, 0x0041, w.bytes(), 2000);
            __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
                "WMS_SET_DOMAIN_PREF(PS_PREF): ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
        }
    }
    if (hasService(QMI_SVC_VOICE)) {
        // VOICE_INDICATION_REGISTER (0x0003): call events
        TlvWriter w;
        w.addU8(0x10, 1);
        auto r = sendRecv(QMI_SVC_VOICE, 0x0003, w.bytes(), 2000);
        ALOGI("VOICE_INDICATION_REGISTER: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
    }
    if (hasService(QMI_SVC_IMSA)) {
        // IMSA_INDICATION_REGISTER (0x0022): reg status (0x10) + service status (0x11)
        TlvWriter w;
        w.addU8(0x10, 1);
        w.addU8(0x11, 1);
        auto r = sendRecv(QMI_SVC_IMSA, 0x0022, w.bytes(), 2000);
        ALOGI("IMSA_INDICATION_REGISTER: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
    }
}

}  // namespace g0345d::radio
