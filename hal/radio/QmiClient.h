#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <linux/qrtr.h>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace g0345d::radio {

// Well-known QMI service IDs
constexpr uint32_t QMI_SVC_WDS   = 1;
constexpr uint32_t QMI_SVC_DMS   = 2;
constexpr uint32_t QMI_SVC_NAS   = 3;
constexpr uint32_t QMI_SVC_WMS   = 5;
constexpr uint32_t QMI_SVC_VOICE = 9;
constexpr uint32_t QMI_SVC_UIM   = 11;
constexpr uint32_t QMI_SVC_IMSS  = 18;
constexpr uint32_t QMI_SVC_WDA   = 26;
constexpr uint32_t QMI_SVC_IMSA  = 33;
constexpr uint32_t QMI_SVC_DPM   = 47;

// TLV builder helper
class TlvWriter {
public:
    void addU8(uint8_t type, uint8_t val);
    void addU16(uint8_t type, uint16_t val);
    void addU32(uint8_t type, uint32_t val);
    void addU64(uint8_t type, uint64_t val);
    void addBytes(uint8_t type, const uint8_t* data, size_t len);
    void addRaw(uint8_t type, const std::vector<uint8_t>& data);
    const std::vector<uint8_t>& bytes() const { return buf_; }
    bool empty() const { return buf_.empty(); }
private:
    std::vector<uint8_t> buf_;
};

// TLV parser helper
struct TlvView {
    uint8_t type;
    const uint8_t* data;
    uint16_t len;

    uint8_t u8(size_t off = 0) const { return (off < len) ? data[off] : 0; }
    int8_t i8(size_t off = 0) const { return static_cast<int8_t>(u8(off)); }
    uint16_t u16(size_t off = 0) const {
        return (off + 2 <= len) ? static_cast<uint16_t>(data[off] | (data[off + 1] << 8)) : 0;
    }
    int16_t i16(size_t off = 0) const { return static_cast<int16_t>(u16(off)); }
    uint32_t u32(size_t off = 0) const {
        return (off + 4 <= len)
                   ? (static_cast<uint32_t>(data[off]) |
                      (static_cast<uint32_t>(data[off + 1]) << 8) |
                      (static_cast<uint32_t>(data[off + 2]) << 16) |
                      (static_cast<uint32_t>(data[off + 3]) << 24))
                   : 0;
    }
    int32_t i32(size_t off = 0) const { return static_cast<int32_t>(u32(off)); }
    uint64_t u64(size_t off = 0) const {
        return (off + 8 <= len)
                   ? (static_cast<uint64_t>(u32(off)) | (static_cast<uint64_t>(u32(off + 4)) << 32))
                   : 0;
    }
    std::string str() const {
        return std::string(reinterpret_cast<const char*>(data), len);
    }
};

std::vector<TlvView> parseTlvs(const uint8_t* buf, size_t len);
const TlvView* findTlv(const std::vector<TlvView>& tlvs, uint8_t type);
bool parseResultTlv(const std::vector<TlvView>& tlvs, uint16_t* outRes, uint16_t* outErr);

using IndCallback = std::function<void(uint32_t svc, uint16_t msgId, const std::vector<uint8_t>& tlvPayload)>;

struct QmiResult {
    bool transportOk = false;
    uint16_t res = 0xFFFF;
    uint16_t err = 0xFFFF;
    std::vector<uint8_t> tlvPayload;

    bool ok() const { return transportOk && res == 0; }
};

class QmiClient {
public:
    QmiClient();
    ~QmiClient();

    QmiClient(const QmiClient&) = delete;
    QmiClient& operator=(const QmiClient&) = delete;

    // Discovers MPSS QRTR services (DMS, UIM, NAS, WMS, VOICE, WDS) with retries.
    // Opens one AF_QIPCRTR socket per service and starts background poll() reader thread.
    bool init(int maxWaitSec = 30);
    void shutdown();

    bool hasService(uint32_t svc) const;
    bool getServiceAddr(uint32_t svc, struct sockaddr_qrtr* out) const;

    void setIndicationCallback(IndCallback cb);

    // Thread-safe synchronous QMI request/response.
    QmiResult sendRecv(uint32_t svc, uint16_t msgId,
                       const std::vector<uint8_t>& reqTlv = {},
                       int timeoutMs = 4000);

    // Registers common unsolicited indications for DMS, UIM, NAS, WMS, VOICE.
    void registerIndications();

private:
    struct ServiceChannel {
        uint32_t svc = 0;
        int fd = -1;
        struct sockaddr_qrtr addr{};
        uint16_t nextTxn = 1;
        std::mutex txMu;
    };

    struct PendingTxn {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        std::vector<uint8_t> tlvPayload;
    };

    static uint64_t txnKey(uint32_t svc, uint16_t txn) {
        return (static_cast<uint64_t>(svc) << 16) | txn;
    }

    int lookupServices(std::map<uint32_t, struct sockaddr_qrtr>& out);
    void readerLoop();
    void indLoop();
    void handlePacket(uint32_t svc, const uint8_t* data, size_t len);

    struct IndEvent {
        uint32_t svc = 0;
        uint16_t msgId = 0;
        std::vector<uint8_t> payload;
    };

    mutable std::mutex stateMu_;
    std::map<uint32_t, ServiceChannel*> channels_;

    std::mutex pendingMu_;
    std::map<uint64_t, std::shared_ptr<PendingTxn>> pending_;

    std::mutex cbMu_;
    IndCallback indCb_;

    std::mutex indMu_;
    std::condition_variable indCv_;
    std::deque<IndEvent> indQueue_;

    std::atomic<bool> running_{false};
    std::thread readerThread_;
    std::thread indThread_;
    int wakePipe_[2]{-1, -1};
};

// Utility: convert bytes to uppercase hex string
std::string bytesToHex(const uint8_t* data, size_t len);
// Utility: convert hex string to bytes
std::vector<uint8_t> hexToBytes(const std::string& hex);
// Utility: mask sensitive serial number for logs
std::string maskSerial(const std::string& s);

}  // namespace g0345d::radio
