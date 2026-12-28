#include "RadioHal.h"

#include <aidl/android/hardware/radio/RadioAccessFamily.h>
#include <aidl/android/hardware/radio/modem/ActivityStatsInfo.h>
#include <aidl/android/hardware/radio/modem/HardwareConfig.h>
#include <aidl/android/hardware/radio/modem/HardwareConfigModem.h>
#include <aidl/android/hardware/radio/modem/HardwareConfigSim.h>
#include <aidl/android/hardware/radio/modem/ImeiInfo.h>
#include <aidl/android/hardware/radio/modem/RadioCapability.h>

namespace g0345d::radio {

using ::aidl::android::hardware::radio::RadioAccessFamily;
using ::aidl::android::hardware::radio::modem::ActivityStatsInfo;
using ::aidl::android::hardware::radio::modem::DeviceStateType;
using ::aidl::android::hardware::radio::modem::HardwareConfig;
using ::aidl::android::hardware::radio::modem::HardwareConfigModem;
using ::aidl::android::hardware::radio::modem::HardwareConfigSim;
using ::aidl::android::hardware::radio::modem::ImeiInfo;
using ::aidl::android::hardware::radio::modem::IRadioModemIndication;
using ::aidl::android::hardware::radio::modem::IRadioModemResponse;
using ::aidl::android::hardware::radio::modem::NvItem;
using ::aidl::android::hardware::radio::modem::NvWriteItem;
using ::aidl::android::hardware::radio::modem::RadioCapability;
using ::aidl::android::hardware::radio::modem::ResetNvType;

static constexpr int32_t kDefaultRaf =
    static_cast<int32_t>(RadioAccessFamily::GSM) |
    static_cast<int32_t>(RadioAccessFamily::GPRS) |
    static_cast<int32_t>(RadioAccessFamily::EDGE) |
    static_cast<int32_t>(RadioAccessFamily::UMTS) |
    static_cast<int32_t>(RadioAccessFamily::HSDPA) |
    static_cast<int32_t>(RadioAccessFamily::HSUPA) |
    static_cast<int32_t>(RadioAccessFamily::HSPA) |
    static_cast<int32_t>(RadioAccessFamily::HSPAP) |
    static_cast<int32_t>(RadioAccessFamily::LTE);

RadioState queryQmiRadioState(QmiClient& qmi) {
    auto r = qmi.sendRecv(QMI_SVC_DMS, 0x002D);  // DMS_GET_OPERATING_MODE
    if (!r.ok()) return RadioState::UNAVAILABLE;
    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    const TlvView* m = findTlv(tlvs, 0x01);
    if (!m || m->len < 1) return RadioState::OFF;
    uint8_t mode = m->u8(0);
    return (mode == 0) ? RadioState::ON : RadioState::OFF;
}

RadioModemImpl::RadioModemImpl(QmiClient& qmi) : qmi_(qmi) {
    state_ = queryQmiRadioState(qmi_);
}

ScopedAStatus RadioModemImpl::setResponseFunctions(
    const std::shared_ptr<IRadioModemResponse>& resp,
    const std::shared_ptr<IRadioModemIndication>& ind) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = resp;
        ind_ = ind;
    }
    state_ = queryQmiRadioState(qmi_);
    RLOGI("IRadioModem::setResponseFunctions (radioState=%d)", static_cast<int>(state_));
    if (ind) {
        ind->rilConnected(RadioIndicationType::UNSOLICITED);
        ind->radioStateChanged(RadioIndicationType::UNSOLICITED, state_);
    }
    return ok();
}

void RadioModemImpl::notifyRadioState(RadioState state) {
    std::shared_ptr<IRadioModemIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        state_ = state;
        ind = ind_;
    }
    if (ind) ind->radioStateChanged(RadioIndicationType::UNSOLICITED, state);
}

ScopedAStatus RadioModemImpl::enableModem(int32_t serial, bool /*on*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->enableModemResponse(makeResp(serial, RadioError::NONE));
    return ok();
}

ScopedAStatus RadioModemImpl::getBasebandVersion(int32_t serial) {
    std::string rev;
    RadioError err = RadioError::MODEM_ERR;
    auto r = qmi_.sendRecv(QMI_SVC_DMS, 0x0023);  // DMS_GET_DEVICE_REV_ID
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x01)) {
            rev = t->str();
            size_t sp = rev.find("  ");
            if (sp != std::string::npos) rev.resize(sp);
            err = RadioError::NONE;
            RLOGI("getBasebandVersion: %s", rev.c_str());
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getBasebandVersionResponse(makeResp(serial, err), rev);
    return ok();
}

ScopedAStatus RadioModemImpl::getDeviceIdentity(int32_t serial) {
    std::string imei, imeisv, esn, meid;
    RadioError err = RadioError::MODEM_ERR;
    auto r = qmi_.sendRecv(QMI_SVC_DMS, 0x0025);  // DMS_GET_DEVICE_SERIAL_NUMBERS
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x10)) esn = t->str();
        if (const TlvView* t = findTlv(tlvs, 0x11)) imei = t->str();
        if (const TlvView* t = findTlv(tlvs, 0x12)) meid = t->str();
        if (const TlvView* t = findTlv(tlvs, 0x13)) imeisv = t->str();
        err = RadioError::NONE;
        RLOGI("getDeviceIdentity: imei=%s imeisv=%s", maskSerial(imei).c_str(), imeisv.c_str());
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getDeviceIdentityResponse(makeResp(serial, err), imei, imeisv, esn, meid);
    return ok();
}

ScopedAStatus RadioModemImpl::getImei(int32_t serial) {
    ImeiInfo info;
    info.type = ImeiInfo::ImeiType::PRIMARY;
    RadioError err = RadioError::MODEM_ERR;
    auto r = qmi_.sendRecv(QMI_SVC_DMS, 0x0025);
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x11)) info.imei = t->str();
        if (const TlvView* t = findTlv(tlvs, 0x13)) info.svn = t->str();
        err = RadioError::NONE;
        RLOGI("getImei: imei=%s svn=%s", maskSerial(info.imei).c_str(), info.svn.c_str());
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getImeiResponse(makeResp(serial, err), info);
    return ok();
}

ScopedAStatus RadioModemImpl::getHardwareConfig(int32_t serial) {
    HardwareConfig m;
    m.type = HardwareConfig::TYPE_MODEM;
    m.uuid = "modem0";
    m.state = HardwareConfig::STATE_ENABLED;
    HardwareConfigModem mc;
    mc.rilModel = 0;
    mc.rat = RadioTechnology::LTE;
    mc.maxVoiceCalls = 2;
    mc.maxDataCalls = 2;
    mc.maxStandby = 1;
    m.modem.push_back(mc);

    HardwareConfig s;
    s.type = HardwareConfig::TYPE_SIM;
    s.uuid = "sim0";
    s.state = HardwareConfig::STATE_ENABLED;
    HardwareConfigSim sc;
    sc.modemUuid = "modem0";
    s.sim.push_back(sc);

    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getHardwareConfigResponse(makeResp(serial), {m, s});
    return ok();
}

ScopedAStatus RadioModemImpl::getModemActivityInfo(int32_t serial) {
    ActivityStatsInfo info;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getModemActivityInfoResponse(makeResp(serial), info);
    return ok();
}

ScopedAStatus RadioModemImpl::getModemStackStatus(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getModemStackStatusResponse(makeResp(serial), true);
    return ok();
}

ScopedAStatus RadioModemImpl::getRadioCapability(int32_t serial) {
    RadioCapability rc;
    rc.session = 0;
    rc.phase = RadioCapability::PHASE_CONFIGURED;
    rc.raf = kDefaultRaf;
    rc.logicalModemUuid = "modem0";
    rc.status = RadioCapability::STATUS_SUCCESS;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getRadioCapabilityResponse(makeResp(serial), rc);
    return ok();
}

ScopedAStatus RadioModemImpl::setRadioCapability(int32_t serial, const RadioCapability& inRc) {
    RadioCapability rc = inRc;
    rc.phase = RadioCapability::PHASE_CONFIGURED;
    rc.status = RadioCapability::STATUS_SUCCESS;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setRadioCapabilityResponse(makeResp(serial), rc);
    return ok();
}

ScopedAStatus RadioModemImpl::setRadioPower(
    int32_t serial, bool powerOn, bool /*forEmc*/, bool /*prefEmc*/) {
    TlvWriter w;
    w.addU8(0x01, powerOn ? 0 : 1);  // 0=ONLINE, 1=LOW_POWER
    auto r = qmi_.sendRecv(QMI_SVC_DMS, 0x002E, w.bytes());  // DMS_SET_OPERATING_MODE
    RadioError err = r.ok() ? RadioError::NONE : RadioError::MODEM_ERR;
    RLOGI("setRadioPower(%d): ok=%d res=%u err=%u", powerOn, r.transportOk, r.res, r.err);
    RadioState newState = powerOn ? RadioState::ON : RadioState::OFF;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (resp_) resp_->setRadioPowerResponse(makeResp(serial, err));
    }
    if (r.ok()) notifyRadioState(newState);
    return ok();
}

ScopedAStatus RadioModemImpl::requestShutdown(int32_t serial) {
    TlvWriter w;
    w.addU8(0x01, 1);  // LOW_POWER
    qmi_.sendRecv(QMI_SVC_DMS, 0x002E, w.bytes());
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (resp_) resp_->requestShutdownResponse(makeResp(serial));
    }
    notifyRadioState(RadioState::OFF);
    return ok();
}

ScopedAStatus RadioModemImpl::sendDeviceState(int32_t serial, DeviceStateType /*type*/, bool /*state*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendDeviceStateResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioModemImpl::nvReadItem(int32_t serial, NvItem /*itemId*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->nvReadItemResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), "");
    return ok();
}

ScopedAStatus RadioModemImpl::nvResetConfig(int32_t serial, ResetNvType /*resetType*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->nvResetConfigResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}

ScopedAStatus RadioModemImpl::nvWriteCdmaPrl(int32_t serial, const std::vector<uint8_t>& /*prl*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->nvWriteCdmaPrlResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}

ScopedAStatus RadioModemImpl::nvWriteItem(int32_t serial, const NvWriteItem& /*item*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->nvWriteItemResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}

ScopedAStatus RadioModemImpl::responseAcknowledgement() {
    return ok();
}

}  // namespace g0345d::radio
