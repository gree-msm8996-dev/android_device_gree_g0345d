#pragma once

#include "QmiClient.h"

#include <aidl/android/hardware/radio/RadioError.h>
#include <aidl/android/hardware/radio/RadioIndicationType.h>
#include <aidl/android/hardware/radio/RadioResponseInfo.h>
#include <aidl/android/hardware/radio/RadioResponseType.h>
#include <aidl/android/hardware/radio/AccessNetwork.h>
#include <aidl/android/hardware/radio/ims/BnRadioIms.h>
#include <aidl/android/hardware/radio/ims/EpsFallbackReason.h>
#include <aidl/android/hardware/radio/ims/IRadioImsIndication.h>
#include <aidl/android/hardware/radio/ims/IRadioImsResponse.h>
#include <aidl/android/hardware/radio/ims/ImsCall.h>
#include <aidl/android/hardware/radio/ims/ImsRegistration.h>
#include <aidl/android/hardware/radio/ims/ImsStreamDirection.h>
#include <aidl/android/hardware/radio/ims/ImsStreamType.h>
#include <aidl/android/hardware/radio/ims/ImsTrafficType.h>
#include <aidl/android/hardware/radio/ims/SrvccCall.h>
#include <aidl/android/hardware/radio/RadioTechnology.h>
#include <aidl/android/hardware/radio/config/BnRadioConfig.h>
#include <aidl/android/hardware/radio/config/IRadioConfigIndication.h>
#include <aidl/android/hardware/radio/config/IRadioConfigResponse.h>
#include <aidl/android/hardware/radio/data/BnRadioData.h>
#include <aidl/android/hardware/radio/data/IRadioDataIndication.h>
#include <aidl/android/hardware/radio/data/IRadioDataResponse.h>
#include <aidl/android/hardware/radio/data/SetupDataCallResult.h>
#include <aidl/android/hardware/radio/messaging/BnRadioMessaging.h>
#include <aidl/android/hardware/radio/messaging/IRadioMessagingIndication.h>
#include <aidl/android/hardware/radio/messaging/IRadioMessagingResponse.h>
#include <aidl/android/hardware/radio/modem/BnRadioModem.h>
#include <aidl/android/hardware/radio/modem/IRadioModemIndication.h>
#include <aidl/android/hardware/radio/modem/IRadioModemResponse.h>
#include <aidl/android/hardware/radio/modem/RadioState.h>
#include <aidl/android/hardware/radio/network/BnRadioNetwork.h>
#include <aidl/android/hardware/radio/network/IRadioNetworkIndication.h>
#include <aidl/android/hardware/radio/network/IRadioNetworkResponse.h>
#include <aidl/android/hardware/radio/sim/BnRadioSim.h>
#include <aidl/android/hardware/radio/sim/IRadioSimIndication.h>
#include <aidl/android/hardware/radio/sim/IRadioSimResponse.h>
#include <aidl/android/hardware/radio/voice/BnRadioVoice.h>
#include <aidl/android/hardware/radio/voice/IRadioVoiceIndication.h>
#include <aidl/android/hardware/radio/voice/IRadioVoiceResponse.h>

#include <android/log.h>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#define RLOG_TAG "RadioG0345D"
#define RLOGI(...) __android_log_print(ANDROID_LOG_INFO,  RLOG_TAG, __VA_ARGS__)
#define RLOGW(...) __android_log_print(ANDROID_LOG_WARN,  RLOG_TAG, __VA_ARGS__)
#define RLOGE(...) __android_log_print(ANDROID_LOG_ERROR, RLOG_TAG, __VA_ARGS__)

namespace g0345d::radio {

using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::aidl::android::hardware::radio::RadioResponseInfo;
using ::aidl::android::hardware::radio::RadioResponseType;
using ::aidl::android::hardware::radio::RadioTechnology;
using ::aidl::android::hardware::radio::modem::RadioState;
using ::ndk::ScopedAStatus;

inline RadioResponseInfo makeResp(int32_t serial, RadioError err = RadioError::NONE) {
    RadioResponseInfo info;
    info.type = RadioResponseType::SOLICITED;
    info.serial = serial;
    info.error = err;
    return info;
}

inline ScopedAStatus ok() {
    return ScopedAStatus::ok();
}

// Helper: query QMI UIM_GET_CARD_STATUS (0x002F) into simplified slot info
struct ParsedUimApp {
    uint8_t appType = 0;
    uint8_t appState = 0;
    uint8_t persoState = 0;
    uint8_t persoFeature = 0;
    std::string aidHex;
    uint8_t pin1State = 0;
    uint8_t pin2State = 0;
    bool upinReplaced = false;
};

struct ParsedUimSlot {
    uint8_t cardState = 0;  // 0=ABSENT, 1=PRESENT, 2=ERROR
    uint8_t upinState = 0;
    uint8_t errorCode = 0;
    std::vector<ParsedUimApp> apps;
};

struct ParsedCardStatus {
    bool ok = false;
    uint16_t gwPrimaryIdx = 0xFFFF;
    uint16_t c1xPrimaryIdx = 0xFFFF;
    uint16_t gwSecondaryIdx = 0xFFFF;
    uint16_t c1xSecondaryIdx = 0xFFFF;
    std::vector<ParsedUimSlot> slots;
};

ParsedCardStatus queryQmiCardStatus(QmiClient& qmi);
std::string queryQmiAtr(QmiClient& qmi, uint8_t slot1Based = 1);
bool ensurePrimaryGwProvisioned(QmiClient& qmi, const ParsedCardStatus& cs);
std::string queryQmiIccid(QmiClient& qmi);
std::string queryQmiImsi(QmiClient& qmi, const std::string& aidHex);

// Helper: read DMS operating mode (0=ONLINE, 1=LOW_POWER, 5=SHUTTING_DOWN, ...)
RadioState queryQmiRadioState(QmiClient& qmi);

// Shared service declarations
class RadioConfigImpl : public ::aidl::android::hardware::radio::config::BnRadioConfig {
public:
    explicit RadioConfigImpl(QmiClient& qmi);
    ScopedAStatus getHalDeviceCapabilities(int32_t serial) override;
    ScopedAStatus getNumOfLiveModems(int32_t serial) override;
    ScopedAStatus getPhoneCapability(int32_t serial) override;
    ScopedAStatus getSimSlotsStatus(int32_t serial) override;
    ScopedAStatus setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) override;
    ScopedAStatus setPreferredDataModem(int32_t serial, int8_t modemId) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::config::IRadioConfigResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::config::IRadioConfigIndication>& ind) override;
    ScopedAStatus setSimSlotsMapping(
        int32_t serial,
        const std::vector<::aidl::android::hardware::radio::config::SlotPortMapping>& slotMap) override;
    ScopedAStatus getSimultaneousCallingSupport(int32_t serial) override;

    void notifySimSlotsChanged();

private:
    QmiClient& qmi_;
    std::mutex mu_;
    std::shared_ptr<::aidl::android::hardware::radio::config::IRadioConfigResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::config::IRadioConfigIndication> ind_;
};

class RadioModemImpl : public ::aidl::android::hardware::radio::modem::BnRadioModem {
public:
    explicit RadioModemImpl(QmiClient& qmi);
    ScopedAStatus enableModem(int32_t serial, bool on) override;
    ScopedAStatus getBasebandVersion(int32_t serial) override;
    ScopedAStatus getDeviceIdentity(int32_t serial) override;
    ScopedAStatus getHardwareConfig(int32_t serial) override;
    ScopedAStatus getModemActivityInfo(int32_t serial) override;
    ScopedAStatus getModemStackStatus(int32_t serial) override;
    ScopedAStatus getRadioCapability(int32_t serial) override;
    ScopedAStatus nvReadItem(int32_t serial, ::aidl::android::hardware::radio::modem::NvItem itemId) override;
    ScopedAStatus nvResetConfig(int32_t serial, ::aidl::android::hardware::radio::modem::ResetNvType resetType) override;
    ScopedAStatus nvWriteCdmaPrl(int32_t serial, const std::vector<uint8_t>& prl) override;
    ScopedAStatus nvWriteItem(int32_t serial, const ::aidl::android::hardware::radio::modem::NvWriteItem& item) override;
    ScopedAStatus requestShutdown(int32_t serial) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendDeviceState(int32_t serial, ::aidl::android::hardware::radio::modem::DeviceStateType type, bool state) override;
    ScopedAStatus setRadioCapability(int32_t serial, const ::aidl::android::hardware::radio::modem::RadioCapability& rc) override;
    ScopedAStatus setRadioPower(int32_t serial, bool powerOn, bool forEmergencyCall, bool preferredForEmergencyCall) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::modem::IRadioModemResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::modem::IRadioModemIndication>& ind) override;
    ScopedAStatus getImei(int32_t serial) override;

    void notifyRadioState(RadioState state);

private:
    QmiClient& qmi_;
    std::mutex mu_;
    std::shared_ptr<::aidl::android::hardware::radio::modem::IRadioModemResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::modem::IRadioModemIndication> ind_;
    RadioState state_ = RadioState::OFF;
};

class RadioSimImpl : public ::aidl::android::hardware::radio::sim::BnRadioSim {
public:
    explicit RadioSimImpl(QmiClient& qmi);
    ScopedAStatus areUiccApplicationsEnabled(int32_t serial) override;
    ScopedAStatus changeIccPin2ForApp(int32_t serial, const std::string& oldPin2, const std::string& newPin2, const std::string& aid) override;
    ScopedAStatus changeIccPinForApp(int32_t serial, const std::string& oldPin, const std::string& newPin, const std::string& aid) override;
    ScopedAStatus enableUiccApplications(int32_t serial, bool enable) override;
    ScopedAStatus getAllowedCarriers(int32_t serial) override;
    ScopedAStatus getCdmaSubscription(int32_t serial) override;
    ScopedAStatus getCdmaSubscriptionSource(int32_t serial) override;
    ScopedAStatus getFacilityLockForApp(int32_t serial, const std::string& facility, const std::string& password, int32_t serviceClass, const std::string& appId) override;
    ScopedAStatus getIccCardStatus(int32_t serial) override;
    ScopedAStatus getImsiForApp(int32_t serial, const std::string& aid) override;
    ScopedAStatus getSimPhonebookCapacity(int32_t serial) override;
    ScopedAStatus getSimPhonebookRecords(int32_t serial) override;
    ScopedAStatus iccCloseLogicalChannel(int32_t serial, int32_t channelId) override;
    ScopedAStatus iccIoForApp(int32_t serial, const ::aidl::android::hardware::radio::sim::IccIo& iccIo) override;
    ScopedAStatus iccOpenLogicalChannel(int32_t serial, const std::string& aid, int32_t p2) override;
    ScopedAStatus iccTransmitApduBasicChannel(int32_t serial, const ::aidl::android::hardware::radio::sim::SimApdu& message) override;
    ScopedAStatus iccTransmitApduLogicalChannel(int32_t serial, const ::aidl::android::hardware::radio::sim::SimApdu& message) override;
    ScopedAStatus reportStkServiceIsRunning(int32_t serial) override;
    ScopedAStatus requestIccSimAuthentication(int32_t serial, int32_t authContext, const std::string& authData, const std::string& aid) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendEnvelope(int32_t serial, const std::string& contents) override;
    ScopedAStatus sendEnvelopeWithStatus(int32_t serial, const std::string& contents) override;
    ScopedAStatus sendTerminalResponseToSim(int32_t serial, const std::string& contents) override;
    ScopedAStatus setAllowedCarriers(int32_t serial, const ::aidl::android::hardware::radio::sim::CarrierRestrictions& carriers, ::aidl::android::hardware::radio::sim::SimLockMultiSimPolicy multiSimPolicy) override;
    ScopedAStatus setCarrierInfoForImsiEncryption(int32_t serial, const ::aidl::android::hardware::radio::sim::ImsiEncryptionInfo& info) override;
    ScopedAStatus setCdmaSubscriptionSource(int32_t serial, ::aidl::android::hardware::radio::sim::CdmaSubscriptionSource cdmaSub) override;
    ScopedAStatus setFacilityLockForApp(int32_t serial, const std::string& facility, bool lockState, const std::string& password, int32_t serviceClass, const std::string& appId) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::sim::IRadioSimResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::sim::IRadioSimIndication>& ind) override;
    ScopedAStatus setSimCardPower(int32_t serial, ::aidl::android::hardware::radio::sim::CardPowerState powerUp) override;
    ScopedAStatus setUiccSubscription(int32_t serial, const ::aidl::android::hardware::radio::sim::SelectUiccSub& uiccSub) override;
    ScopedAStatus supplyIccPin2ForApp(int32_t serial, const std::string& pin2, const std::string& aid) override;
    ScopedAStatus supplyIccPinForApp(int32_t serial, const std::string& pin, const std::string& aid) override;
    ScopedAStatus supplyIccPuk2ForApp(int32_t serial, const std::string& puk2, const std::string& pin2, const std::string& aid) override;
    ScopedAStatus supplyIccPukForApp(int32_t serial, const std::string& puk, const std::string& pin, const std::string& aid) override;
    ScopedAStatus supplySimDepersonalization(int32_t serial, ::aidl::android::hardware::radio::sim::PersoSubstate persoType, const std::string& controlKey) override;
    ScopedAStatus updateSimPhonebookRecords(int32_t serial, const ::aidl::android::hardware::radio::sim::PhonebookRecordInfo& recordInfo) override;
    ScopedAStatus iccCloseLogicalChannelWithSessionInfo(int32_t serial, const ::aidl::android::hardware::radio::sim::SessionInfo& sessionInfo) override;

    void notifySimStatusChanged();

private:
    QmiClient& qmi_;
    std::mutex mu_;
    std::shared_ptr<::aidl::android::hardware::radio::sim::IRadioSimResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::sim::IRadioSimIndication> ind_;
};

class RadioImsImpl : public ::aidl::android::hardware::radio::ims::BnRadioIms {
public:
    explicit RadioImsImpl(QmiClient& qmi);
    ScopedAStatus setSrvccCallInfo(
        int32_t serial,
        const std::vector<::aidl::android::hardware::radio::ims::SrvccCall>& srvccCalls) override;
    ScopedAStatus updateImsRegistrationInfo(
        int32_t serial,
        const ::aidl::android::hardware::radio::ims::ImsRegistration& imsRegistration) override;
    ScopedAStatus startImsTraffic(
        int32_t serial, int32_t token,
        ::aidl::android::hardware::radio::ims::ImsTrafficType imsTrafficType,
        ::aidl::android::hardware::radio::AccessNetwork accessNetworkType,
        ::aidl::android::hardware::radio::ims::ImsCall::Direction trafficDirection) override;
    ScopedAStatus stopImsTraffic(int32_t serial, int32_t token) override;
    ScopedAStatus triggerEpsFallback(
        int32_t serial,
        ::aidl::android::hardware::radio::ims::EpsFallbackReason reason) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsIndication>& ind) override;
    ScopedAStatus sendAnbrQuery(
        int32_t serial,
        ::aidl::android::hardware::radio::ims::ImsStreamType mediaType,
        ::aidl::android::hardware::radio::ims::ImsStreamDirection direction,
        int32_t bitsPerSecond) override;
    ScopedAStatus updateImsCallStatus(
        int32_t serial,
        const std::vector<::aidl::android::hardware::radio::ims::ImsCall>& imsCalls) override;

private:
    std::mutex mu_;
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsIndication> ind_;
};

class RadioNetworkImpl : public ::aidl::android::hardware::radio::network::BnRadioNetwork {
public:
    explicit RadioNetworkImpl(QmiClient& qmi);
    ScopedAStatus getAllowedNetworkTypesBitmap(int32_t serial) override;
    ScopedAStatus getAvailableBandModes(int32_t serial) override;
    ScopedAStatus getAvailableNetworks(int32_t serial) override;
    ScopedAStatus getBarringInfo(int32_t serial) override;
    ScopedAStatus getCdmaRoamingPreference(int32_t serial) override;
    ScopedAStatus getCellInfoList(int32_t serial) override;
    ScopedAStatus getDataRegistrationState(int32_t serial) override;
    ScopedAStatus getImsRegistrationState(int32_t serial) override;
    ScopedAStatus getNetworkSelectionMode(int32_t serial) override;
    ScopedAStatus getOperator(int32_t serial) override;
    ScopedAStatus getSignalStrength(int32_t serial) override;
    ScopedAStatus getSystemSelectionChannels(int32_t serial) override;
    ScopedAStatus getVoiceRadioTechnology(int32_t serial) override;
    ScopedAStatus getVoiceRegistrationState(int32_t serial) override;
    ScopedAStatus isNrDualConnectivityEnabled(int32_t serial) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus setAllowedNetworkTypesBitmap(int32_t serial, int32_t bitmap) override;
    ScopedAStatus setBandMode(int32_t serial, ::aidl::android::hardware::radio::network::RadioBandMode mode) override;
    ScopedAStatus setBarringPassword(int32_t serial, const std::string& facility, const std::string& oldPassword, const std::string& newPassword) override;
    ScopedAStatus setCdmaRoamingPreference(int32_t serial, ::aidl::android::hardware::radio::network::CdmaRoamingType type) override;
    ScopedAStatus setCellInfoListRate(int32_t serial, int32_t rate) override;
    ScopedAStatus setIndicationFilter(int32_t serial, int32_t filter) override;
    ScopedAStatus setLinkCapacityReportingCriteria(int32_t serial, int32_t hystMs, int32_t hystDl, int32_t hystUl, const std::vector<int32_t>& dl, const std::vector<int32_t>& ul, ::aidl::android::hardware::radio::AccessNetwork an) override;
    ScopedAStatus setLocationUpdates(int32_t serial, bool enable) override;
    ScopedAStatus setNetworkSelectionModeAutomatic(int32_t serial) override;
    ScopedAStatus setNetworkSelectionModeManual(int32_t serial, const std::string& opNumeric, ::aidl::android::hardware::radio::AccessNetwork ran) override;
    ScopedAStatus setNrDualConnectivityState(int32_t serial, ::aidl::android::hardware::radio::network::NrDualConnectivityState state) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::network::IRadioNetworkResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::network::IRadioNetworkIndication>& ind) override;
    ScopedAStatus setSignalStrengthReportingCriteria(int32_t serial, const std::vector<::aidl::android::hardware::radio::network::SignalThresholdInfo>& infos) override;
    ScopedAStatus setSuppServiceNotifications(int32_t serial, bool enable) override;
    ScopedAStatus setSystemSelectionChannels(int32_t serial, bool specify, const std::vector<::aidl::android::hardware::radio::network::RadioAccessSpecifier>& specs) override;
    ScopedAStatus startNetworkScan(int32_t serial, const ::aidl::android::hardware::radio::network::NetworkScanRequest& req) override;
    ScopedAStatus stopNetworkScan(int32_t serial) override;
    ScopedAStatus supplyNetworkDepersonalization(int32_t serial, const std::string& netPin) override;
    ScopedAStatus setUsageSetting(int32_t serial, ::aidl::android::hardware::radio::network::UsageSetting usageSetting) override;
    ScopedAStatus getUsageSetting(int32_t serial) override;
    ScopedAStatus setEmergencyMode(int32_t serial, ::aidl::android::hardware::radio::network::EmergencyMode type) override;
    ScopedAStatus triggerEmergencyNetworkScan(int32_t serial, const ::aidl::android::hardware::radio::network::EmergencyNetworkScanTrigger& req) override;
    ScopedAStatus cancelEmergencyNetworkScan(int32_t serial, bool resetScan) override;
    ScopedAStatus exitEmergencyMode(int32_t serial) override;
    ScopedAStatus setNullCipherAndIntegrityEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus isNullCipherAndIntegrityEnabled(int32_t serial) override;
    ScopedAStatus isN1ModeEnabled(int32_t serial) override;
    ScopedAStatus setN1ModeEnabled(int32_t serial, bool enable) override;
    ScopedAStatus isCellularIdentifierTransparencyEnabled(int32_t serial) override;
    ScopedAStatus setCellularIdentifierTransparencyEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus setSecurityAlgorithmsUpdatedEnabled(int32_t serial, bool enable) override;
    ScopedAStatus isSecurityAlgorithmsUpdatedEnabled(int32_t serial) override;

    void notifyNetworkStateChanged();
    void notifySignalStrengthInd(const std::vector<uint8_t>& tlvPayload);

private:
    ::aidl::android::hardware::radio::network::RegStateResult queryRegState(bool isData);
    ::aidl::android::hardware::radio::network::SignalStrength buildSignalStrength(const std::vector<TlvView>& tlvs);

    QmiClient& qmi_;
    std::mutex mu_;
    std::shared_ptr<::aidl::android::hardware::radio::network::IRadioNetworkResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::network::IRadioNetworkIndication> ind_;
    int32_t allowedNetworkTypes_ = 0x3F0EF;  // GSM|WCDMA|HSPA|LTE default
    ::aidl::android::hardware::radio::network::UsageSetting usageSetting_{};
};

class RadioDataImpl : public ::aidl::android::hardware::radio::data::BnRadioData {
public:
    explicit RadioDataImpl(QmiClient& qmi);
    ScopedAStatus allocatePduSessionId(int32_t serial) override;
    ScopedAStatus cancelHandover(int32_t serial, int32_t callId) override;
    ScopedAStatus deactivateDataCall(int32_t serial, int32_t cid, ::aidl::android::hardware::radio::data::DataRequestReason reason) override;
    ScopedAStatus getDataCallList(int32_t serial) override;
    ScopedAStatus getSlicingConfig(int32_t serial) override;
    ScopedAStatus releasePduSessionId(int32_t serial, int32_t id) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus setDataAllowed(int32_t serial, bool allow) override;
    ScopedAStatus setDataProfile(int32_t serial, const std::vector<::aidl::android::hardware::radio::data::DataProfileInfo>& profiles) override;
    ScopedAStatus setDataThrottling(int32_t serial, ::aidl::android::hardware::radio::data::DataThrottlingAction action, int64_t durationMs) override;
    ScopedAStatus setInitialAttachApn(int32_t serial, const std::optional<::aidl::android::hardware::radio::data::DataProfileInfo>& info) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::data::IRadioDataResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::data::IRadioDataIndication>& ind) override;
    ScopedAStatus setupDataCall(
        int32_t serial,
        ::aidl::android::hardware::radio::AccessNetwork accessNetwork,
        const ::aidl::android::hardware::radio::data::DataProfileInfo& profile,
        bool roamingAllowed,
        ::aidl::android::hardware::radio::data::DataRequestReason reason,
        const std::vector<::aidl::android::hardware::radio::data::LinkAddress>& addresses,
        const std::vector<std::string>& dnses,
        int32_t pduSessionId,
        const std::optional<::aidl::android::hardware::radio::data::SliceInfo>& sliceInfo,
        bool matchAllRuleAllowed) override;
    ScopedAStatus startHandover(int32_t serial, int32_t callId) override;
    ScopedAStatus startKeepalive(int32_t serial, const ::aidl::android::hardware::radio::data::KeepaliveRequest& keepalive) override;
    ScopedAStatus stopKeepalive(int32_t serial, int32_t sessionHandle) override;

    // Thread-safe helper shared with ImsDcmManager so DPM/WDA is initialized exactly once.
    bool ensureDataPortReady();

private:
    struct ActiveDataCall {
        int32_t cid = 0;
        uint8_t muxId = 0;
        int wdsFd = -1;
        uint16_t wdsTxn = 1;
        uint32_t pktHandle = 0;
        std::string apn;
        std::string ifname;
        ::aidl::android::hardware::radio::data::SetupDataCallResult result;
    };

    bool ensureModemDataPortLocked();
    bool ensureRmnetDevice(const std::string& ifname, uint8_t muxId, uint32_t rmnetFlags);
    std::vector<::aidl::android::hardware::radio::data::SetupDataCallResult> snapshotCallsLocked() const;
    void emitDataCallListChanged(
        const std::vector<::aidl::android::hardware::radio::data::SetupDataCallResult>& list);

    QmiClient& qmi_;
    std::mutex mu_;
    std::mutex dataMu_;
    bool dataPortInitDone_ = false;
    bool dataAllowed_ = true;
    uint32_t negotiatedUlAggr_ = 0;
    uint32_t negotiatedDlAggr_ = 0;
    std::map<int32_t, ActiveDataCall> activeCalls_;
    std::shared_ptr<::aidl::android::hardware::radio::data::IRadioDataResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::data::IRadioDataIndication> ind_;
};

class ImsDcmManager;

class RadioVoiceImpl : public ::aidl::android::hardware::radio::voice::BnRadioVoice {
public:
    RadioVoiceImpl(QmiClient& qmi, ImsDcmManager* imsDcm = nullptr);
    ScopedAStatus acceptCall(int32_t serial) override;
    ScopedAStatus cancelPendingUssd(int32_t serial) override;
    ScopedAStatus conference(int32_t serial) override;
    ScopedAStatus dial(int32_t serial, const ::aidl::android::hardware::radio::voice::Dial& dialInfo) override;
    ScopedAStatus emergencyDial(int32_t serial, const ::aidl::android::hardware::radio::voice::Dial& dialInfo, int32_t categories, const std::vector<std::string>& urns, ::aidl::android::hardware::radio::voice::EmergencyCallRouting routing, bool hasKnownUserIntentEmergency, bool isTesting) override;
    ScopedAStatus exitEmergencyCallbackMode(int32_t serial) override;
    ScopedAStatus explicitCallTransfer(int32_t serial) override;
    ScopedAStatus getCallForwardStatus(int32_t serial, const ::aidl::android::hardware::radio::voice::CallForwardInfo& info) override;
    ScopedAStatus getCallWaiting(int32_t serial, int32_t serviceClass) override;
    ScopedAStatus getClip(int32_t serial) override;
    ScopedAStatus getClir(int32_t serial) override;
    ScopedAStatus getCurrentCalls(int32_t serial) override;
    ScopedAStatus getLastCallFailCause(int32_t serial) override;
    ScopedAStatus getMute(int32_t serial) override;
    ScopedAStatus getPreferredVoicePrivacy(int32_t serial) override;
    ScopedAStatus getTtyMode(int32_t serial) override;
    ScopedAStatus handleStkCallSetupRequestFromSim(int32_t serial, bool accept) override;
    ScopedAStatus hangup(int32_t serial, int32_t gsmIndex) override;
    ScopedAStatus hangupForegroundResumeBackground(int32_t serial) override;
    ScopedAStatus hangupWaitingOrBackground(int32_t serial) override;
    ScopedAStatus isVoNrEnabled(int32_t serial) override;
    ScopedAStatus rejectCall(int32_t serial) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendBurstDtmf(int32_t serial, const std::string& dtmf, int32_t on, int32_t off) override;
    ScopedAStatus sendCdmaFeatureCode(int32_t serial, const std::string& code) override;
    ScopedAStatus sendDtmf(int32_t serial, const std::string& s) override;
    ScopedAStatus sendUssd(int32_t serial, const std::string& ussd) override;
    ScopedAStatus separateConnection(int32_t serial, int32_t gsmIndex) override;
    ScopedAStatus setCallForward(int32_t serial, const ::aidl::android::hardware::radio::voice::CallForwardInfo& info) override;
    ScopedAStatus setCallWaiting(int32_t serial, bool enable, int32_t serviceClass) override;
    ScopedAStatus setClir(int32_t serial, int32_t status) override;
    ScopedAStatus setMute(int32_t serial, bool enable) override;
    ScopedAStatus setPreferredVoicePrivacy(int32_t serial, bool enable) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::voice::IRadioVoiceResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::voice::IRadioVoiceIndication>& ind) override;
    ScopedAStatus setTtyMode(int32_t serial, ::aidl::android::hardware::radio::voice::TtyMode mode) override;
    ScopedAStatus setVoNrEnabled(int32_t serial, bool enable) override;
    ScopedAStatus startDtmf(int32_t serial, const std::string& s) override;
    ScopedAStatus stopDtmf(int32_t serial) override;
    ScopedAStatus switchWaitingOrHoldingAndActive(int32_t serial) override;

    void notifyCallStateChanged();

private:
    void updateVoiceAudioFromCalls(bool hasAudioCall, bool isVolte);
    bool startVoiceAudioLocked(bool isVolte, const std::string& route);
    void closeVoiceAudioLocked();
    bool switchVoiceAudioRouteLocked(const std::string& route);
    void voiceRouteMonitorLoop();

    QmiClient& qmi_;
    ImsDcmManager* imsDcm_ = nullptr;
    std::mutex mu_;
    std::mutex audioMu_;
    std::shared_ptr<::aidl::android::hardware::radio::voice::IRadioVoiceResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::voice::IRadioVoiceIndication> ind_;
    bool muted_ = false;
    int32_t lastFailCause_ = 16;  // NORMAL_CLEARING
    std::atomic<uint8_t> lastActiveCallId_{1};
    std::atomic<uint8_t> lastIncomingCallId_{1};
    std::atomic<uint8_t> lastIncomingCallType_{0};
    bool voiceAudioActive_ = false;
    bool voiceAudioIsVolte_ = false;
    bool voiceHasAudioCall_ = false;
    bool voiceCallIsVolte_ = false;
    int voiceInactiveTicks_ = 0;
    std::string voiceAudioRoute_ = "earpiece";
    int voiceAudioVolumeStep_ = -1;
    int voiceRxFd_ = -1;
    int voiceTxFd_ = -1;
    int voiceCtlFd_ = -1;
};

class RadioMessagingImpl : public ::aidl::android::hardware::radio::messaging::BnRadioMessaging {
public:
    explicit RadioMessagingImpl(QmiClient& qmi, ImsDcmManager* imsDcm = nullptr);
    ScopedAStatus acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success, const std::string& ackPdu) override;
    ScopedAStatus acknowledgeLastIncomingCdmaSms(int32_t serial, const ::aidl::android::hardware::radio::messaging::CdmaSmsAck& smsAck) override;
    ScopedAStatus acknowledgeLastIncomingGsmSms(int32_t serial, bool success, ::aidl::android::hardware::radio::messaging::SmsAcknowledgeFailCause cause) override;
    ScopedAStatus deleteSmsOnRuim(int32_t serial, int32_t index) override;
    ScopedAStatus deleteSmsOnSim(int32_t serial, int32_t index) override;
    ScopedAStatus getCdmaBroadcastConfig(int32_t serial) override;
    ScopedAStatus getGsmBroadcastConfig(int32_t serial) override;
    ScopedAStatus getSmscAddress(int32_t serial) override;
    ScopedAStatus reportSmsMemoryStatus(int32_t serial, bool available) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendCdmaSms(int32_t serial, const ::aidl::android::hardware::radio::messaging::CdmaSmsMessage& sms) override;
    ScopedAStatus sendCdmaSmsExpectMore(int32_t serial, const ::aidl::android::hardware::radio::messaging::CdmaSmsMessage& sms) override;
    ScopedAStatus sendImsSms(int32_t serial, const ::aidl::android::hardware::radio::messaging::ImsSmsMessage& msg) override;
    ScopedAStatus sendSms(int32_t serial, const ::aidl::android::hardware::radio::messaging::GsmSmsMessage& msg) override;
    ScopedAStatus sendSmsExpectMore(int32_t serial, const ::aidl::android::hardware::radio::messaging::GsmSmsMessage& msg) override;
    ScopedAStatus setCdmaBroadcastActivation(int32_t serial, bool activate) override;
    ScopedAStatus setCdmaBroadcastConfig(int32_t serial, const std::vector<::aidl::android::hardware::radio::messaging::CdmaBroadcastSmsConfigInfo>& infos) override;
    ScopedAStatus setGsmBroadcastActivation(int32_t serial, bool activate) override;
    ScopedAStatus setGsmBroadcastConfig(int32_t serial, const std::vector<::aidl::android::hardware::radio::messaging::GsmBroadcastSmsConfigInfo>& infos) override;
    ScopedAStatus setResponseFunctions(
        const std::shared_ptr<::aidl::android::hardware::radio::messaging::IRadioMessagingResponse>& resp,
        const std::shared_ptr<::aidl::android::hardware::radio::messaging::IRadioMessagingIndication>& ind) override;
    ScopedAStatus setSmscAddress(int32_t serial, const std::string& smsc) override;
    ScopedAStatus writeSmsToRuim(int32_t serial, const ::aidl::android::hardware::radio::messaging::CdmaSmsWriteArgs& sms) override;
    ScopedAStatus writeSmsToSim(int32_t serial, const ::aidl::android::hardware::radio::messaging::SmsWriteArgs& args) override;

    void handleWmsIndication(uint16_t msgId, const std::vector<uint8_t>& tlvPayload);
    void ensureWmsReady(const char* reason);

private:
    bool isSmsOverImsReady();
    ::aidl::android::hardware::radio::messaging::SendSmsResult sendGsmPduInternal(
        const std::string& smscHex, const std::string& pduHex, bool forceIms,
        ::aidl::android::hardware::radio::RadioError* outErr);
    void sendWmsAckInternal(bool success);

    QmiClient& qmi_;
    ImsDcmManager* imsDcm_ = nullptr;
    std::mutex mu_;
    std::shared_ptr<::aidl::android::hardware::radio::messaging::IRadioMessagingResponse> resp_;
    std::shared_ptr<::aidl::android::hardware::radio::messaging::IRadioMessagingIndication> ind_;
    uint32_t lastTxId_ = 0;
    bool lastAckNeeded_ = false;
    bool lastMtSmsOnIms_ = false;
    std::mutex wmsInitMu_;
    std::atomic<bool> wmsPrimaryReady_{false};
    std::atomic<bool> wmsDomainReady_{false};
};

}  // namespace g0345d::radio
