#include "RadioHal.h"

#include <aidl/android/hardware/radio/config/MultipleEnabledProfilesMode.h>
#include <aidl/android/hardware/radio/config/PhoneCapability.h>
#include <aidl/android/hardware/radio/config/SimPortInfo.h>
#include <aidl/android/hardware/radio/config/SimSlotStatus.h>
#include <aidl/android/hardware/radio/sim/CardStatus.h>

namespace g0345d::radio {

using ::aidl::android::hardware::radio::config::IRadioConfigIndication;
using ::aidl::android::hardware::radio::config::IRadioConfigResponse;
using ::aidl::android::hardware::radio::config::MultipleEnabledProfilesMode;
using ::aidl::android::hardware::radio::config::PhoneCapability;
using ::aidl::android::hardware::radio::config::SimPortInfo;
using ::aidl::android::hardware::radio::config::SimSlotStatus;
using ::aidl::android::hardware::radio::config::SlotPortMapping;
using ::aidl::android::hardware::radio::sim::CardStatus;

static std::vector<SimSlotStatus> buildSlotStatusList(QmiClient& qmi) {
    auto parsed = queryQmiCardStatus(qmi);
    SimSlotStatus slot;
    slot.supportedMepMode = MultipleEnabledProfilesMode::NONE;

    if (parsed.ok && !parsed.slots.empty()) {
        const auto& s0 = parsed.slots[0];
        if (s0.cardState == 1) {
            slot.cardState = CardStatus::STATE_PRESENT;
        } else if (s0.cardState == 2) {
            // QMI returns ERROR(2) with err=3 (NO_ATR_RECEIVED) when slot is empty on MSM8996
            slot.cardState = (s0.errorCode == 3 || s0.errorCode == 1)
                                 ? static_cast<int32_t>(CardStatus::STATE_ABSENT)
                                 : static_cast<int32_t>(CardStatus::STATE_ERROR);
        } else {
            slot.cardState = CardStatus::STATE_ABSENT;
        }
    } else {
        slot.cardState = CardStatus::STATE_ABSENT;
    }

    SimPortInfo pinfo;
    pinfo.iccId = (slot.cardState == CardStatus::STATE_PRESENT) ? queryQmiIccid(qmi) : "";
    pinfo.logicalSlotId = 0;
    pinfo.portActive = true;
    slot.portInfo.push_back(pinfo);
    if (slot.cardState == CardStatus::STATE_PRESENT) {
        slot.atr = queryQmiAtr(qmi, 1);
    }

    return {slot};
}

RadioConfigImpl::RadioConfigImpl(QmiClient& qmi) : qmi_(qmi) {}

ScopedAStatus RadioConfigImpl::setResponseFunctions(
    const std::shared_ptr<IRadioConfigResponse>& resp,
    const std::shared_ptr<IRadioConfigIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioConfig::setResponseFunctions");
    return ok();
}

ScopedAStatus RadioConfigImpl::getHalDeviceCapabilities(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getHalDeviceCapabilitiesResponse(makeResp(serial), false);
    return ok();
}

ScopedAStatus RadioConfigImpl::getNumOfLiveModems(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getNumOfLiveModemsResponse(makeResp(serial), 1);
    return ok();
}

ScopedAStatus RadioConfigImpl::getPhoneCapability(int32_t serial) {
    PhoneCapability cap;
    cap.maxActiveData = 1;
    cap.maxActiveInternetData = 1;
    cap.isInternetLingeringSupported = false;
    cap.logicalModemIds = {0};
    cap.maxActiveVoice = 1;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getPhoneCapabilityResponse(makeResp(serial), cap);
    return ok();
}

ScopedAStatus RadioConfigImpl::getSimSlotsStatus(int32_t serial) {
    auto list = buildSlotStatusList(qmi_);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSimSlotsStatusResponse(makeResp(serial), list);
    return ok();
}

ScopedAStatus RadioConfigImpl::setNumOfLiveModems(int32_t serial, int8_t /*num*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setNumOfLiveModemsResponse(makeResp(serial, RadioError::NONE));
    return ok();
}

ScopedAStatus RadioConfigImpl::setPreferredDataModem(int32_t serial, int8_t /*modemId*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setPreferredDataModemResponse(makeResp(serial, RadioError::NONE));
    return ok();
}

ScopedAStatus RadioConfigImpl::setSimSlotsMapping(
    int32_t serial, const std::vector<SlotPortMapping>& /*slotMap*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSimSlotsMappingResponse(makeResp(serial, RadioError::NONE));
    return ok();
}

ScopedAStatus RadioConfigImpl::getSimultaneousCallingSupport(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSimultaneousCallingSupportResponse(makeResp(serial, RadioError::NONE), {});
    return ok();
}

void RadioConfigImpl::notifySimSlotsChanged() {
    auto list = buildSlotStatusList(qmi_);
    std::shared_ptr<IRadioConfigIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ind = ind_;
    }
    if (ind) ind->simSlotsStatusChanged(RadioIndicationType::UNSOLICITED, list);
}

}  // namespace g0345d::radio
