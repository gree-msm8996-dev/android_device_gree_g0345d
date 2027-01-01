#include "ImsDcmManager.h"
#include "RadioHal.h"

#include <android/binder_interface_utils.h>
#include <cstdlib>

// Vendor/platform libbinder_ndk entry points (not exposed in public NDK headers).
extern "C" {
void ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

using namespace g0345d::radio;

template <typename T>
static bool registerService(const std::shared_ptr<T>& svc, const std::string& instance) {
    std::string fqName = std::string(T::descriptor) + "/" + instance;
    binder_status_t st = AServiceManager_addService(svc->asBinder().get(), fqName.c_str());
    if (st != STATUS_OK) {
        RLOGE("Failed to register %s (status=%d)", fqName.c_str(), st);
        return false;
    }
    RLOGI("Registered %s", fqName.c_str());
    return true;
}

int main() {
    RLOGI("Starting G0345D Radio AIDL v3 HAL (QMI-over-QRTR)...");

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    QmiClient qmi;
    if (!qmi.init(30)) {
        RLOGE("QmiClient init failed; exiting so init can retry");
        return 1;
    }

    auto radioConfig    = ndk::SharedRefBase::make<RadioConfigImpl>(qmi);
    auto radioModem     = ndk::SharedRefBase::make<RadioModemImpl>(qmi);
    auto radioSim       = ndk::SharedRefBase::make<RadioSimImpl>(qmi);
    auto radioNetwork   = ndk::SharedRefBase::make<RadioNetworkImpl>(qmi);
    auto radioData      = ndk::SharedRefBase::make<RadioDataImpl>(qmi);
    auto imsDcm         = std::make_unique<ImsDcmManager>(qmi, [&radioData]() {
        return radioData->ensureDataPortReady();
    });
    auto radioVoice     = ndk::SharedRefBase::make<RadioVoiceImpl>(qmi, imsDcm.get());
    auto radioMessaging = ndk::SharedRefBase::make<RadioMessagingImpl>(qmi, imsDcm.get());
    auto radioIms       = ndk::SharedRefBase::make<RadioImsImpl>(qmi);

    qmi.setIndicationCallback([&](uint32_t svc, uint16_t msgId, const std::vector<uint8_t>& tlv) {
        if (svc == QMI_SVC_DMS && msgId == 0x0001) {
            auto tlvs = parseTlvs(tlv.data(), tlv.size());
            // DMS Event Report: 0x14 operating mode (0=ONLINE)
            if (const TlvView* t = findTlv(tlvs, 0x14); t && t->len >= 1) {
                radioModem->notifyRadioState(t->u8(0) == 0 ? RadioState::ON : RadioState::OFF);
            }
        } else if (svc == QMI_SVC_UIM && msgId == 0x0032) {
            RLOGI("UIM_STATUS_CHANGE_IND received");
            radioConfig->notifySimSlotsChanged();
            radioSim->notifySimStatusChanged();
            radioMessaging->ensureWmsReady("uim-ind");
        } else if (svc == QMI_SVC_NAS && (msgId == 0x0024 || msgId == 0x004E)) {
            radioNetwork->notifyNetworkStateChanged();
        } else if (svc == QMI_SVC_NAS && msgId == 0x0051) {
            radioNetwork->notifySignalStrengthInd(tlv);
        } else if (svc == QMI_SVC_VOICE && msgId == 0x002E) {
            radioVoice->notifyCallStateChanged();
        } else if (svc == QMI_SVC_WMS) {
            radioMessaging->handleWmsIndication(msgId, tlv);
        } else if (svc == QMI_SVC_IMSA) {
            imsDcm->handleImsaIndication(msgId, tlv);
            radioMessaging->ensureWmsReady("imsa-ind");
        }
    });

    qmi.registerIndications();
    imsDcm->start();

    bool allOk = true;
    allOk &= registerService(radioConfig,    "default");
    allOk &= registerService(radioModem,     "slot1");
    allOk &= registerService(radioSim,       "slot1");
    allOk &= registerService(radioNetwork,   "slot1");
    allOk &= registerService(radioData,      "slot1");
    allOk &= registerService(radioVoice,     "slot1");
    allOk &= registerService(radioMessaging, "slot1");

    // IRadioIms is a compatibility interface; never take down the core radio
    // stack if the service manager rejects it (e.g. stale VINTF cache).
    if (!registerService(radioIms, "slot1")) {
        RLOGW("IRadioIms registration failed; core radio services remain active");
    }

    if (!allOk) {
        RLOGE("One or more core Radio AIDL services failed to register");
        return 1;
    }

    RLOGI("Core Radio AIDL services registered and ready.");
    ABinderProcess_joinThreadPool();
    return 0;
}
