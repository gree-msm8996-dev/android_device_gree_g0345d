#include "ImsDcmManager.h"
#include "RadioHal.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

namespace g0345d::radio {

namespace {

constexpr uint32_t kImsdcmService = 770;
constexpr uint16_t kImsdcmVersion = 1;
constexpr uint16_t kImsdcmInstance = 0;
constexpr char kIpcAbstractName[] = "g0345d_ims";

constexpr uint16_t kMsgStartConn = 0x0020;
constexpr uint16_t kMsgStopConn = 0x0021;

constexpr uint32_t kIpaEpTypeEmbedded = 4;
constexpr uint32_t kIpaIfaceId = 1;
constexpr uint8_t kImsBaseMuxId = 4;  // keeps mux 1..3 free for Android internet PDNs

static inline uint16_t rdU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
static inline void wrU16Le(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}
static inline void wrU32Le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

static void addResultTlv(TlvWriter& w, uint16_t res, uint16_t err) {
    uint8_t b[4];
    wrU16Le(b, res);
    wrU16Le(b + 2, err);
    w.addBytes(0x02, b, 4);
}

static std::string fmtIp4Le(uint32_t vLe) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
             (vLe >> 24) & 0xFF, (vLe >> 16) & 0xFF, (vLe >> 8) & 0xFF, vLe & 0xFF);
    return buf;
}

static int sendRawQmi(int fd, const struct sockaddr_qrtr& peer, uint8_t ctrl,
                      uint16_t txn, uint16_t msgId, const std::vector<uint8_t>& tlvs) {
    std::vector<uint8_t> pkt(7 + tlvs.size());
    pkt[0] = ctrl;
    wrU16Le(pkt.data() + 1, txn);
    wrU16Le(pkt.data() + 3, msgId);
    wrU16Le(pkt.data() + 5, static_cast<uint16_t>(tlvs.size()));
    if (!tlvs.empty()) memcpy(pkt.data() + 7, tlvs.data(), tlvs.size());
    ssize_t n = sendto(fd, pkt.data(), pkt.size(), 0,
                       reinterpret_cast<const struct sockaddr*>(&peer), sizeof(peer));
    if (n < 0) {
        RLOGW("IMSDCM sendto msg=0x%04x failed: %s", msgId, strerror(errno));
        return -1;
    }
    return static_cast<int>(n);
}

static QmiResult wdsTxRx(int fd, const struct sockaddr_qrtr& addr, uint16_t txn,
                         uint16_t msgId, const std::vector<uint8_t>& reqTlv) {
    QmiResult res;
    if (sendRawQmi(fd, addr, 0x00, txn, msgId, reqTlv) < 0) return res;
    uint8_t rx[4096];
    for (int i = 0; i < 24; ++i) {
        struct sockaddr_qrtr src{};
        socklen_t slen = sizeof(src);
        ssize_t n = recvfrom(fd, rx, sizeof(rx), 0,
                             reinterpret_cast<struct sockaddr*>(&src), &slen);
        if (n < 0) {
            RLOGW("IMSDCM WDS recvfrom msg=0x%04x failed: %s", msgId, strerror(errno));
            return res;
        }
        if (n >= 7 && rx[0] == 0x02 && rdU16Le(rx + 1) == txn && rdU16Le(rx + 3) == msgId) {
            uint16_t tl = rdU16Le(rx + 5);
            if (7u + tl <= static_cast<size_t>(n)) {
                res.transportOk = true;
                res.tlvPayload.assign(rx + 7, rx + 7 + tl);
                auto tlvs = parseTlvs(res.tlvPayload.data(), res.tlvPayload.size());
                parseResultTlv(tlvs, &res.res, &res.err);
                return res;
            }
        }
    }
    return res;
}

static const char* regName(uint32_t v) {
    switch (v) {
        case 0: return "NOT_REG";
        case 1: return "REGISTERING";
        case 2: return "REGISTERED";
        case 3: return "LIMITED";
        default: return "UNK";
    }
}

static const char* svcName(uint32_t v) {
    switch (v) {
        case 0: return "UNAVAIL";
        case 1: return "LIMITED";
        case 2: return "AVAIL";
        default: return "UNK";
    }
}

}  // namespace

ImsDcmManager::ImsDcmManager(QmiClient& qmi, EnsureDataPortFn ensureDataPort)
    : qmi_(qmi), ensureDataPort_(std::move(ensureDataPort)) {}

ImsDcmManager::~ImsDcmManager() {
    stop();
}

void ImsDcmManager::start() {
    if (running_.exchange(true)) return;
    if (!qmi_.hasService(QMI_SVC_IMSS) || !qmi_.hasService(QMI_SVC_IMSA)) {
        RLOGW("ImsDcmManager: IMSS/IMSA service missing; VoLTE disabled");
        running_.store(false);
        return;
    }

    int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        RLOGE("ImsDcmManager: socket(AF_QIPCRTR) failed: %s", strerror(errno));
        running_.store(false);
        return;
    }

    struct sockaddr_qrtr local{};
    socklen_t llen = sizeof(local);
    if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&local), &llen) < 0 || local.sq_port == 0) {
        struct sockaddr_qrtr bindAddr{};
        bindAddr.sq_family = AF_QIPCRTR;
        bind(fd, reinterpret_cast<struct sockaddr*>(&bindAddr), sizeof(bindAddr));
        llen = sizeof(local);
        getsockname(fd, reinterpret_cast<struct sockaddr*>(&local), &llen);
    }

    struct sockaddr_qrtr ctrl{};
    ctrl.sq_family = AF_QIPCRTR;
    ctrl.sq_node = local.sq_node;
    ctrl.sq_port = QRTR_PORT_CTRL;

    struct qrtr_ctrl_pkt pkt{};
    pkt.cmd = QRTR_TYPE_NEW_SERVER;
    pkt.server.service = kImsdcmService;
    pkt.server.instance = (static_cast<uint32_t>(kImsdcmInstance) << 8) | kImsdcmVersion;

    if (sendto(fd, &pkt, sizeof(pkt), 0,
               reinterpret_cast<struct sockaddr*>(&ctrl), sizeof(ctrl)) < 0) {
        RLOGE("ImsDcmManager: QRTR_TYPE_NEW_SERVER(770,1,0) failed: %s", strerror(errno));
        close(fd);
        running_.store(false);
        return;
    }

    imsdFd_ = fd;
    RLOGI("ImsDcmManager: published QMI_IMSDCM svc=%u v=%u i=%u (node=%u port=%u)",
          kImsdcmService, kImsdcmVersion, kImsdcmInstance, local.sq_node, local.sq_port);

    // Start IPC and server loops before enabling VoLTE provisioning so clients & MPSS connect cleanly.
    ipcThread_ = std::thread(&ImsDcmManager::ipcServerLoop, this);
    serverThread_ = std::thread(&ImsDcmManager::serverLoop, this);
    enableVoLteProvisioning();
    queryInitialImsaStatus();
}

void ImsDcmManager::stop() {
    if (!running_.exchange(false)) return;
    if (ipcThread_.joinable()) ipcThread_.join();
    if (serverThread_.joinable()) serverThread_.join();
    {
        std::lock_guard<std::mutex> lk(ipcClientsMu_);
        for (int cfd : ipcClients_) {
            close(cfd);
        }
        ipcClients_.clear();
    }
    if (ipcListenFd_ >= 0) {
        close(ipcListenFd_);
        ipcListenFd_ = -1;
    }
    {
        std::lock_guard<std::mutex> lk(pdnMu_);
        for (auto& p : pdns_) {
            if (p.used) stopWdsPdnLocked(p);
        }
    }
    if (imsdFd_ >= 0) {
        close(imsdFd_);
        imsdFd_ = -1;
    }
}

void ImsDcmManager::enableVoLteProvisioning() {
    bool enabled = volteUserEnabled_.load();
    // MSM8996 QMI_IMSS(18) v01 SET_CLIENT_PROVISIONING_CONFIG (0x0053)
    TlvWriter w;
    w.addU8(0x10, 1);                 // enable_client_provisioning
    w.addU8(0x11, enabled ? 1 : 0);   // enable_volte
    auto r = qmi_.sendRecv(QMI_SVC_IMSS, 0x0053, w.bytes(), 4000);
    RLOGI("IMSS_SET_CLIENT_PROVISIONING_CONFIG(prov=1 volte=%d): ok=%d res=%u err=%u",
          enabled ? 1 : 0, r.transportOk, r.res, r.err);
}

void ImsDcmManager::setVoLteEnabled(bool enabled) {
    volteUserEnabled_.store(enabled);
    TlvWriter w;
    w.addU8(0x10, 1);                 // enable_client_provisioning
    w.addU8(0x11, enabled ? 1 : 0);   // enable_volte
    auto r = qmi_.sendRecv(QMI_SVC_IMSS, 0x0053, w.bytes(), 4000);
    RLOGI("IMSS_SET_CLIENT_PROVISIONING_CONFIG(prov=1 volte=%d): ok=%d res=%u err=%u",
          enabled ? 1 : 0, r.transportOk, r.res, r.err);
    broadcastIpcState();
}

std::string ImsDcmManager::formatIpcStateLine() const {
    char buf[128];
    snprintf(buf, sizeof(buf), "STATE reg=%u voip=%u sms=%u enabled=%d\n",
             imsRegStatus_.load(), voipStatus_.load(), smsStatus_.load(),
             volteUserEnabled_.load() ? 1 : 0);
    return buf;
}

void ImsDcmManager::broadcastIpcState() {
    std::string line = formatIpcStateLine();
    std::lock_guard<std::mutex> lk(ipcClientsMu_);
    auto it = ipcClients_.begin();
    while (it != ipcClients_.end()) {
        ssize_t n = send(*it, line.data(), line.size(), MSG_NOSIGNAL);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            close(*it);
            it = ipcClients_.erase(it);
        } else {
            ++it;
        }
    }
}

void ImsDcmManager::queryInitialImsaStatus() {
    auto rr = qmi_.sendRecv(QMI_SVC_IMSA, 0x0020, {}, 3000);
    if (rr.ok()) {
        auto tlvs = parseTlvs(rr.tlvPayload.data(), rr.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 4) {
            imsRegStatus_.store(t->u32());
        }
    }
    auto rs = qmi_.sendRecv(QMI_SVC_IMSA, 0x0021, {}, 3000);
    if (rs.ok()) {
        auto tlvs = parseTlvs(rs.tlvPayload.data(), rs.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 4) smsStatus_.store(t->u32());
        if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 4) voipStatus_.store(t->u32());
    }
    logImsaState("init");
    broadcastIpcState();
}

void ImsDcmManager::handleImsaIndication(uint16_t msgId, const std::vector<uint8_t>& payload) {
    auto tlvs = parseTlvs(payload.data(), payload.size());
    if (msgId == 0x0023) {
        if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 4) {
            imsRegStatus_.store(t->u32());
            logImsaState("reg-ind");
            broadcastIpcState();
        }
    } else if (msgId == 0x0024) {
        bool changed = false;
        if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 4) {
            smsStatus_.store(t->u32());
            changed = true;
        }
        if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 4) {
            voipStatus_.store(t->u32());
            changed = true;
        }
        if (changed) {
            logImsaState("svc-ind");
            broadcastIpcState();
        }
    }
}

void ImsDcmManager::ipcServerLoop() {
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
        RLOGE("ImsDcmManager: ipc socket(AF_UNIX) failed: %s", strerror(errno));
        return;
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const size_t nameLen = sizeof(kIpcAbstractName) - 1;
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, kIpcAbstractName, nameLen);
    const socklen_t addrLen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + nameLen);

    if (bind(lfd, reinterpret_cast<struct sockaddr*>(&addr), addrLen) < 0) {
        RLOGE("ImsDcmManager: ipc bind(@%s) failed: %s", kIpcAbstractName, strerror(errno));
        close(lfd);
        return;
    }
    if (listen(lfd, 4) < 0) {
        RLOGE("ImsDcmManager: ipc listen(@%s) failed: %s", kIpcAbstractName, strerror(errno));
        close(lfd);
        return;
    }

    ipcListenFd_ = lfd;
    RLOGI("ImsDcmManager: IPC listening on @%s", kIpcAbstractName);

    std::vector<pollfd> pfds;
    std::vector<int> clientSnapshot;
    char rxBuf[512];

    while (running_.load()) {
        pfds.clear();
        clientSnapshot.clear();
        pfds.push_back({.fd = lfd, .events = POLLIN, .revents = 0});
        {
            std::lock_guard<std::mutex> lk(ipcClientsMu_);
            for (int cfd : ipcClients_) {
                pfds.push_back({.fd = cfd, .events = POLLIN, .revents = 0});
                clientSnapshot.push_back(cfd);
            }
        }

        int rc = poll(pfds.data(), pfds.size(), 500);
        if (rc <= 0) continue;

        if (pfds[0].revents & POLLIN) {
            int cfd = accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd >= 0) {
                {
                    std::lock_guard<std::mutex> lk(ipcClientsMu_);
                    ipcClients_.push_back(cfd);
                }
                std::string initLine = formatIpcStateLine();
                send(cfd, initLine.data(), initLine.size(), MSG_NOSIGNAL);
                RLOGI("ImsDcmManager: IPC client connected fd=%d", cfd);
            }
        }

        for (size_t i = 0; i < clientSnapshot.size(); ++i) {
            short re = pfds[i + 1].revents;
            if (!re) continue;
            int cfd = clientSnapshot[i];
            if (re & (POLLHUP | POLLERR | POLLNVAL)) {
                std::lock_guard<std::mutex> lk(ipcClientsMu_);
                for (auto it = ipcClients_.begin(); it != ipcClients_.end(); ++it) {
                    if (*it == cfd) {
                        close(cfd);
                        ipcClients_.erase(it);
                        break;
                    }
                }
                continue;
            }
            if (re & POLLIN) {
                ssize_t n = recv(cfd, rxBuf, sizeof(rxBuf) - 1, 0);
                if (n <= 0) {
                    std::lock_guard<std::mutex> lk(ipcClientsMu_);
                    for (auto it = ipcClients_.begin(); it != ipcClients_.end(); ++it) {
                        if (*it == cfd) {
                            close(cfd);
                            ipcClients_.erase(it);
                            break;
                        }
                    }
                    continue;
                }
                rxBuf[n] = '\0';
                // Parse line-delimited commands.
                char* save = nullptr;
                for (char* tok = strtok_r(rxBuf, "\r\n", &save); tok != nullptr;
                     tok = strtok_r(nullptr, "\r\n", &save)) {
                    if (strcmp(tok, "GET") == 0) {
                        std::string line = formatIpcStateLine();
                        send(cfd, line.data(), line.size(), MSG_NOSIGNAL);
                    } else if (strcmp(tok, "SET_VOLTE 1") == 0) {
                        RLOGI("ImsDcmManager: IPC cmd SET_VOLTE 1");
                        setVoLteEnabled(true);
                        std::string resp = "OK\n" + formatIpcStateLine();
                        send(cfd, resp.data(), resp.size(), MSG_NOSIGNAL);
                    } else if (strcmp(tok, "SET_VOLTE 0") == 0) {
                        RLOGI("ImsDcmManager: IPC cmd SET_VOLTE 0");
                        setVoLteEnabled(false);
                        std::string resp = "OK\n" + formatIpcStateLine();
                        send(cfd, resp.data(), resp.size(), MSG_NOSIGNAL);
                    } else {
                        RLOGW("ImsDcmManager: unknown IPC cmd '%s'", tok);
                    }
                }
            }
        }
    }
}

void ImsDcmManager::logImsaState(const char* src) {
    uint32_t reg = imsRegStatus_.load();
    uint32_t voip = voipStatus_.load();
    uint32_t sms = smsStatus_.load();
    RLOGI("IMSA(%s): reg=%u(%s) voip=%u(%s) sms=%u(%s)",
          src, reg, regName(reg), voip, svcName(voip), sms, svcName(sms));
}

bool ImsDcmManager::startWdsPdn(const std::string& apn, uint8_t muxId, uint8_t ipFam, ActivePdn& pdn) {
    struct sockaddr_qrtr wdsAddr{};
    if (!qmi_.getServiceAddr(QMI_SVC_WDS, &wdsAddr)) {
        RLOGE("ImsDcmManager: QMI WDS not available");
        return false;
    }

    if (ensureDataPort_ && !ensureDataPort_()) {
        RLOGE("ImsDcmManager: ensureDataPort failed");
        return false;
    }

    int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct timeval tv{ .tv_sec = 12, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    uint16_t txn = 1;
    uint8_t ep[8] = {
        static_cast<uint8_t>(kIpaEpTypeEmbedded), 0, 0, 0,
        static_cast<uint8_t>(kIpaIfaceId), 0, 0, 0,
    };

    // WDS_BIND_MUX_DATA_PORT (0x00A2)
    {
        TlvWriter w;
        w.addBytes(0x10, ep, sizeof(ep));
        w.addU8(0x11, muxId);
        auto r = wdsTxRx(fd, wdsAddr, txn++, 0x00A2, w.bytes());
        RLOGI("IMSDCM WDS_BIND_MUX(mux=%u): ok=%d res=%u err=%u",
              muxId, r.transportOk, r.res, r.err);
        if (!r.ok()) {
            close(fd);
            return false;
        }
    }

    // WDS_SET_CLIENT_IP_FAMILY_PREF (0x004D)
    {
        TlvWriter w;
        w.addU8(0x01, ipFam);
        wdsTxRx(fd, wdsAddr, txn++, 0x004D, w.bytes());
    }

    // WDS_START_NETWORK_INTERFACE (0x0020)
    uint32_t handle = 0;
    {
        TlvWriter w;
        if (!apn.empty()) {
            w.addBytes(0x14, reinterpret_cast<const uint8_t*>(apn.data()), apn.size());
        }
        w.addU8(0x19, ipFam);
        auto r = wdsTxRx(fd, wdsAddr, txn++, 0x0020, w.bytes());
        if (!r.ok()) {
            RLOGW("IMSDCM WDS_START(apn='%s' fam=%u) failed: ok=%d res=%u err=%u",
                  apn.c_str(), ipFam, r.transportOk, r.res, r.err);
            close(fd);
            return false;
        }
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 4) handle = t->u32();
    }
    if (handle == 0) {
        close(fd);
        return false;
    }

    // WDS_GET_CURRENT_SETTINGS (0x002D)
    std::string addrStr;
    uint32_t afImsd = (ipFam == 6) ? 1 : 0;
    {
        TlvWriter w;
        w.addU32(0x10, 0x0003FFFFu);
        auto r = wdsTxRx(fd, wdsAddr, txn++, 0x002D, w.bytes());
        if (r.ok()) {
            auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
            if (ipFam == 6) {
                if (const TlvView* t = findTlv(tlvs, 0x25); t && t->len >= 16) {
                    char buf[INET6_ADDRSTRLEN]{};
                    if (inet_ntop(AF_INET6, t->data, buf, sizeof(buf))) {
                        addrStr = buf;
                    }
                }
            } else {
                if (const TlvView* t = findTlv(tlvs, 0x1E); t && t->len >= 4) {
                    addrStr = fmtIp4Le(t->u32());
                }
            }
        }
    }

    if (addrStr.empty()) {
        RLOGW("IMSDCM WDS_GET_CURRENT_SETTINGS missing IP (apn='%s' fam=%u)", apn.c_str(), ipFam);
        TlvWriter sw;
        sw.addU32(0x01, handle);
        wdsTxRx(fd, wdsAddr, txn++, 0x0021, sw.bytes());
        close(fd);
        return false;
    }

    pdn.wdsFd = fd;
    pdn.wdsTxn = txn;
    pdn.pktHandle = handle;
    pdn.afImsd = afImsd;
    pdn.addrStr = addrStr;
    pdn.used = true;
    RLOGI("IMSDCM PDN UP: apn='%s' mux=%u handle=0x%x af=%u addr=%s",
          apn.c_str(), muxId, handle, afImsd, addrStr.c_str());
    return true;
}

void ImsDcmManager::stopWdsPdnLocked(ActivePdn& pdn) {
    struct sockaddr_qrtr wdsAddr{};
    if (pdn.wdsFd >= 0 && pdn.pktHandle != 0 && qmi_.getServiceAddr(QMI_SVC_WDS, &wdsAddr)) {
        TlvWriter sw;
        sw.addU32(0x01, pdn.pktHandle);
        wdsTxRx(pdn.wdsFd, wdsAddr, pdn.wdsTxn++, 0x0021, sw.bytes());
        RLOGI("IMSDCM PDN STOPPED: local=%u handle=0x%x", pdn.localId, pdn.pktHandle);
    }
    if (pdn.wdsFd >= 0) close(pdn.wdsFd);
    pdn = ActivePdn{};
}

void ImsDcmManager::serverLoop() {
    uint8_t rx[4096];
    while (running_.load()) {
        struct pollfd pfd{ .fd = imsdFd_, .events = POLLIN, .revents = 0 };
        int rc = poll(&pfd, 1, 500);
        if (rc <= 0 || !(pfd.revents & POLLIN)) continue;

        struct sockaddr_qrtr peer{};
        socklen_t slen = sizeof(peer);
        ssize_t n = recvfrom(imsdFd_, rx, sizeof(rx), 0,
                             reinterpret_cast<struct sockaddr*>(&peer), &slen);
        if (n < 7) continue;

        uint8_t ctrl = rx[0];
        uint16_t txn = rdU16Le(rx + 1);
        uint16_t msgId = rdU16Le(rx + 3);
        uint16_t tlvLen = rdU16Le(rx + 5);
        if (7u + tlvLen > static_cast<size_t>(n)) continue;
        if (ctrl != 0x00) continue;  // only handle requests

        auto tlvs = parseTlvs(rx + 7, tlvLen);

        if (msgId == kMsgStartConn) {
            std::string apn = "ims";
            uint32_t reqAf = 1;  // default IPv6
            uint32_t origConn = 0;
            uint32_t sub = 0;

            if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 1) {
                uint8_t alen = t->u8(0);
                if (1u + alen <= t->len && alen > 0) {
                    apn.assign(reinterpret_cast<const char*>(t->data + 1), alen);
                    if (1u + alen + 12 <= t->len) {
                        reqAf = t->u32(1u + alen + 8);
                    }
                }
            }
            if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 4) origConn = t->u32();
            if (const TlvView* t = findTlv(tlvs, 0x13); t && t->len >= 4) sub = t->u32();
            else if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 4) sub = t->u32();

            RLOGI("IMSDCM START_CONN: apn='%s' req_af=%u orig_conn=%u sub=%u",
                  apn.c_str(), reqAf, origConn, sub);

            int slot = -1;
            {
                std::lock_guard<std::mutex> lk(pdnMu_);
                for (int i = 0; i < 4; ++i) {
                    if (!pdns_[i].used) { slot = i; break; }
                }
            }
            if (slot < 0) {
                TlvWriter rw;
                addResultTlv(rw, 1, 1);
                sendRawQmi(imsdFd_, peer, 0x02, txn, kMsgStartConn, rw.bytes());
                continue;
            }

            uint8_t localId = static_cast<uint8_t>(slot);
            {
                TlvWriter rw;
                addResultTlv(rw, 0, 0);
                rw.addU8(0x10, localId);
                rw.addU32(0x11, origConn);
                rw.addU32(0x12, sub);
                sendRawQmi(imsdFd_, peer, 0x02, txn, kMsgStartConn, rw.bytes());
            }

            ActivePdn pdn;
            pdn.localId = localId;
            pdn.origConnId = origConn;
            pdn.subId = sub;
            uint8_t muxId = static_cast<uint8_t>(kImsBaseMuxId + localId);
            uint8_t prefFam = (reqAf == 1) ? 6 : 4;
            uint8_t altFam = (prefFam == 6) ? 4 : 6;
            bool ok = startWdsPdn(apn, muxId, prefFam, pdn);
            if (!ok) ok = startWdsPdn(apn, muxId, altFam, pdn);

            if (ok) {
                std::lock_guard<std::mutex> lk(pdnMu_);
                pdns_[slot] = pdn;
            }

            TlvWriter iw;
            addResultTlv(iw, 0, ok ? 0 : 13);
            iw.addU8(0x01, localId);
            iw.addU32(0x10, origConn);
            if (ok) {
                std::vector<uint8_t> ab(5 + pdn.addrStr.size());
                wrU32Le(ab.data(), pdn.afImsd);
                ab[4] = static_cast<uint8_t>(pdn.addrStr.size());
                memcpy(ab.data() + 5, pdn.addrStr.data(), pdn.addrStr.size());
                iw.addRaw(0x11, ab);
            }
            iw.addU32(0x12, sub);
            sendRawQmi(imsdFd_, peer, 0x04, indTxn_++, kMsgStartConn, iw.bytes());
            RLOGI("IMSDCM sent connection_changed_ind: ok=%d local=%u addr=%s",
                  ok ? 1 : 0, localId, ok ? pdn.addrStr.c_str() : "<none>");
        } else if (msgId == kMsgStopConn) {
            uint8_t lid = 0xFF;
            uint32_t echo = 0;
            if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 1) lid = t->u8();
            if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 4) echo = t->u32();
            if (lid < 4) {
                std::lock_guard<std::mutex> lk(pdnMu_);
                if (pdns_[lid].used) stopWdsPdnLocked(pdns_[lid]);
            }
            TlvWriter rw;
            addResultTlv(rw, 0, 0);
            rw.addU8(0x10, 0xFA);
            rw.addU32(0x11, echo);
            sendRawQmi(imsdFd_, peer, 0x02, txn, kMsgStopConn, rw.bytes());
        } else {
            RLOGI("IMSDCM no-op reply for msg=0x%04x", msgId);
            TlvWriter rw;
            addResultTlv(rw, 0, 0);
            sendRawQmi(imsdFd_, peer, 0x02, txn, msgId, rw.bytes());
        }
    }
}

}  // namespace g0345d::radio
