#pragma once

#include "QmiClient.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace g0345d::radio {

// Persistent QMI_IMSDCM (QRTR service=770, v=1, i=0) server + IMSS/IMSA VoLTE manager.
// Keeps the modem's internal IMS/VoLTE/SMS-over-IMS stack registered over LTE by
// activating the requested 'ims' WDS PDN (mux_id = 4 + local_id) and reporting the
// assigned IP back to MPSS.
class ImsDcmManager {
public:
    using EnsureDataPortFn = std::function<bool()>;

    ImsDcmManager(QmiClient& qmi, EnsureDataPortFn ensureDataPort);
    ~ImsDcmManager();

    ImsDcmManager(const ImsDcmManager&) = delete;
    ImsDcmManager& operator=(const ImsDcmManager&) = delete;

    void start();
    void stop();

    void handleImsaIndication(uint16_t msgId, const std::vector<uint8_t>& tlv);
    void setVoLteEnabled(bool enabled);

    bool isImsRegistered() const { return imsRegStatus_.load() == 2; }
    bool isVoLteAvailable() const { return imsRegStatus_.load() == 2 && voipStatus_.load() == 2; }
    bool isSmsOverImsAvailable() const { return imsRegStatus_.load() == 2 && smsStatus_.load() == 2; }
    bool isVoLteUserEnabled() const { return volteUserEnabled_.load(); }

private:
    struct ActivePdn {
        bool used = false;
        uint8_t localId = 0;
        uint32_t origConnId = 0;
        uint32_t subId = 0;
        int wdsFd = -1;
        uint16_t wdsTxn = 1;
        uint32_t pktHandle = 0;
        uint32_t afImsd = 1;  // 0=IPv4, 1=IPv6
        std::string addrStr;
    };

    void enableVoLteProvisioning();
    void queryInitialImsaStatus();
    void serverLoop();
    void ipcServerLoop();
    std::string formatIpcStateLine() const;
    void broadcastIpcState();
    bool startWdsPdn(const std::string& apn, uint8_t muxId, uint8_t ipFam, ActivePdn& pdn);
    void stopWdsPdnLocked(ActivePdn& pdn);
    void logImsaState(const char* src);

    QmiClient& qmi_;
    EnsureDataPortFn ensureDataPort_;

    std::atomic<bool> running_{false};
    std::atomic<bool> volteUserEnabled_{true};
    std::atomic<uint32_t> imsRegStatus_{0};
    std::atomic<uint32_t> voipStatus_{0};
    std::atomic<uint32_t> smsStatus_{0};

    int imsdFd_ = -1;
    std::thread serverThread_;
    uint16_t indTxn_ = 1;

    int ipcListenFd_ = -1;
    std::thread ipcThread_;
    std::mutex ipcClientsMu_;
    std::vector<int> ipcClients_;

    std::mutex pdnMu_;
    ActivePdn pdns_[4];
};

}  // namespace g0345d::radio
