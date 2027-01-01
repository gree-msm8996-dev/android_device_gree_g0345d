#include "ImsDcmManager.h"
#include "RadioHal.h"

#include <aidl/android/hardware/radio/data/DataCallFailCause.h>
#include <aidl/android/hardware/radio/data/PdpProtocolType.h>
#include <aidl/android/hardware/radio/data/SetupDataCallResult.h>
#include <aidl/android/hardware/radio/data/SlicingConfig.h>
#include <aidl/android/hardware/radio/messaging/SendSmsResult.h>
#include <aidl/android/hardware/radio/voice/Call.h>
#include <aidl/android/hardware/radio/voice/ClipStatus.h>
#include <aidl/android/hardware/radio/voice/LastCallFailCause.h>
#include <aidl/android/hardware/radio/voice/LastCallFailCauseInfo.h>
#include <aidl/android/hardware/radio/voice/TtyMode.h>

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <map>
#include <net/if.h>
#include <netinet/in.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#ifndef AF_QIPCRTR
#define AF_QIPCRTR 42
#endif

#ifndef RMNET_FLAGS_INGRESS_DEAGGREGATION
#define RMNET_FLAGS_INGRESS_DEAGGREGATION (1U << 0)
#define RMNET_FLAGS_INGRESS_MAP_COMMANDS  (1U << 1)
#define RMNET_FLAGS_INGRESS_MAP_CKSUMV4   (1U << 2)
#define RMNET_FLAGS_EGRESS_MAP_CKSUMV4    (1U << 3)
#endif

#ifndef IFLA_RMNET_MUX_ID
#define IFLA_RMNET_MUX_ID 1
#define IFLA_RMNET_FLAGS  2
struct g0345d_ifla_rmnet_flags {
    uint32_t flags;
    uint32_t mask;
};
#else
using g0345d_ifla_rmnet_flags = struct ifla_rmnet_flags;
#endif

namespace g0345d::radio {

using ::aidl::android::hardware::radio::AccessNetwork;
using ::aidl::android::hardware::radio::data::DataCallFailCause;
using ::aidl::android::hardware::radio::data::DataProfileInfo;
using ::aidl::android::hardware::radio::data::DataRequestReason;
using ::aidl::android::hardware::radio::data::DataThrottlingAction;
using ::aidl::android::hardware::radio::data::IRadioDataIndication;
using ::aidl::android::hardware::radio::data::IRadioDataResponse;
using ::aidl::android::hardware::radio::data::KeepaliveRequest;
using ::aidl::android::hardware::radio::data::KeepaliveStatus;
using ::aidl::android::hardware::radio::data::LinkAddress;
using ::aidl::android::hardware::radio::data::PdpProtocolType;
using ::aidl::android::hardware::radio::data::SetupDataCallResult;
using ::aidl::android::hardware::radio::data::SliceInfo;
using ::aidl::android::hardware::radio::data::SlicingConfig;
using ::aidl::android::hardware::radio::messaging::CdmaBroadcastSmsConfigInfo;
using ::aidl::android::hardware::radio::messaging::CdmaSmsAck;
using ::aidl::android::hardware::radio::messaging::CdmaSmsMessage;
using ::aidl::android::hardware::radio::messaging::CdmaSmsWriteArgs;
using ::aidl::android::hardware::radio::messaging::GsmBroadcastSmsConfigInfo;
using ::aidl::android::hardware::radio::messaging::GsmSmsMessage;
using ::aidl::android::hardware::radio::messaging::ImsSmsMessage;
using ::aidl::android::hardware::radio::messaging::IRadioMessagingIndication;
using ::aidl::android::hardware::radio::messaging::IRadioMessagingResponse;
using ::aidl::android::hardware::radio::messaging::SendSmsResult;
using ::aidl::android::hardware::radio::messaging::SmsAcknowledgeFailCause;
using ::aidl::android::hardware::radio::messaging::SmsWriteArgs;
using ::aidl::android::hardware::radio::voice::Call;
using ::aidl::android::hardware::radio::voice::CallForwardInfo;
using ::aidl::android::hardware::radio::voice::ClipStatus;
using ::aidl::android::hardware::radio::voice::Dial;
using ::aidl::android::hardware::radio::voice::EmergencyCallRouting;
using ::aidl::android::hardware::radio::voice::IRadioVoiceIndication;
using ::aidl::android::hardware::radio::voice::IRadioVoiceResponse;
using ::aidl::android::hardware::radio::voice::LastCallFailCause;
using ::aidl::android::hardware::radio::voice::LastCallFailCauseInfo;
using ::aidl::android::hardware::radio::voice::TtyMode;

// ==================== RadioDataImpl (Stage 3C: IPA v2.5 ipa2-lite + QMI DPM/WDA/WDS) ====================
namespace {

constexpr uint32_t kIpaEpTypeEmbedded = 4;  // QMI_DATA_ENDPOINT_TYPE_EMBEDDED
constexpr uint32_t kIpaIfaceId = 1;
constexpr uint32_t kWdaLinkRawIp = 2;
constexpr uint32_t kWdaAggrQmapV4 = 8;
constexpr uint32_t kWdaAggrQmap = 5;
constexpr char kIpaMasterIfname[] = "rmnet_ipa0";

uint32_t readSysfsUint(const char* path, uint32_t fallback) {
    std::ifstream ifs(path);
    uint32_t val = fallback;
    if (ifs >> val) return val;
    return fallback;
}

std::string formatIpv4Le(uint32_t vLe) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
             (vLe >> 24) & 0xFF, (vLe >> 16) & 0xFF, (vLe >> 8) & 0xFF, vLe & 0xFF);
    return buf;
}

bool setIfaceUp(const char* ifname, bool up) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        RLOGE("setIfaceUp(%s): socket failed: %s", ifname, strerror(errno));
        return false;
    }
    struct ifreq ifr{};
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0) {
        RLOGE("setIfaceUp(%s): SIOCGIFFLAGS failed: %s", ifname, strerror(errno));
        close(fd);
        return false;
    }
    if (up) {
        ifr.ifr_flags |= IFF_UP;
    } else {
        ifr.ifr_flags &= ~IFF_UP;
    }
    if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0) {
        RLOGE("setIfaceUp(%s): SIOCSIFFLAGS failed: %s", ifname, strerror(errno));
        close(fd);
        return false;
    }
    close(fd);
    return true;
}

bool configureIpv4Addr(const char* ifname, uint32_t ipLe, uint32_t maskLe, int32_t mtu) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        RLOGE("configureIpv4Addr(%s): socket failed: %s", ifname, strerror(errno));
        return false;
    }

    struct ifreq ifr{};
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);

    auto* sin = reinterpret_cast<struct sockaddr_in*>(&ifr.ifr_addr);
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = htonl(ipLe);
    if (ioctl(fd, SIOCSIFADDR, &ifr) < 0) {
        RLOGE("configureIpv4Addr(%s): SIOCSIFADDR failed: %s", ifname, strerror(errno));
        close(fd);
        return false;
    }

    if (maskLe != 0) {
        memset(&ifr, 0, sizeof(ifr));
        strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
        sin = reinterpret_cast<struct sockaddr_in*>(&ifr.ifr_netmask);
        sin->sin_family = AF_INET;
        sin->sin_addr.s_addr = htonl(maskLe);
        if (ioctl(fd, SIOCSIFNETMASK, &ifr) < 0) {
            RLOGW("configureIpv4Addr(%s): SIOCSIFNETMASK failed: %s", ifname, strerror(errno));
        }
    }

    if (mtu >= 576 && mtu <= 1500) {
        memset(&ifr, 0, sizeof(ifr));
        strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
        ifr.ifr_mtu = mtu;
        if (ioctl(fd, SIOCSIFMTU, &ifr) < 0) {
            RLOGW("configureIpv4Addr(%s): SIOCSIFMTU(%d) failed: %s", ifname, mtu, strerror(errno));
        }
    }

    close(fd);
    return true;
}

void clearIpv4Addr(const char* ifname) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct ifreq ifr{};
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    auto* sin = reinterpret_cast<struct sockaddr_in*>(&ifr.ifr_addr);
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = 0;
    ioctl(fd, SIOCSIFADDR, &ifr);
    close(fd);
}

void rtattrAdd(struct nlmsghdr* nlh, size_t maxLen, int type, const void* data, size_t dataLen) {
    size_t len = RTA_LENGTH(dataLen);
    if (NLMSG_ALIGN(nlh->nlmsg_len) + RTA_ALIGN(len) > maxLen) {
        RLOGE("rtattrAdd: buffer overflow prevented (type=%d len=%zu)", type, dataLen);
        return;
    }
    auto* rta = reinterpret_cast<struct rtattr*>(reinterpret_cast<uint8_t*>(nlh) + NLMSG_ALIGN(nlh->nlmsg_len));
    rta->rta_type = static_cast<unsigned short>(type);
    rta->rta_len = static_cast<unsigned short>(len);
    if (dataLen > 0 && data) {
        memcpy(RTA_DATA(rta), data, dataLen);
    }
    nlh->nlmsg_len = NLMSG_ALIGN(nlh->nlmsg_len) + RTA_ALIGN(len);
}

struct rtattr* rtattrNestStart(struct nlmsghdr* nlh, size_t maxLen, int type) {
    auto* nest = reinterpret_cast<struct rtattr*>(reinterpret_cast<uint8_t*>(nlh) + NLMSG_ALIGN(nlh->nlmsg_len));
    rtattrAdd(nlh, maxLen, type, nullptr, 0);
    return nest;
}

void rtattrNestEnd(struct nlmsghdr* nlh, struct rtattr* nest) {
    nest->rta_len = static_cast<unsigned short>(
        (reinterpret_cast<uint8_t*>(nlh) + nlh->nlmsg_len) - reinterpret_cast<uint8_t*>(nest));
}

static inline uint16_t rdU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

QmiResult qmiSockTxRx(int fd, const struct sockaddr_qrtr& addr, uint16_t txn,
                      uint16_t msgId, const std::vector<uint8_t>& reqTlv) {
    QmiResult result;
    std::vector<uint8_t> pkt(7 + reqTlv.size());
    pkt[0] = 0x00;
    pkt[1] = static_cast<uint8_t>(txn & 0xFF);
    pkt[2] = static_cast<uint8_t>((txn >> 8) & 0xFF);
    pkt[3] = static_cast<uint8_t>(msgId & 0xFF);
    pkt[4] = static_cast<uint8_t>((msgId >> 8) & 0xFF);
    pkt[5] = static_cast<uint8_t>(reqTlv.size() & 0xFF);
    pkt[6] = static_cast<uint8_t>((reqTlv.size() >> 8) & 0xFF);
    if (!reqTlv.empty()) memcpy(pkt.data() + 7, reqTlv.data(), reqTlv.size());

    if (sendto(fd, pkt.data(), pkt.size(), 0,
               reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        RLOGE("WDS sendto msg=0x%04x failed: %s", msgId, strerror(errno));
        return result;
    }

    uint8_t rx[2048];
    for (int i = 0; i < 24; ++i) {
        struct sockaddr_qrtr src{};
        socklen_t slen = sizeof(src);
        ssize_t n = recvfrom(fd, rx, sizeof(rx), 0,
                             reinterpret_cast<struct sockaddr*>(&src), &slen);
        if (n < 0) {
            RLOGE("WDS recvfrom msg=0x%04x failed: %s", msgId, strerror(errno));
            return result;
        }
        if (n >= 7 && rx[0] == 0x02 && rdU16Le(rx + 1) == txn && rdU16Le(rx + 3) == msgId) {
            uint16_t tlvLen = rdU16Le(rx + 5);
            if (7u + tlvLen <= static_cast<size_t>(n)) {
                result.transportOk = true;
                result.tlvPayload.assign(rx + 7, rx + 7 + tlvLen);
                auto tlvs = parseTlvs(result.tlvPayload.data(), result.tlvPayload.size());
                parseResultTlv(tlvs, &result.res, &result.err);
                return result;
            }
        }
    }
    return result;
}

int openDedicatedQrtrSocket(int timeoutSec) {
    int fd = socket(AF_QIPCRTR, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        RLOGE("socket(AF_QIPCRTR) failed: %s", strerror(errno));
        return -1;
    }
    struct timeval tv{ .tv_sec = timeoutSec, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

}  // namespace

RadioDataImpl::RadioDataImpl(QmiClient& qmi) : qmi_(qmi) {}

ScopedAStatus RadioDataImpl::setResponseFunctions(
    const std::shared_ptr<IRadioDataResponse>& resp,
    const std::shared_ptr<IRadioDataIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioData::setResponseFunctions");
    return ok();
}

std::vector<SetupDataCallResult> RadioDataImpl::snapshotCallsLocked() const {
    std::vector<SetupDataCallResult> list;
    list.reserve(activeCalls_.size());
    for (const auto& kv : activeCalls_) {
        list.push_back(kv.second.result);
    }
    return list;
}

void RadioDataImpl::emitDataCallListChanged(const std::vector<SetupDataCallResult>& list) {
    std::shared_ptr<IRadioDataIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ind = ind_;
    }
    if (ind) {
        ind->dataCallListChanged(RadioIndicationType::UNSOLICITED, list);
    }
}

bool RadioDataImpl::ensureRmnetDevice(const std::string& ifname, uint8_t muxId, uint32_t rmnetFlags) {
    if (!setIfaceUp(kIpaMasterIfname, true)) {
        RLOGW("ensureRmnetDevice: failed to bring %s UP (continuing)", kIpaMasterIfname);
    }
    if (if_nametoindex(ifname.c_str()) != 0) {
        RLOGI("ensureRmnetDevice: %s already exists", ifname.c_str());
        setIfaceUp(ifname.c_str(), true);
        return true;
    }

    uint32_t masterIdx = if_nametoindex(kIpaMasterIfname);
    if (masterIdx == 0) {
        RLOGE("ensureRmnetDevice: %s not found", kIpaMasterIfname);
        return false;
    }

    int nlFd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (nlFd < 0) {
        RLOGE("ensureRmnetDevice: netlink socket failed: %s", strerror(errno));
        return false;
    }
    struct timeval tv{ .tv_sec = 3, .tv_usec = 0 };
    setsockopt(nlFd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct {
        struct nlmsghdr nlh;
        struct ifinfomsg ifi;
        uint8_t attrBuf[512];
    } req{};
    req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
    req.nlh.nlmsg_type = RTM_NEWLINK;
    req.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_EXCL;
    req.nlh.nlmsg_seq = 1;
    req.ifi.ifi_family = AF_UNSPEC;

    rtattrAdd(&req.nlh, sizeof(req), IFLA_LINK, &masterIdx, sizeof(masterIdx));
    rtattrAdd(&req.nlh, sizeof(req), IFLA_IFNAME, ifname.c_str(), ifname.size() + 1);

    struct rtattr* linkInfo = rtattrNestStart(&req.nlh, sizeof(req), IFLA_LINKINFO);
    static const char kKind[] = "rmnet";
    rtattrAdd(&req.nlh, sizeof(req), IFLA_INFO_KIND, kKind, sizeof(kKind));
    struct rtattr* infoData = rtattrNestStart(&req.nlh, sizeof(req), IFLA_INFO_DATA);
    uint16_t mux16 = muxId;
    rtattrAdd(&req.nlh, sizeof(req), IFLA_RMNET_MUX_ID, &mux16, sizeof(mux16));
    g0345d_ifla_rmnet_flags rf{ .flags = rmnetFlags, .mask = rmnetFlags };
    rtattrAdd(&req.nlh, sizeof(req), IFLA_RMNET_FLAGS, &rf, sizeof(rf));
    rtattrNestEnd(&req.nlh, infoData);
    rtattrNestEnd(&req.nlh, linkInfo);

    if (send(nlFd, &req, req.nlh.nlmsg_len, 0) < 0) {
        RLOGE("ensureRmnetDevice(%s): send failed: %s", ifname.c_str(), strerror(errno));
        close(nlFd);
        return false;
    }

    uint8_t respBuf[1024];
    ssize_t n = recv(nlFd, respBuf, sizeof(respBuf), 0);
    close(nlFd);
    if (n < static_cast<ssize_t>(NLMSG_LENGTH(sizeof(struct nlmsgerr)))) {
        RLOGE("ensureRmnetDevice(%s): short/no netlink ack (%zd)", ifname.c_str(), n);
        return false;
    }
    const auto* rnlh = reinterpret_cast<const struct nlmsghdr*>(respBuf);
    if (rnlh->nlmsg_type == NLMSG_ERROR) {
        const auto* err = reinterpret_cast<const struct nlmsgerr*>(NLMSG_DATA(rnlh));
        if (err->error != 0 && err->error != -EEXIST) {
            RLOGE("ensureRmnetDevice(%s): RTM_NEWLINK error %d (%s)",
                  ifname.c_str(), err->error, strerror(-err->error));
            return false;
        }
    }

    if (if_nametoindex(ifname.c_str()) == 0) {
        RLOGE("ensureRmnetDevice(%s): interface missing after RTM_NEWLINK", ifname.c_str());
        return false;
    }
    setIfaceUp(ifname.c_str(), true);
    RLOGI("ensureRmnetDevice: created %s (master=%s mux=%u flags=0x%x)",
          ifname.c_str(), kIpaMasterIfname, muxId, rmnetFlags);
    return true;
}

bool RadioDataImpl::ensureModemDataPortLocked() {
    if (dataPortInitDone_) return true;

    uint32_t consEp = readSysfsUint("/sys/bus/platform/devices/680000.ipa/modem/tx_endpoint_id", 4);
    uint32_t prodEp = readSysfsUint("/sys/bus/platform/devices/680000.ipa/modem/rx_endpoint_id", 5);

    // 1. DPM_OPEN_PORT (svc=47, msg=0x0020)
    if (qmi_.hasService(QMI_SVC_DPM)) {
        uint8_t hwPort[1 + 16] = {
            1,
            static_cast<uint8_t>(kIpaEpTypeEmbedded), 0, 0, 0,
            static_cast<uint8_t>(kIpaIfaceId), 0, 0, 0,
            static_cast<uint8_t>(consEp), 0, 0, 0,
            static_cast<uint8_t>(prodEp), 0, 0, 0,
        };
        TlvWriter w;
        w.addBytes(0x11, hwPort, sizeof(hwPort));
        auto r = qmi_.sendRecv(QMI_SVC_DPM, 0x0020, w.bytes(), 5000);
        RLOGI("DPM_OPEN_PORT(ep=%u/%u cons=%u prod=%u): ok=%d res=%u err=%u",
              kIpaEpTypeEmbedded, kIpaIfaceId, consEp, prodEp, r.transportOk, r.res, r.err);
        if (!r.ok()) return false;
    } else {
        RLOGE("ensureModemDataPortLocked: QMI DPM(47) not available");
        return false;
    }

    // 2. WDA_SET_DATA_FORMAT (svc=26, msg=0x0020): RAW_IP + QMAPV4, dl_max_dg=1, dl_max_sz=2000 (<= 2012)
    if (qmi_.hasService(QMI_SVC_WDA)) {
        uint8_t ep[8] = {
            static_cast<uint8_t>(kIpaEpTypeEmbedded), 0, 0, 0,
            static_cast<uint8_t>(kIpaIfaceId), 0, 0, 0,
        };
        TlvWriter w;
        w.addU8(0x10, 0);                  // qos_format = 0
        w.addU32(0x11, kWdaLinkRawIp);     // RAW_IP = 2
        w.addU32(0x12, kWdaAggrQmapV4);    // UL QMAPV4 = 8
        w.addU32(0x13, kWdaAggrQmapV4);    // DL QMAPV4 = 8
        w.addU32(0x15, 1);                 // dl_max_datagrams = 1
        w.addU32(0x16, 2000);              // dl_max_size = 2000 (strictly <= rmnet_ipa0 MTU 2012)
        w.addBytes(0x17, ep, sizeof(ep));  // ep_info = {EMBEDDED, 1}
        auto r = qmi_.sendRecv(QMI_SVC_WDA, 0x0020, w.bytes(), 5000);
        if (!r.ok()) {
            RLOGE("WDA_SET_DATA_FORMAT failed: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
            return false;
        }
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        uint32_t link = 0, ul = 0, dl = 0, dlDg = 0, dlSz = 0;
        if (const TlvView* t = findTlv(tlvs, 0x11)) link = t->u32();
        if (const TlvView* t = findTlv(tlvs, 0x12)) ul = t->u32();
        if (const TlvView* t = findTlv(tlvs, 0x13)) dl = t->u32();
        if (const TlvView* t = findTlv(tlvs, 0x15)) dlDg = t->u32();
        if (const TlvView* t = findTlv(tlvs, 0x16)) dlSz = t->u32();
        negotiatedUlAggr_ = ul;
        negotiatedDlAggr_ = dl;
        RLOGI("WDA_SET_DATA_FORMAT ok: link=%u ul=%u dl=%u dl_dg=%u dl_sz=%u",
              link, ul, dl, dlDg, dlSz);
    } else {
        RLOGE("ensureModemDataPortLocked: QMI WDA(26) not available");
        return false;
    }

    dataPortInitDone_ = true;
    return true;
}

bool RadioDataImpl::ensureDataPortReady() {
    std::lock_guard<std::mutex> dlk(dataMu_);
    return ensureModemDataPortLocked();
}

ScopedAStatus RadioDataImpl::getDataCallList(int32_t serial) {
    std::vector<SetupDataCallResult> list;
    {
        std::lock_guard<std::mutex> dlk(dataMu_);
        list = snapshotCallsLocked();
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getDataCallListResponse(makeResp(serial), list);
    return ok();
}
ScopedAStatus RadioDataImpl::setInitialAttachApn(int32_t serial, const std::optional<DataProfileInfo>& info) {
    if (info.has_value()) {
        RLOGI("setInitialAttachApn: apn='%s' proto=%d", info->apn.c_str(), static_cast<int>(info->protocol));
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setInitialAttachApnResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioDataImpl::setDataAllowed(int32_t serial, bool allow) {
    {
        std::lock_guard<std::mutex> dlk(dataMu_);
        dataAllowed_ = allow;
    }
    RLOGI("setDataAllowed(%d)", allow ? 1 : 0);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setDataAllowedResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioDataImpl::setDataProfile(int32_t serial, const std::vector<DataProfileInfo>& profiles) {
    RLOGI("setDataProfile(count=%zu)", profiles.size());
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setDataProfileResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioDataImpl::setDataThrottling(int32_t serial, DataThrottlingAction, int64_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setDataThrottlingResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioDataImpl::allocatePduSessionId(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->allocatePduSessionIdResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), 0);
    return ok();
}
ScopedAStatus RadioDataImpl::releasePduSessionId(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->releasePduSessionIdResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioDataImpl::setupDataCall(
    int32_t serial, AccessNetwork accessNetwork, const DataProfileInfo& profile, bool roamingAllowed,
    DataRequestReason reason, const std::vector<LinkAddress>&, const std::vector<std::string>&,
    int32_t, const std::optional<SliceInfo>&, bool) {
    std::string apn = profile.apn;
    RLOGI("setupDataCall: access=%d apn='%s' proto=%d roam=%d reason=%d",
          static_cast<int>(accessNetwork), apn.c_str(), static_cast<int>(profile.protocol),
          roamingAllowed ? 1 : 0, static_cast<int>(reason));

    SetupDataCallResult callRes;
    callRes.cause = DataCallFailCause::ERROR_UNSPECIFIED;
    callRes.suggestedRetryTime = -1;
    callRes.active = SetupDataCallResult::DATA_CONNECTION_STATUS_INACTIVE;
    RadioError radioErr = RadioError::NONE;
    std::vector<SetupDataCallResult> changedList;
    bool notifyChanged = false;

    {
        std::lock_guard<std::mutex> dlk(dataMu_);

        // Reuse existing active call if same APN is already up.
        for (const auto& kv : activeCalls_) {
            if (kv.second.apn == apn && kv.second.pktHandle != 0) {
                RLOGI("setupDataCall: reusing active cid=%d for apn='%s'", kv.first, apn.c_str());
                callRes = kv.second.result;
                goto reply;
            }
        }

        if (!ensureModemDataPortLocked()) {
            RLOGE("setupDataCall: ensureModemDataPortLocked failed");
            radioErr = RadioError::MODEM_ERR;
            goto reply;
        }

        int32_t cid = 0;
        for (int32_t c = 1; c <= 4; ++c) {
            if (activeCalls_.find(c) == activeCalls_.end()) {
                cid = c;
                break;
            }
        }
        if (cid == 0) {
            RLOGE("setupDataCall: no free cid slots");
            callRes.cause = DataCallFailCause::MAX_ACTIVE_PDP_CONTEXT_REACHED;
            goto reply;
        }

        uint8_t muxId = static_cast<uint8_t>(cid);
        std::string ifname = "rmnet_data" + std::to_string(cid - 1);
        uint32_t rmnetFlags = RMNET_FLAGS_INGRESS_DEAGGREGATION | RMNET_FLAGS_INGRESS_MAP_COMMANDS;
        if (negotiatedDlAggr_ == kWdaAggrQmapV4) {
            rmnetFlags |= RMNET_FLAGS_INGRESS_MAP_CKSUMV4;
        }
        if (negotiatedUlAggr_ == kWdaAggrQmapV4) {
            rmnetFlags |= RMNET_FLAGS_EGRESS_MAP_CKSUMV4;
        } else if (negotiatedUlAggr_ != kWdaAggrQmap && negotiatedDlAggr_ != kWdaAggrQmap) {
            RLOGW("setupDataCall: unexpected negotiated aggr ul=%u dl=%u; forcing MAPv4 flags",
                  negotiatedUlAggr_, negotiatedDlAggr_);
            rmnetFlags |= RMNET_FLAGS_INGRESS_MAP_CKSUMV4 | RMNET_FLAGS_EGRESS_MAP_CKSUMV4;
        }

        if (!ensureRmnetDevice(ifname, muxId, rmnetFlags)) {
            RLOGE("setupDataCall: ensureRmnetDevice(%s) failed", ifname.c_str());
            radioErr = RadioError::INTERNAL_ERR;
            goto reply;
        }

        struct sockaddr_qrtr wdsAddr{};
        if (!qmi_.getServiceAddr(QMI_SVC_WDS, &wdsAddr)) {
            RLOGE("setupDataCall: QMI WDS(1) not available");
            radioErr = RadioError::MODEM_ERR;
            goto reply;
        }

        int wdsFd = openDedicatedQrtrSocket(12);
        if (wdsFd < 0) {
            radioErr = RadioError::INTERNAL_ERR;
            goto reply;
        }

        uint16_t wtxn = 1;
        uint8_t ep[8] = {
            static_cast<uint8_t>(kIpaEpTypeEmbedded), 0, 0, 0,
            static_cast<uint8_t>(kIpaIfaceId), 0, 0, 0,
        };

        // 1. WDS_BIND_MUX_DATA_PORT (0x00A2)
        {
            TlvWriter w;
            w.addBytes(0x10, ep, sizeof(ep));
            w.addU8(0x11, muxId);
            auto r = qmiSockTxRx(wdsFd, wdsAddr, wtxn++, 0x00A2, w.bytes());
            RLOGI("WDS_BIND_MUX_DATA_PORT(cid=%d mux=%u): ok=%d res=%u err=%u",
                  cid, muxId, r.transportOk, r.res, r.err);
            if (!r.ok()) {
                close(wdsFd);
                goto reply;
            }
        }

        // 2. WDS_SET_CLIENT_IP_FAMILY_PREF (0x004D): IPv4 = 4
        {
            TlvWriter w;
            w.addU8(0x01, 4);
            auto r = qmiSockTxRx(wdsFd, wdsAddr, wtxn++, 0x004D, w.bytes());
            RLOGI("WDS_SET_CLIENT_IP_FAMILY_PREF(IPv4): ok=%d res=%u err=%u",
                  r.transportOk, r.res, r.err);
        }

        // 3. WDS_START_NETWORK_INTERFACE (0x0020)
        uint32_t pktHandle = 0;
        {
            std::string useApn = apn.empty() ? "ctnet" : apn;
            TlvWriter w;
            w.addBytes(0x14, reinterpret_cast<const uint8_t*>(useApn.data()), useApn.size());
            w.addU8(0x19, 4);  // IPv4
            auto r = qmiSockTxRx(wdsFd, wdsAddr, wtxn++, 0x0020, w.bytes());
            auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
            if (!r.ok()) {
                uint16_t cer = 0, vType = 0, vCode = 0;
                if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 2) cer = t->u16();
                if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 4) {
                    vType = t->u16(0);
                    vCode = t->u16(2);
                }
                RLOGE("WDS_START_NETWORK_INTERFACE(apn='%s') failed: ok=%d res=%u err=%u cer=%u v=%u/%u",
                      useApn.c_str(), r.transportOk, r.res, r.err, cer, vType, vCode);
                close(wdsFd);
                goto reply;
            }
            if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 4) {
                pktHandle = t->u32();
            }
            if (pktHandle == 0) {
                RLOGE("WDS_START_NETWORK_INTERFACE returned zero handle");
                close(wdsFd);
                goto reply;
            }
            RLOGI("WDS_START_NETWORK_INTERFACE ok: apn='%s' handle=0x%x", useApn.c_str(), pktHandle);
        }

        // 4. WDS_GET_CURRENT_SETTINGS (0x002D)
        std::string ipStr, gwStr, dns1, dns2;
        uint32_t ipLe = 0, maskLe = 0xFFFFFFFCu;
        int prefixLen = 30;
        int32_t mtu = 1420;
        {
            TlvWriter w;
            w.addU32(0x10, 0x00003318u | 0x00000010u);
            auto r = qmiSockTxRx(wdsFd, wdsAddr, wtxn++, 0x002D, w.bytes());
            if (r.ok()) {
                auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
                if (const TlvView* t = findTlv(tlvs, 0x1E); t && t->len >= 4) {
                    ipLe = t->u32();
                    ipStr = formatIpv4Le(ipLe);
                }
                if (const TlvView* t = findTlv(tlvs, 0x20); t && t->len >= 4) gwStr = formatIpv4Le(t->u32());
                if (const TlvView* t = findTlv(tlvs, 0x21); t && t->len >= 4) {
                    maskLe = t->u32();
                    prefixLen = __builtin_popcount(maskLe);
                    if (prefixLen <= 0 || prefixLen > 32) {
                        prefixLen = 30;
                        maskLe = 0xFFFFFFFCu;
                    }
                }
                if (const TlvView* t = findTlv(tlvs, 0x15); t && t->len >= 4) dns1 = formatIpv4Le(t->u32());
                if (const TlvView* t = findTlv(tlvs, 0x16); t && t->len >= 4) dns2 = formatIpv4Le(t->u32());
                if (const TlvView* t = findTlv(tlvs, 0x29); t && t->len >= 4) {
                    uint32_t m = t->u32();
                    if (m >= 576 && m <= 1500) mtu = static_cast<int32_t>(m);
                }
            }
        }

        if (ipStr.empty()) {
            RLOGE("WDS_GET_CURRENT_SETTINGS missing IPv4 address; stopping call");
            TlvWriter sw;
            sw.addU32(0x01, pktHandle);
            qmiSockTxRx(wdsFd, wdsAddr, wtxn++, 0x0021, sw.bytes());
            close(wdsFd);
            goto reply;
        }

        if (!configureIpv4Addr(ifname.c_str(), ipLe, maskLe, mtu)) {
            RLOGE("setupDataCall: configureIpv4Addr(%s, %s/%d) failed; stopping call",
                  ifname.c_str(), ipStr.c_str(), prefixLen);
            TlvWriter sw;
            sw.addU32(0x01, pktHandle);
            qmiSockTxRx(wdsFd, wdsAddr, wtxn++, 0x0021, sw.bytes());
            close(wdsFd);
            radioErr = RadioError::INTERNAL_ERR;
            goto reply;
        }

        callRes.cause = DataCallFailCause::NONE;
        callRes.suggestedRetryTime = -1;
        callRes.cid = cid;
        callRes.active = SetupDataCallResult::DATA_CONNECTION_STATUS_ACTIVE;
        callRes.type = PdpProtocolType::IP;
        callRes.ifname = ifname;
        {
            LinkAddress la;
            la.address = ipStr + "/" + std::to_string(prefixLen);
            la.addressProperties = LinkAddress::ADDRESS_PROPERTY_NONE;
            la.deprecationTime = -1;
            la.expirationTime = -1;
            callRes.addresses.push_back(std::move(la));
        }
        if (!dns1.empty()) callRes.dnses.push_back(dns1);
        if (!dns2.empty()) callRes.dnses.push_back(dns2);
        if (!gwStr.empty()) callRes.gateways.push_back(gwStr);
        callRes.mtuV4 = mtu;
        callRes.mtuV6 = 0;
        callRes.handoverFailureMode = SetupDataCallResult::HANDOVER_FAILURE_MODE_LEGACY;
        callRes.pduSessionId = 0;

        ActiveDataCall ac;
        ac.cid = cid;
        ac.muxId = muxId;
        ac.wdsFd = wdsFd;
        ac.wdsTxn = wtxn;
        ac.pktHandle = pktHandle;
        ac.apn = apn;
        ac.ifname = ifname;
        ac.result = callRes;
        activeCalls_[cid] = std::move(ac);
        changedList = snapshotCallsLocked();
        notifyChanged = true;

        RLOGI("setupDataCall UP: cid=%d if=%s ip=%s/%d gw=%s dns1=%s dns2=%s mtu=%d",
              cid, ifname.c_str(), ipStr.c_str(), prefixLen, gwStr.c_str(),
              dns1.c_str(), dns2.c_str(), mtu);
    }

reply:
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (resp_) resp_->setupDataCallResponse(makeResp(serial, radioErr), callRes);
    }
    if (notifyChanged) {
        emitDataCallListChanged(changedList);
    }
    return ok();
}
ScopedAStatus RadioDataImpl::deactivateDataCall(int32_t serial, int32_t cid, DataRequestReason reason) {
    RLOGI("deactivateDataCall: cid=%d reason=%d", cid, static_cast<int>(reason));
    std::vector<SetupDataCallResult> changedList;
    bool notifyChanged = false;
    {
        std::lock_guard<std::mutex> dlk(dataMu_);
        auto it = activeCalls_.find(cid);
        if (it != activeCalls_.end()) {
            struct sockaddr_qrtr wdsAddr{};
            if (it->second.wdsFd >= 0 && qmi_.getServiceAddr(QMI_SVC_WDS, &wdsAddr)) {
                TlvWriter w;
                w.addU32(0x01, it->second.pktHandle);
                auto r = qmiSockTxRx(it->second.wdsFd, wdsAddr, it->second.wdsTxn++, 0x0021, w.bytes());
                RLOGI("WDS_STOP_NETWORK_INTERFACE(cid=%d handle=0x%x): ok=%d res=%u err=%u",
                      cid, it->second.pktHandle, r.transportOk, r.res, r.err);
            }
            if (it->second.wdsFd >= 0) close(it->second.wdsFd);
            clearIpv4Addr(it->second.ifname.c_str());
            setIfaceUp(it->second.ifname.c_str(), false);
            activeCalls_.erase(it);
            changedList = snapshotCallsLocked();
            notifyChanged = true;
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (resp_) resp_->deactivateDataCallResponse(makeResp(serial));
    }
    if (notifyChanged) {
        emitDataCallListChanged(changedList);
    }
    return ok();
}
ScopedAStatus RadioDataImpl::getSlicingConfig(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSlicingConfigResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), SlicingConfig{});
    return ok();
}
ScopedAStatus RadioDataImpl::cancelHandover(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->cancelHandoverResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioDataImpl::startHandover(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->startHandoverResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioDataImpl::startKeepalive(int32_t serial, const KeepaliveRequest&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->startKeepaliveResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), KeepaliveStatus{});
    return ok();
}
ScopedAStatus RadioDataImpl::stopKeepalive(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->stopKeepaliveResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioDataImpl::responseAcknowledgement() { return ok(); }

// ==================== RadioVoiceImpl (QMI VOICE service 9 + VoLTE + q6voice) ====================
namespace {

std::string readCallRoute() {
    std::ifstream routeFile("/dev/g0345d_call_route");
    std::string route;
    std::string selected = "earpiece";
    if (routeFile >> route) {
        if (route.find("speaker") != std::string::npos) selected = "speaker";
        else if (route.find("bluetooth") != std::string::npos) selected = "bluetooth";
        else if (route.find("headphone") != std::string::npos) selected = "headphone";
        else if (route.find("earpiece") != std::string::npos) selected = "earpiece";
    }
    /* Headset call audio uses the phone earpiece/speaker and body mics
     * uniformly (including USB analog/digital and Bluetooth headsets), so no
     * TUSB320 headphone override here. */
    return selected;
}

std::string routeRxControl(const std::string& route, bool isVolte) {
    const char* base;
    if (route == "speaker") base = "QUAT_MI2S_RX Voice Mixer";
    else if (route == "bluetooth") base = "PRIMARY_PCM_RX Voice Mixer";
    else if (route == "headphone") base = "SLIMBUS_6_RX Voice Mixer";
    else base = "SLIMBUS_0_RX Voice Mixer";
    return std::string(base) + (isVolte ? " VoLTE" : " CS-Voice");
}

std::string routeCaptureControl(const std::string& route, bool isVolte) {
    const bool pcm = (route == "bluetooth");
    return std::string(isVolte ? "VoLTE Capture Mixer " : "CS-Voice Capture Mixer ") +
           (pcm ? "PRIMARY_PCM_TX" : "SLIMBUS_0_TX");
}

int readCallVolumeStep() {
    std::ifstream volFile("/dev/g0345d_call_volume");
    int step = 0;
    if (!(volFile >> step)) return 0;
    if (step < 0) return 0;
    if (step > 5) return 5;
    return step;
}

int ensureVoiceCtlFd(int& ctlFd) {
    if (ctlFd < 0) {
        ctlFd = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
        if (ctlFd < 0) {
            RLOGW("q6voice: open controlC0 failed: %s", strerror(errno));
        }
    }
    return ctlFd;
}

bool voiceMixerSetEnum(int& ctlFd, const char* ctrl, const char* item) {
    if (ensureVoiceCtlFd(ctlFd) < 0) return false;
    struct snd_ctl_elem_info info{};
    info.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy(reinterpret_cast<char*>(info.id.name), ctrl, sizeof(info.id.name) - 1);
    if (ioctl(ctlFd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) {
        RLOGW("q6voice: mixer info '%s' failed: %s", ctrl, strerror(errno));
        return false;
    }
    int idx = -1;
    for (int i = 0; i < info.value.enumerated.items; ++i) {
        info.value.enumerated.item = i;
        if (ioctl(ctlFd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) < 0) break;
        if (strcmp(info.value.enumerated.name, item) == 0) { idx = i; break; }
    }
    if (idx < 0) {
        RLOGW("q6voice: mixer '%s' has no item '%s'", ctrl, item);
        return false;
    }
    struct snd_ctl_elem_value ev{};
    ev.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy(reinterpret_cast<char*>(ev.id.name), ctrl, sizeof(ev.id.name) - 1);
    ev.value.enumerated.item[0] = idx;
    if (ioctl(ctlFd, SNDRV_CTL_IOCTL_ELEM_WRITE, &ev) < 0) {
        RLOGW("q6voice: mixer set '%s'='%s' failed: %s", ctrl, item, strerror(errno));
        return false;
    }
    return true;
}

bool voiceMixerSet(int& ctlFd, const char* ctrl, int val) {
    if (ensureVoiceCtlFd(ctlFd) < 0) return false;
    struct snd_ctl_elem_value ev{};
    ev.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strncpy(reinterpret_cast<char*>(ev.id.name), ctrl, sizeof(ev.id.name) - 1);
    ev.value.integer.value[0] = val;
    if (ioctl(ctlFd, SNDRV_CTL_IOCTL_ELEM_WRITE, &ev) < 0) {
        RLOGW("q6voice: mixer set '%s'=%d failed: %s", ctrl, val, strerror(errno));
        if (errno == ENODEV) {
            close(ctlFd);
            ctlFd = -1;
        }
        return false;
    }
    return true;
}

void applyAudioMicRoute(int& ctlFd, const char* route) {
    /*
     * Match stock routing: the handset path uses the main mic on
     * ADC5/SLIM TX5, while the speaker path uses the side mic on
     * ADC6/SLIM TX7 to avoid acoustic feedback from the bottom speaker.
     * The capture stream must be closed and reopened around this change
     * because the SLIM TX port and AFE channel map are fixed at hw_params.
     */
    if (route && strcmp(route, "bluetooth") == 0) {
        /* BT SCO headset microphone arrives through the primary AUX PCM
         * capture path (PRIMARY_PCM_TX) into the voice capture mixer; do
         * not mix the handset/speaker microphones in this route. */
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX0", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX5", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX7", 0);
    } else if (route && strcmp(route, "speaker") == 0) {
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX0", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX5", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX7", 1);
        voiceMixerSet(ctlFd, "ADC6 Volume", 18);
    } else if (route && strcmp(route, "headphone") == 0) {
        /* WCD9335 analog headset mic on ADC2 / SLIM TX0 (stock headset-mic). */
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX5", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX7", 0);
        voiceMixerSetEnum(ctlFd, "SLIM TX0 MUX", "DEC0");
        voiceMixerSetEnum(ctlFd, "ADC MUX0", "AMIC");
        voiceMixerSetEnum(ctlFd, "AMIC MUX0", "ADC2");
        voiceMixerSet(ctlFd, "ADC2 Volume", 12);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX0", 1);
    } else {
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX0", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX7", 0);
        voiceMixerSet(ctlFd, "AIF1_CAP Mixer SLIM TX5", 1);
        voiceMixerSet(ctlFd, "ADC5 Volume", 18);
    }
}

int prepareVoicePcm(int fd, const char* devPath) {
    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE, 0) < 0) {
        RLOGW("q6voice: PREPARE(%s) failed: %s", devPath, strerror(errno));
        return -1;
    }
    return 0;
}

void setMaskInterval(struct snd_mask* m, unsigned int minVal, unsigned int maxVal) {
    memset(m, 0, sizeof(*m));
    for (unsigned int i = minVal; i <= maxVal; ++i) {
        m->bits[i / 32] |= (1u << (i % 32));
    }
}

void setIntervalRange(struct snd_interval* iv, unsigned int minVal, unsigned int maxVal) {
    memset(iv, 0, sizeof(*iv));
    iv->min = minVal;
    iv->max = maxVal;
    iv->integer = 1;
}

int openVoicePcm(const char* devPath, unsigned int rate) {
    int fd = open(devPath, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        RLOGW("q6voice: open(%s) failed: %s", devPath, strerror(errno));
        return -1;
    }
    struct snd_pcm_hw_params hp{};
    memset(&hp, 0, sizeof(hp));
    for (int i = 0; i <= SNDRV_PCM_HW_PARAM_LAST_MASK; ++i) {
        memset(&hp.masks[i - SNDRV_PCM_HW_PARAM_FIRST_MASK], 0xFF, sizeof(struct snd_mask));
    }
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; ++i) {
        auto& iv = hp.intervals[i - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        iv.min = 0;
        iv.max = ~0u;
    }
    setMaskInterval(&hp.masks[SNDRV_PCM_HW_PARAM_ACCESS - SNDRV_PCM_HW_PARAM_FIRST_MASK],
                    SNDRV_PCM_ACCESS_RW_INTERLEAVED, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    setMaskInterval(&hp.masks[SNDRV_PCM_HW_PARAM_FORMAT - SNDRV_PCM_HW_PARAM_FIRST_MASK],
                    SNDRV_PCM_FORMAT_S16_LE, SNDRV_PCM_FORMAT_S16_LE);
    setIntervalRange(&hp.intervals[SNDRV_PCM_HW_PARAM_CHANNELS - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL], 1, 1);
    setIntervalRange(&hp.intervals[SNDRV_PCM_HW_PARAM_RATE - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL], rate, rate);
    setIntervalRange(&hp.intervals[SNDRV_PCM_HW_PARAM_PERIOD_SIZE - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL], 1024, 1024);
    setIntervalRange(&hp.intervals[SNDRV_PCM_HW_PARAM_PERIODS - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL], 2, 2);
    hp.rmask = ~0u;
    hp.info = ~0u;
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) < 0) {
        RLOGW("q6voice: HW_PARAMS(%s) failed: %s", devPath, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

int32_t mapVoiceCallState(uint8_t s) {
    switch (s) {
        case 1:  // ORIGINATION
        case 4:  // CC_IN_PROGRESS
            return Call::STATE_DIALING;
        case 2:  // INCOMING
        case 10: // SETUP
            return Call::STATE_INCOMING;
        case 3:  // CONVERSATION
            return Call::STATE_ACTIVE;
        case 5:  // ALERTING
            return Call::STATE_ALERTING;
        case 6:  // HOLD
            return Call::STATE_HOLDING;
        case 7:  // WAITING
            return Call::STATE_WAITING;
        default:
            return -1;
    }
}

int32_t mapPresentation(uint8_t pi) {
    switch (pi) {
        case 0: return Call::PRESENTATION_ALLOWED;
        case 1: return Call::PRESENTATION_RESTRICTED;
        case 2: return Call::PRESENTATION_UNKNOWN;
        case 4: return Call::PRESENTATION_PAYPHONE;
        default: return Call::PRESENTATION_ALLOWED;
    }
}

std::vector<Call> parseVoiceCalls(const std::vector<TlvView>& tlvs,
                                  uint8_t* outActiveId,
                                  uint8_t* outIncomingId,
                                  uint8_t* outIncomingType,
                                  bool* outHasAudioCall,
                                  bool* outIsVolte) {
    std::vector<Call> calls;
    std::map<uint8_t, std::pair<std::string, uint8_t>> numbers;
    bool hasAudio = false;
    bool anyVolte = false;

    if (const TlvView* tn = findTlv(tlvs, 0x11); tn && tn->len >= 1) {
        uint8_t cnt = tn->u8(0);
        size_t off = 1;
        for (uint8_t i = 0; i < cnt && off + 3 <= tn->len; ++i) {
            uint8_t id = tn->u8(off);
            uint8_t pi = tn->u8(off + 1);
            uint8_t nlen = tn->u8(off + 2);
            off += 3;
            if (off + nlen > tn->len) break;
            numbers[id] = {
                std::string(reinterpret_cast<const char*>(tn->data + off), nlen),
                pi,
            };
            off += nlen;
        }
    }

    if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 1) {
        uint8_t n = t->u8(0);
        size_t off = 1;
        // Exact wire size of voice_call_info2_type_v02 is 7 bytes.
        for (uint8_t i = 0; i < n && off + 7 <= t->len; ++i) {
            uint8_t id = t->u8(off);
            uint8_t state = t->u8(off + 1);
            uint8_t type = t->u8(off + 2);
            uint8_t dir = t->u8(off + 3);
            off += 7;
            int32_t cs = mapVoiceCallState(state);
            if (cs >= 0) {
                Call c;
                c.index = id;
                c.state = cs;
                c.isMT = (dir == 2);
                c.isVoice = (type == 0x00 || type == 0x01 || type == 0x02 || type == 0x09 || type == 0x0B);
                c.namePresentation = Call::PRESENTATION_ALLOWED;
                auto it = numbers.find(id);
                if (it != numbers.end()) {
                    c.number = it->second.first;
                    c.numberPresentation = mapPresentation(it->second.second);
                } else {
                    c.numberPresentation = Call::PRESENTATION_ALLOWED;
                }
                if (cs == Call::STATE_INCOMING || cs == Call::STATE_WAITING) {
                    if (outIncomingId) *outIncomingId = id;
                    if (outIncomingType) *outIncomingType = type;
                } else {
                    if (outActiveId) *outActiveId = id;
                    hasAudio = true;
                    if (type == 0x02 || type == 0x0B) anyVolte = true;
                }
                calls.push_back(std::move(c));
            }
        }
    }

    if (outHasAudioCall) *outHasAudioCall = hasAudio;
    if (outIsVolte) *outIsVolte = anyVolte;
    return calls;
}

}  // namespace

RadioVoiceImpl::RadioVoiceImpl(QmiClient& qmi, ImsDcmManager* imsDcm)
    : qmi_(qmi), imsDcm_(imsDcm) {
    std::thread([this]() { voiceRouteMonitorLoop(); }).detach();
}

ScopedAStatus RadioVoiceImpl::setResponseFunctions(
    const std::shared_ptr<IRadioVoiceResponse>& resp,
    const std::shared_ptr<IRadioVoiceIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioVoice::setResponseFunctions");
    return ok();
}

void RadioVoiceImpl::closeVoiceAudioLocked() {
    if (voiceTxFd_ >= 0) { close(voiceTxFd_); voiceTxFd_ = -1; }
    if (voiceRxFd_ >= 0) { close(voiceRxFd_); voiceRxFd_ = -1; }
    if (voiceAudioActive_) {
        const std::string rxCtrl = routeRxControl(voiceAudioRoute_, voiceAudioIsVolte_);
        const std::string capCtrl = routeCaptureControl(voiceAudioRoute_, voiceAudioIsVolte_);
        voiceMixerSet(voiceCtlFd_, rxCtrl.c_str(), 0);
        voiceMixerSet(voiceCtlFd_, capCtrl.c_str(), 0);
        RLOGI("q6voice: closed %s %s call audio",
              voiceAudioRoute_.c_str(),
              voiceAudioIsVolte_ ? "VoLTE" : "CS-Voice");
        voiceAudioActive_ = false;
    }
    applyAudioMicRoute(voiceCtlFd_, "record");
}

bool RadioVoiceImpl::startVoiceAudioLocked(bool isVolte, const std::string& route) {
    const std::string selectedRoute = route.empty() ? "earpiece" : route;
    const std::string rxCtrl = routeRxControl(selectedRoute, isVolte);
    const std::string capCtrl = routeCaptureControl(selectedRoute, isVolte);
    const char* rxDev = isVolte ? "/dev/snd/pcmC0D9p" : "/dev/snd/pcmC0D8p";
    const char* txDev = isVolte ? "/dev/snd/pcmC0D9c" : "/dev/snd/pcmC0D8c";

    applyAudioMicRoute(voiceCtlFd_, selectedRoute.c_str());
    voiceMixerSet(voiceCtlFd_, rxCtrl.c_str(), 1);
    voiceMixerSet(voiceCtlFd_, capCtrl.c_str(), 1);
    /* VoLTE carries AMR-WB (16 kHz); CS-Voice is narrowband (8 kHz). */
    const unsigned int pcmRate = isVolte ? 16000u : 8000u;
    int rxFd = openVoicePcm(rxDev, pcmRate);
    if (rxFd < 0) {
        voiceMixerSet(voiceCtlFd_, rxCtrl.c_str(), 0);
        voiceMixerSet(voiceCtlFd_, capCtrl.c_str(), 0);
        applyAudioMicRoute(voiceCtlFd_, "record");
        return false;
    }
    int txFd = openVoicePcm(txDev, pcmRate);
    if (txFd < 0) {
        close(rxFd);
        voiceMixerSet(voiceCtlFd_, rxCtrl.c_str(), 0);
        voiceMixerSet(voiceCtlFd_, capCtrl.c_str(), 0);
        applyAudioMicRoute(voiceCtlFd_, "record");
        return false;
    }
    /* open() boots q6voice (both FE streams open => CVP/MVM path start).
     * PREPARE is what issues DAPM STREAM_START and DPCM BE prepare so that
     * q6afe-dai starts SLIMBUS_0_RX/QUAT_MI2S_RX and SLIMBUS_0_TX ports. */
    if (prepareVoicePcm(rxFd, rxDev) < 0 || prepareVoicePcm(txFd, txDev) < 0) {
        close(txFd);
        close(rxFd);
        voiceMixerSet(voiceCtlFd_, rxCtrl.c_str(), 0);
        voiceMixerSet(voiceCtlFd_, capCtrl.c_str(), 0);
        applyAudioMicRoute(voiceCtlFd_, "record");
        return false;
    }
    voiceRxFd_ = rxFd;
    voiceTxFd_ = txFd;
    voiceAudioActive_ = true;
    voiceAudioIsVolte_ = isVolte;
    voiceAudioRoute_ = selectedRoute;
    voiceAudioVolumeStep_ = readCallVolumeStep();
    voiceMixerSet(voiceCtlFd_, "Voice Rx Gain", voiceAudioVolumeStep_);
    RLOGI("q6voice: started %s %s call audio (%s rx=%d tx=%d, vol_step=%d)",
          selectedRoute.c_str(),
          isVolte ? "VoLTE" : "CS-Voice", rxDev, rxFd, txFd,
          voiceAudioVolumeStep_);
    return true;
}

bool RadioVoiceImpl::switchVoiceAudioRouteLocked(const std::string& route) {
    if (!voiceAudioActive_ || route == voiceAudioRoute_) return true;
    const std::string oldRoute = voiceAudioRoute_;
    const std::string oldRxCtrl = routeRxControl(oldRoute, voiceAudioIsVolte_);
    const std::string newRxCtrl = routeRxControl(route, voiceAudioIsVolte_);
    const std::string oldCapCtrl = routeCaptureControl(oldRoute, voiceAudioIsVolte_);
    const std::string newCapCtrl = routeCaptureControl(route, voiceAudioIsVolte_);
    const char* txDev = voiceAudioIsVolte_ ? "/dev/snd/pcmC0D9c"
                                           : "/dev/snd/pcmC0D8c";

    auto t0 = std::chrono::steady_clock::now();
    /*
     * Switch the microphone together with the downlink.  TX5 (main mic),
     * TX7 (side mic), TX0 (headset mic) and PRIMARY_PCM (BT SCO) need
     * different AFE/voice capture endpoints, only programmed at hw_params
     * time.  Close only the capture stream, select new downlink and capture
     * mixers, then reopen capture to rebuild CVS/CVP.
     */
    if (voiceTxFd_ >= 0) {
        close(voiceTxFd_);
        voiceTxFd_ = -1;
    }
    bool ok = voiceMixerSet(voiceCtlFd_, newRxCtrl.c_str(), 1);
    voiceMixerSet(voiceCtlFd_, oldRxCtrl.c_str(), 0);
    if (oldCapCtrl != newCapCtrl) {
        voiceMixerSet(voiceCtlFd_, oldCapCtrl.c_str(), 0);
        voiceMixerSet(voiceCtlFd_, newCapCtrl.c_str(), 1);
    }
    applyAudioMicRoute(voiceCtlFd_, route.c_str());

    int txFd = openVoicePcm(txDev, voiceAudioIsVolte_ ? 16000u : 8000u);
    if (txFd < 0) {
        RLOGW("q6voice: reopen capture %s failed: %s", txDev, strerror(errno));
        return false;
    }
    if (prepareVoicePcm(txFd, txDev) < 0) {
        close(txFd);
        return false;
    }
    voiceTxFd_ = txFd;
    voiceAudioRoute_ = route;
    voiceAudioVolumeStep_ = readCallVolumeStep();
    voiceMixerSet(voiceCtlFd_, "Voice Rx Gain", voiceAudioVolumeStep_);
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - t0).count();
    RLOGI("q6voice: switch %s->%s%s took %lld us ok=%d",
          oldRoute.c_str(), route.c_str(),
          voiceAudioIsVolte_ ? " (VoLTE)" : " (CS)", (long long)us, ok ? 1 : 0);
    return true;
}

void RadioVoiceImpl::voiceRouteMonitorLoop() {
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::lock_guard<std::mutex> alk(audioMu_);
        if (!voiceAudioActive_) {
            /* A failed start (for example an unavailable AFE route) used to
             * leave voiceAudioActive_ false until the next VOICE_IND, so
             * switching to speaker during that call stayed silent.  Retry
             * while a call is active (every ~200 ms). */
            if (voiceHasAudioCall_ && ++voiceInactiveTicks_ >= 10) {
                voiceInactiveTicks_ = 0;
                const std::string route = readCallRoute();
                RLOGI("q6voice: retry start %s %s",
                      route.c_str(), voiceCallIsVolte_ ? "VoLTE" : "CS-Voice");
                startVoiceAudioLocked(voiceCallIsVolte_, route);
            }
            continue;
        }
        voiceInactiveTicks_ = 0;
        int volStep = readCallVolumeStep();
        if (volStep != voiceAudioVolumeStep_) {
            voiceAudioVolumeStep_ = volStep;
            voiceMixerSet(voiceCtlFd_, "Voice Rx Gain", volStep);
            RLOGI("q6voice: call volume step -> %d", volStep);
        }
        std::string route = readCallRoute();
        if (route == voiceAudioRoute_) continue;
        RLOGI("q6voice: route change %s -> %s", voiceAudioRoute_.c_str(), route.c_str());
        if (!switchVoiceAudioRouteLocked(route)) {
            bool isVolte = voiceAudioIsVolte_;
            closeVoiceAudioLocked();
            startVoiceAudioLocked(isVolte, route);
        }
    }
}

void RadioVoiceImpl::updateVoiceAudioFromCalls(bool hasAudioCall, bool isVolte) {
    std::lock_guard<std::mutex> alk(audioMu_);
    voiceHasAudioCall_ = hasAudioCall;
    voiceCallIsVolte_ = isVolte;
    voiceInactiveTicks_ = 0;
    if (!hasAudioCall) {
        if (voiceAudioActive_) closeVoiceAudioLocked();
        return;
    }
    std::string route = readCallRoute();
    if (voiceAudioActive_ && voiceAudioIsVolte_ == isVolte) {
        if (voiceAudioRoute_ == route) return;
        if (switchVoiceAudioRouteLocked(route)) return;
    }
    if (voiceAudioActive_) closeVoiceAudioLocked();
    startVoiceAudioLocked(isVolte, route);
}

void RadioVoiceImpl::notifyCallStateChanged() {
    auto r = qmi_.sendRecv(QMI_SVC_VOICE, 0x002F);  // VOICE_GET_ALL_CALL_INFO
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        uint8_t activeId = lastActiveCallId_.load();
        uint8_t incomingId = lastIncomingCallId_.load();
        uint8_t incomingType = lastIncomingCallType_.load();
        bool hasAudio = false, isVolte = false;
        auto calls = parseVoiceCalls(tlvs, &activeId, &incomingId, &incomingType, &hasAudio, &isVolte);
        lastActiveCallId_.store(activeId);
        lastIncomingCallId_.store(incomingId);
        lastIncomingCallType_.store(incomingType);
        updateVoiceAudioFromCalls(hasAudio, isVolte);
        RLOGI("VOICE_IND: calls=%zu hasAudio=%d isVolte=%d", calls.size(), hasAudio ? 1 : 0, isVolte ? 1 : 0);
    }

    std::shared_ptr<IRadioVoiceIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ind = ind_;
    }
    if (ind) ind->callStateChanged(RadioIndicationType::UNSOLICITED);
}

ScopedAStatus RadioVoiceImpl::getCurrentCalls(int32_t serial) {
    std::vector<Call> calls;
    auto r = qmi_.sendRecv(QMI_SVC_VOICE, 0x002F);  // VOICE_GET_ALL_CALL_INFO
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        uint8_t activeId = lastActiveCallId_.load();
        uint8_t incomingId = lastIncomingCallId_.load();
        uint8_t incomingType = lastIncomingCallType_.load();
        bool hasAudio = false, isVolte = false;
        calls = parseVoiceCalls(tlvs, &activeId, &incomingId, &incomingType, &hasAudio, &isVolte);
        lastActiveCallId_.store(activeId);
        lastIncomingCallId_.store(incomingId);
        lastIncomingCallType_.store(incomingType);
        updateVoiceAudioFromCalls(hasAudio, isVolte);
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCurrentCallsResponse(makeResp(serial), calls);
    return ok();
}

ScopedAStatus RadioVoiceImpl::dial(int32_t serial, const Dial& dialInfo) {
    bool useVolte = (imsDcm_ != nullptr) && imsDcm_->isVoLteAvailable();
    TlvWriter w;
    w.addBytes(0x01, reinterpret_cast<const uint8_t*>(dialInfo.address.data()),
               dialInfo.address.size());
    w.addU8(0x10, useVolte ? 0x02 : 0x00);  // CALL_TYPE_VOICE_IP_V02 (0x02) or CALL_TYPE_VOICE_V02 (0x00)
    if (useVolte) {
        w.addU64(0x18, 0x03ull);  // VOICE_CALL_ATTRIB_TX | VOICE_CALL_ATTRIB_RX
    }
    auto r = qmi_.sendRecv(QMI_SVC_VOICE, 0x0020, w.bytes(), 10000);  // VOICE_DIAL_CALL
    if (!r.ok() && useVolte) {
        RLOGW("dial(VoLTE) failed (res=%u err=%u); falling back to CALL_TYPE_VOICE(0)", r.res, r.err);
        TlvWriter fw;
        fw.addBytes(0x01, reinterpret_cast<const uint8_t*>(dialInfo.address.data()),
                    dialInfo.address.size());
        fw.addU8(0x10, 0x00);
        r = qmi_.sendRecv(QMI_SVC_VOICE, 0x0020, fw.bytes(), 10000);
        useVolte = false;
    }
    uint8_t callId = 0;
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 1) {
            callId = t->u8();
            if (callId != 0) lastActiveCallId_.store(callId);
        }
    }
    RadioError err = r.ok() ? RadioError::NONE : RadioError::MODEM_ERR;
    RLOGI("dial(num='%s', volte=%d): ok=%d res=%u err=%u call_id=%u",
          dialInfo.address.c_str(), useVolte ? 1 : 0, r.transportOk, r.res, r.err, callId);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->dialResponse(makeResp(serial, err));
    return ok();
}

ScopedAStatus RadioVoiceImpl::acceptCall(int32_t serial) {
    uint8_t callId = lastIncomingCallId_.load();
    uint8_t callType = lastIncomingCallType_.load();
    TlvWriter w;
    w.addU8(0x01, callId);
    if (callType == 0x02 || callType == 0x0B) {
        w.addU8(0x10, callType);
        w.addU64(0x11, 0x03ull);  // VOICE_CALL_ATTRIB_TX | VOICE_CALL_ATTRIB_RX
    }
    auto r = qmi_.sendRecv(QMI_SVC_VOICE, 0x0022, w.bytes());  // VOICE_ANSWER_CALL
    RLOGI("acceptCall(id=%u type=0x%02x): ok=%d res=%u err=%u",
          callId, callType, r.transportOk, r.res, r.err);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->acceptCallResponse(makeResp(serial, r.ok() ? RadioError::NONE : RadioError::MODEM_ERR));
    return ok();
}

ScopedAStatus RadioVoiceImpl::hangup(int32_t serial, int32_t gsmIndex) {
    uint8_t callId = (gsmIndex > 0) ? static_cast<uint8_t>(gsmIndex) : lastActiveCallId_.load();
    TlvWriter w;
    w.addU8(0x01, callId);
    auto r = qmi_.sendRecv(QMI_SVC_VOICE, 0x0021, w.bytes());  // VOICE_END_CALL
    RLOGI("hangup(id=%u): ok=%d res=%u err=%u", callId, r.transportOk, r.res, r.err);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->hangupConnectionResponse(makeResp(serial, r.ok() ? RadioError::NONE : RadioError::MODEM_ERR));
    return ok();
}

ScopedAStatus RadioVoiceImpl::hangupForegroundResumeBackground(int32_t serial) {
    TlvWriter w;
    w.addU8(0x01, lastActiveCallId_.load());
    qmi_.sendRecv(QMI_SVC_VOICE, 0x0021, w.bytes());
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->hangupForegroundResumeBackgroundResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioVoiceImpl::hangupWaitingOrBackground(int32_t serial) {
    TlvWriter w;
    w.addU8(0x01, lastIncomingCallId_.load());
    qmi_.sendRecv(QMI_SVC_VOICE, 0x0021, w.bytes());
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->hangupWaitingOrBackgroundResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioVoiceImpl::rejectCall(int32_t serial) {
    TlvWriter w;
    w.addU8(0x01, lastIncomingCallId_.load());
    qmi_.sendRecv(QMI_SVC_VOICE, 0x0021, w.bytes());
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->rejectCallResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioVoiceImpl::getMute(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getMuteResponse(makeResp(serial), muted_);
    return ok();
}
ScopedAStatus RadioVoiceImpl::setMute(int32_t serial, bool enable) {
    std::lock_guard<std::mutex> lk(mu_);
    muted_ = enable;
    if (resp_) resp_->setMuteResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::getLastCallFailCause(int32_t serial) {
    LastCallFailCauseInfo info;
    info.causeCode = static_cast<LastCallFailCause>(lastFailCause_);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getLastCallFailCauseResponse(makeResp(serial), info);
    return ok();
}
ScopedAStatus RadioVoiceImpl::getCallWaiting(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCallWaitingResponse(makeResp(serial), false, 0);
    return ok();
}
ScopedAStatus RadioVoiceImpl::getClip(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getClipResponse(makeResp(serial), ClipStatus::CLIP_PROVISIONED);
    return ok();
}
ScopedAStatus RadioVoiceImpl::getClir(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getClirResponse(makeResp(serial), 0, 0);
    return ok();
}
ScopedAStatus RadioVoiceImpl::getPreferredVoicePrivacy(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getPreferredVoicePrivacyResponse(makeResp(serial), false);
    return ok();
}
ScopedAStatus RadioVoiceImpl::getTtyMode(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getTtyModeResponse(makeResp(serial), TtyMode::OFF);
    return ok();
}
ScopedAStatus RadioVoiceImpl::setTtyMode(int32_t serial, TtyMode) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setTtyModeResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::isVoNrEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->isVoNrEnabledResponse(makeResp(serial), false);
    return ok();
}
ScopedAStatus RadioVoiceImpl::setVoNrEnabled(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setVoNrEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::sendDtmf(int32_t serial, const std::string& s) {
    if (!s.empty()) {
        TlvWriter w;
        uint8_t b[2] = {1, static_cast<uint8_t>(s[0])};
        w.addBytes(0x01, b, 2);
        qmi_.sendRecv(QMI_SVC_VOICE, 0x0024, w.bytes());  // VOICE_BURST_DTMF
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendDtmfResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::startDtmf(int32_t serial, const std::string& s) {
    if (!s.empty()) {
        TlvWriter w;
        uint8_t b[2] = {1, static_cast<uint8_t>(s[0])};
        w.addBytes(0x01, b, 2);
        qmi_.sendRecv(QMI_SVC_VOICE, 0x0025, w.bytes());  // VOICE_START_CONT_DTMF
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->startDtmfResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::stopDtmf(int32_t serial) {
    TlvWriter w;
    w.addU8(0x01, 1);
    qmi_.sendRecv(QMI_SVC_VOICE, 0x0026, w.bytes());  // VOICE_STOP_CONT_DTMF
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->stopDtmfResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::emergencyDial(int32_t serial, const Dial& d, int32_t, const std::vector<std::string>&, EmergencyCallRouting, bool, bool) {
    bool useVolte = (imsDcm_ != nullptr) && imsDcm_->isVoLteAvailable();
    TlvWriter w;
    w.addBytes(0x01, reinterpret_cast<const uint8_t*>(d.address.data()), d.address.size());
    w.addU8(0x10, useVolte ? 0x0B : 0x09);  // CALL_TYPE_EMERGENCY_IP_V02 (0x0B) or EMERGENCY (0x09)
    if (useVolte) w.addU64(0x18, 0x03ull);
    auto r = qmi_.sendRecv(QMI_SVC_VOICE, 0x0020, w.bytes(), 10000);
    if (!r.ok() && useVolte) {
        TlvWriter fw;
        fw.addBytes(0x01, reinterpret_cast<const uint8_t*>(d.address.data()), d.address.size());
        fw.addU8(0x10, 0x09);
        r = qmi_.sendRecv(QMI_SVC_VOICE, 0x0020, fw.bytes(), 10000);
    }
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 1 && t->u8() != 0) {
            lastActiveCallId_.store(t->u8());
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->emergencyDialResponse(makeResp(serial, r.ok() ? RadioError::NONE : RadioError::MODEM_ERR));
    return ok();
}
ScopedAStatus RadioVoiceImpl::cancelPendingUssd(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->cancelPendingUssdResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::conference(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->conferenceResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::exitEmergencyCallbackMode(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->exitEmergencyCallbackModeResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::explicitCallTransfer(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->explicitCallTransferResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::getCallForwardStatus(int32_t serial, const CallForwardInfo&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCallForwardStatusResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    return ok();
}
ScopedAStatus RadioVoiceImpl::handleStkCallSetupRequestFromSim(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->handleStkCallSetupRequestFromSimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::responseAcknowledgement() { return ok(); }
ScopedAStatus RadioVoiceImpl::sendBurstDtmf(int32_t serial, const std::string&, int32_t, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendBurstDtmfResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::sendCdmaFeatureCode(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendCdmaFeatureCodeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::sendUssd(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendUssdResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::separateConnection(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->separateConnectionResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::setCallForward(int32_t serial, const CallForwardInfo&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCallForwardResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::setCallWaiting(int32_t serial, bool, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCallWaitingResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioVoiceImpl::setClir(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setClirResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::setPreferredVoicePrivacy(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setPreferredVoicePrivacyResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioVoiceImpl::switchWaitingOrHoldingAndActive(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->switchWaitingOrHoldingAndActiveResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}

// ==================== RadioMessagingImpl (QMI WMS service 5) ====================
RadioMessagingImpl::RadioMessagingImpl(QmiClient& qmi, ImsDcmManager* imsDcm)
    : qmi_(qmi), imsDcm_(imsDcm) {}

bool RadioMessagingImpl::isSmsOverImsReady() {
    if (imsDcm_ && imsDcm_->isSmsOverImsAvailable()) return true;
    auto r = qmi_.sendRecv(QMI_SVC_WMS, 0x004A, {}, 2000);  // WMS_GET_TRANSPORT_NW_REG_INFO
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 1 && t->u8(0) == 0x04) return true;
    }
    return false;
}

ScopedAStatus RadioMessagingImpl::setResponseFunctions(
    const std::shared_ptr<IRadioMessagingResponse>& resp,
    const std::shared_ptr<IRadioMessagingIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioMessaging::setResponseFunctions");
    return ok();
}

void RadioMessagingImpl::ensureWmsReady(const char* reason) {
    if (wmsPrimaryReady_.load() && wmsDomainReady_.load()) return;
    std::lock_guard<std::mutex> lk(wmsInitMu_);
    if (!wmsPrimaryReady_.load()) {
        TlvWriter w;
        w.addU8(0x01, 1);
        auto r = qmi_.sendRecv(QMI_SVC_WMS, 0x0045, w.bytes(), 2000);
        __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
            "WMS_SET_PRIMARY_CLIENT(%s): ok=%d res=%u err=%u", reason, r.transportOk, r.res, r.err);
        if (r.ok()) {
            wmsPrimaryReady_.store(true);
            TlvWriter ew;
            ew.addU8(0x10, 1);
            ew.addU8(0x14, 1);
            auto er = qmi_.sendRecv(QMI_SVC_WMS, 0x0001, ew.bytes(), 2000);
            __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
                "WMS_SET_EVENT_REPORT(%s): ok=%d res=%u err=%u", reason, er.transportOk, er.res, er.err);
            TlvWriter iw;
            iw.addU8(0x10, 1);
            auto ir = qmi_.sendRecv(QMI_SVC_WMS, 0x0047, iw.bytes(), 2000);
            __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
                "WMS_INDICATOR_REG(%s): ok=%d res=%u err=%u", reason, ir.transportOk, ir.res, ir.err);
        }
    }
    if (!wmsDomainReady_.load()) {
        TlvWriter w;
        w.addU8(0x01, 0x03);  // PS_PREFERRED
        auto r = qmi_.sendRecv(QMI_SVC_WMS, 0x0041, w.bytes(), 2000);
        __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
            "WMS_SET_DOMAIN_PREF(%s): ok=%d res=%u err=%u", reason, r.transportOk, r.res, r.err);
        if (r.ok()) {
            wmsDomainReady_.store(true);
        }
    }
}

void RadioMessagingImpl::handleWmsIndication(uint16_t msgId, const std::vector<uint8_t>& tlvPayload) {
    RLOGI("WMS indication: msgId=0x%04x len=%zu", msgId, tlvPayload.size());
    if (msgId == 0x0046 || msgId == 0x0049) {
        ensureWmsReady("wms-ind");
    }
    if (msgId != 0x0001) return;  // WMS_EVENT_REPORT_IND
    __android_log_buf_print(LOG_ID_RADIO, ANDROID_LOG_INFO, "RadioG0345D",
        "WMS_EVENT_REPORT_IND received len=%zu", tlvPayload.size());
    auto tlvs = parseTlvs(tlvPayload.data(), tlvPayload.size());
    bool smsOnIms = false;
    if (const TlvView* t16 = findTlv(tlvs, 0x16); t16 && t16->len >= 1) smsOnIms = (t16->u8(0) != 0);
    else smsOnIms = isSmsOverImsReady();

    if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 8) {
        uint8_t ackInd = t->u8(0);
        uint32_t txId = t->u32(1);
        uint8_t fmt = t->u8(5);
        uint16_t pduLen = t->u16(6);
        RLOGI("WMS MT transfer_route: ackInd=%u txId=0x%08x fmt=0x%02x pduLen=%u ims=%d",
              ackInd, txId, fmt, pduLen, smsOnIms ? 1 : 0);
        if (fmt == 0x06 && 8u + pduLen <= t->len) {
            std::vector<uint8_t> pdu(t->data + 8, t->data + 8 + pduLen);
            std::string hex;
            hex.reserve(pdu.size() * 2);
            static const char kHex[] = "0123456789ABCDEF";
            for (uint8_t b : pdu) { hex.push_back(kHex[b >> 4]); hex.push_back(kHex[b & 0x0F]); }
            bool hasSmsc = false;
            if (pdu.size() >= 2) {
                uint8_t scLen = pdu[0];
                if (scLen == 0x00) hasSmsc = true;
                else if (scLen >= 2 && scLen <= 12 && (1u + scLen) < pdu.size() && (pdu[1] & 0x80) != 0) hasSmsc = true;
            }
            if (!hasSmsc && !pdu.empty()) {
                pdu.insert(pdu.begin(), 0x00);
            }
            RLOGI("WMS MT pdu(hasSmsc=%d outLen=%zu): %s", hasSmsc ? 1 : 0, pdu.size(), hex.c_str());
            std::shared_ptr<IRadioMessagingIndication> ind;
            {
                std::lock_guard<std::mutex> lk(mu_);
                lastTxId_ = txId;
                lastAckNeeded_ = (ackInd == 0);
                lastMtSmsOnIms_ = smsOnIms;
                ind = ind_;
            }
            if (ind) ind->newSms(RadioIndicationType::UNSOLICITED, pdu);
        }
        return;
    }
    if (const TlvView* t10 = findTlv(tlvs, 0x10); t10 && t10->len >= 5) {
        uint8_t storageType = t10->u8(0);
        uint32_t memIdx = t10->u32(1);
        RLOGI("WMS MT stored: storage=%u index=%u ims=%d", storageType, memIdx, smsOnIms ? 1 : 0);
        TlvWriter rw;
        uint8_t idBuf[5] = {storageType, uint8_t(memIdx), uint8_t(memIdx >> 8), uint8_t(memIdx >> 16), uint8_t(memIdx >> 24)};
        rw.addBytes(0x01, idBuf, sizeof(idBuf));
        rw.addU8(0x10, 0x01);
        auto rr = qmi_.sendRecv(QMI_SVC_WMS, 0x0022, rw.bytes(), 4000);
        if (rr.ok()) {
            auto rtlvs = parseTlvs(rr.tlvPayload.data(), rr.tlvPayload.size());
            if (const TlvView* rt = findTlv(rtlvs, 0x01); rt && rt->len >= 4) {
                uint8_t fmt = rt->u8(1);
                uint16_t pduLen = rt->u16(2);
                if (fmt == 0x06 && 4u + pduLen <= rt->len) {
                    std::vector<uint8_t> pdu(rt->data + 4, rt->data + 4 + pduLen);
                    std::shared_ptr<IRadioMessagingIndication> ind;
                    { std::lock_guard<std::mutex> lk(mu_); lastAckNeeded_ = false; ind = ind_; }
                    if (ind) ind->newSms(RadioIndicationType::UNSOLICITED, pdu);
                }
            }
            TlvWriter dw; dw.addU8(0x01, storageType); dw.addU32(0x10, memIdx); dw.addU8(0x12, 0x01);
            qmi_.sendRecv(QMI_SVC_WMS, 0x0024, dw.bytes(), 4000);
        }
    }
}

ScopedAStatus RadioMessagingImpl::getSmscAddress(int32_t serial) {
    std::string smsc;
    RadioError err = RadioError::REQUEST_NOT_SUPPORTED;
    auto r = qmi_.sendRecv(QMI_SVC_WMS, 0x0034);  // WMS_GET_SMSC_ADDRESS
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 4) {
            uint8_t digitsLen = t->u8(3);
            if (4u + digitsLen <= t->len) {
                smsc.assign(reinterpret_cast<const char*>(t->data + 4), digitsLen);
                err = RadioError::NONE;
            }
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSmscAddressResponse(makeResp(serial, err), smsc);
    return ok();
}

SendSmsResult RadioMessagingImpl::sendGsmPduInternal(
    const std::string& smscHex, const std::string& pduHex, bool forceIms, RadioError* outErr) {
    ensureWmsReady("send");
    auto pdu = hexToBytes(pduHex);
    auto smsc = hexToBytes(smscHex);
    bool useIms = forceIms || isSmsOverImsReady();
    RLOGI("WMS_RAW_SEND req: ims=%d smsc='%s'(%zu) pdu='%s'(%zu)",
          useIms ? 1 : 0, smscHex.c_str(), smsc.size(), pduHex.c_str(), pdu.size());

    auto doSend = [&](bool sendOnIms, bool omitSmsc) -> QmiResult {
        std::vector<uint8_t> raw;
        raw.push_back(0x06);  // format = GW_PP
        std::vector<uint8_t> combined;
        if (!omitSmsc && !smsc.empty()) combined.insert(combined.end(), smsc.begin(), smsc.end());
        else combined.push_back(0x00);
        combined.insert(combined.end(), pdu.begin(), pdu.end());
        uint16_t clen = static_cast<uint16_t>(combined.size());
        raw.push_back(static_cast<uint8_t>(clen & 0xFF));
        raw.push_back(static_cast<uint8_t>((clen >> 8) & 0xFF));
        raw.insert(raw.end(), combined.begin(), combined.end());

        TlvWriter w;
        w.addRaw(0x01, raw);
        if (sendOnIms) w.addU8(0x13, 1);  // sms_on_ims = true
        auto r = qmi_.sendRecv(QMI_SVC_WMS, 0x0020, w.bytes(), 20000);  // WMS_RAW_SEND
        RLOGI("WMS_RAW_SEND(ims=%d omitSmsc=%d clen=%u): ok=%d res=0x%04x err=0x%04x",
              sendOnIms ? 1 : 0, omitSmsc ? 1 : 0, clen, r.transportOk ? 1 : 0, r.res, r.err);
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (!r.ok()) {
            for (const auto& t : tlvs) {
                if (t.type == 0x02) continue;
                RLOGW("WMS_RAW_SEND err TLV 0x%02x len=%u v0=0x%02x v1=0x%02x v2=0x%02x v3=0x%02x",
                      t.type, t.len, t.u8(0), t.u8(1), t.u8(2), t.u8(3));
            }
        }
        return r;
    };

    auto r = doSend(useIms, false);
    // If explicit sms_on_ims=1 failed with cause code (0x0036), retry once without TLV 0x13 (modem domain pref)
    if (!r.ok() && useIms && r.err == 0x0036) {
        RLOGW("WMS_RAW_SEND retrying once without TLV 0x13 (modem domain pref)");
        r = doSend(false, false);
    }

    SendSmsResult res;
    RadioError err = r.ok() ? RadioError::NONE : RadioError::MODEM_ERR;
    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    if (r.ok()) {
        if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 2) res.messageRef = t->u16(0);
        RLOGI("WMS_RAW_SEND SUCCESS messageRef=%d", res.messageRef);
    } else {
        if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 2) res.errorCode = t->u16(0);
    }
    *outErr = err;
    return res;
}

ScopedAStatus RadioMessagingImpl::sendSms(int32_t serial, const GsmSmsMessage& msg) {
    RadioError err = RadioError::MODEM_ERR;
    SendSmsResult res = sendGsmPduInternal(msg.smscPdu, msg.pdu, false, &err);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendSmsResponse(makeResp(serial, err), res);
    return ok();
}

ScopedAStatus RadioMessagingImpl::sendSmsExpectMore(int32_t serial, const GsmSmsMessage& msg) {
    return sendSms(serial, msg);
}

void RadioMessagingImpl::sendWmsAckInternal(bool success) {
    uint32_t txId = 0;
    bool ackNeeded = false, onIms = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        txId = lastTxId_; ackNeeded = lastAckNeeded_; onIms = lastMtSmsOnIms_;
        lastAckNeeded_ = false;
    }
    if (!ackNeeded) return;
    TlvWriter w;
    uint8_t info[6] = {
        uint8_t(txId), uint8_t(txId >> 8), uint8_t(txId >> 16), uint8_t(txId >> 24),
        0x01,  // WMS_MESSAGE_PROTOCOL_WCDMA (3GPP GW_PP)
        uint8_t(success ? 1 : 0),
    };
    w.addBytes(0x01, info, sizeof(info));
    if (onIms) w.addU8(0x12, 1);  // sms_on_ims = true
    auto r = qmi_.sendRecv(QMI_SVC_WMS, 0x0037, w.bytes(), 4000);  // WMS_SEND_ACK
    RLOGI("WMS_SEND_ACK(txId=0x%08x ok=%d ims=%d): transport=%d res=0x%04x err=0x%04x",
          txId, success ? 1 : 0, onIms ? 1 : 0, r.transportOk ? 1 : 0, r.res, r.err);
}

ScopedAStatus RadioMessagingImpl::acknowledgeLastIncomingGsmSms(
    int32_t serial, bool success, SmsAcknowledgeFailCause) {
    sendWmsAckInternal(success);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->acknowledgeLastIncomingGsmSmsResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioMessagingImpl::acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success, const std::string&) {
    sendWmsAckInternal(success);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->acknowledgeIncomingGsmSmsWithPduResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::acknowledgeLastIncomingCdmaSms(int32_t serial, const CdmaSmsAck&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->acknowledgeLastIncomingCdmaSmsResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::deleteSmsOnRuim(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->deleteSmsOnRuimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioMessagingImpl::deleteSmsOnSim(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->deleteSmsOnSimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioMessagingImpl::getCdmaBroadcastConfig(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCdmaBroadcastConfigResponse(makeResp(serial), {});
    return ok();
}
ScopedAStatus RadioMessagingImpl::getGsmBroadcastConfig(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getGsmBroadcastConfigResponse(makeResp(serial), {});
    return ok();
}
ScopedAStatus RadioMessagingImpl::reportSmsMemoryStatus(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->reportSmsMemoryStatusResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::responseAcknowledgement() { return ok(); }
ScopedAStatus RadioMessagingImpl::sendCdmaSms(int32_t serial, const CdmaSmsMessage&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendCdmaSmsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), SendSmsResult{});
    return ok();
}
ScopedAStatus RadioMessagingImpl::sendCdmaSmsExpectMore(int32_t serial, const CdmaSmsMessage&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendCdmaSmsExpectMoreResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), SendSmsResult{});
    return ok();
}
ScopedAStatus RadioMessagingImpl::sendImsSms(int32_t serial, const ImsSmsMessage& msg) {
    if (!msg.gsmMessage.empty()) {
        RadioError err = RadioError::MODEM_ERR;
        SendSmsResult res = sendGsmPduInternal(msg.gsmMessage[0].smscPdu, msg.gsmMessage[0].pdu, true, &err);
        std::lock_guard<std::mutex> lk(mu_);
        if (resp_) resp_->sendImsSmsResponse(makeResp(serial, err), res);
        return ok();
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendImsSmsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), SendSmsResult{});
    return ok();
}
ScopedAStatus RadioMessagingImpl::setCdmaBroadcastActivation(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCdmaBroadcastActivationResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::setCdmaBroadcastConfig(int32_t serial, const std::vector<CdmaBroadcastSmsConfigInfo>&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCdmaBroadcastConfigResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::setGsmBroadcastActivation(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setGsmBroadcastActivationResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::setGsmBroadcastConfig(int32_t serial, const std::vector<GsmBroadcastSmsConfigInfo>&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setGsmBroadcastConfigResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioMessagingImpl::setSmscAddress(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSmscAddressResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioMessagingImpl::writeSmsToRuim(int32_t serial, const CdmaSmsWriteArgs&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->writeSmsToRuimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioMessagingImpl::writeSmsToSim(int32_t serial, const SmsWriteArgs&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->writeSmsToSimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}

}  // namespace g0345d::radio
