#include "RadioHal.h"

#include <aidl/android/hardware/radio/config/MultipleEnabledProfilesMode.h>
#include <aidl/android/hardware/radio/config/SlotPortMapping.h>
#include <aidl/android/hardware/radio/sim/AppStatus.h>
#include <aidl/android/hardware/radio/sim/CardStatus.h>
#include <aidl/android/hardware/radio/sim/CarrierRestrictions.h>
#include <aidl/android/hardware/radio/sim/CdmaSubscriptionSource.h>
#include <aidl/android/hardware/radio/sim/IccIo.h>
#include <aidl/android/hardware/radio/sim/IccIoResult.h>
#include <aidl/android/hardware/radio/sim/PersoSubstate.h>
#include <aidl/android/hardware/radio/sim/PhonebookCapacity.h>
#include <aidl/android/hardware/radio/sim/PinState.h>
#include <aidl/android/hardware/radio/sim/SimLockMultiSimPolicy.h>

namespace g0345d::radio {

using ::aidl::android::hardware::radio::config::MultipleEnabledProfilesMode;
using ::aidl::android::hardware::radio::config::SlotPortMapping;
using ::aidl::android::hardware::radio::sim::AppStatus;
using ::aidl::android::hardware::radio::sim::CardPowerState;
using ::aidl::android::hardware::radio::sim::CardStatus;
using ::aidl::android::hardware::radio::sim::CarrierRestrictions;
using ::aidl::android::hardware::radio::sim::CdmaSubscriptionSource;
using ::aidl::android::hardware::radio::sim::IccIo;
using ::aidl::android::hardware::radio::sim::IccIoResult;
using ::aidl::android::hardware::radio::sim::ImsiEncryptionInfo;
using ::aidl::android::hardware::radio::sim::IRadioSimIndication;
using ::aidl::android::hardware::radio::sim::IRadioSimResponse;
using ::aidl::android::hardware::radio::sim::PersoSubstate;
using ::aidl::android::hardware::radio::sim::PhonebookCapacity;
using ::aidl::android::hardware::radio::sim::PhonebookRecordInfo;
using ::aidl::android::hardware::radio::sim::PinState;
using ::aidl::android::hardware::radio::sim::SelectUiccSub;
using ::aidl::android::hardware::radio::sim::SessionInfo;
using ::aidl::android::hardware::radio::sim::SimApdu;
using ::aidl::android::hardware::radio::sim::SimLockMultiSimPolicy;

static inline uint16_t rdU16le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

static PinState mapPinState(uint8_t qmiPin) {
    switch (qmiPin) {
        case 1: return PinState::ENABLED_NOT_VERIFIED;
        case 2: return PinState::ENABLED_VERIFIED;
        case 3: return PinState::DISABLED;
        case 4: return PinState::ENABLED_BLOCKED;
        case 5: return PinState::ENABLED_PERM_BLOCKED;
        default: return PinState::UNKNOWN;
    }
}

ParsedCardStatus queryQmiCardStatus(QmiClient& qmi) {
    ParsedCardStatus out;
    auto r = qmi.sendRecv(QMI_SVC_UIM, 0x002F);  // UIM_GET_CARD_STATUS
    if (!r.ok()) return out;
    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    const TlvView* t = findTlv(tlvs, 0x10);
    if (!t || t->len < 9) return out;
    const uint8_t* p = t->data;
    size_t l = t->len;
    out.ok = true;
    out.gwPrimaryIdx = rdU16le(p + 0);
    out.c1xPrimaryIdx = rdU16le(p + 2);
    out.gwSecondaryIdx = rdU16le(p + 4);
    out.c1xSecondaryIdx = rdU16le(p + 6);
    uint8_t numSlots = p[8];
    size_t q = 9;
    for (uint8_t s = 0; s < numSlots && q + 6 <= l; ++s) {
        ParsedUimSlot slot;
        slot.cardState = p[q + 0];
        slot.upinState = p[q + 1];
        // p[q+2] upin_retries, p[q+3] upuk_retries
        slot.errorCode = p[q + 4];
        uint8_t numApps = p[q + 5];
        q += 6;
        for (uint8_t a = 0; a < numApps && q + 5 <= l; ++a) {
            ParsedUimApp app;
            app.appType = p[q++];
            app.appState = p[q++];
            app.persoState = p[q++];
            app.persoFeature = p[q++];
            q += 2;  // perso_retries, perso_unblock_retries
            if (q >= l) break;
            uint8_t aidLen = p[q++];
            if (q + aidLen > l) break;
            app.aidHex = bytesToHex(p + q, aidLen);
            q += aidLen;
            if (q < l) app.upinReplaced = (p[q++] != 0);
            if (q + 3 <= l) { app.pin1State = p[q]; q += 3; }  // state, pin_ret, puk_ret
            if (q + 3 <= l) { app.pin2State = p[q]; q += 3; }  // state, pin_ret, puk_ret
            slot.apps.push_back(std::move(app));
        }
        out.slots.push_back(std::move(slot));
    }
    return out;
}

std::string queryQmiAtr(QmiClient& qmi, uint8_t slot1Based) {
    TlvWriter w;
    w.addU8(0x01, slot1Based);
    auto r = qmi.sendRecv(QMI_SVC_UIM, 0x0041, w.bytes());  // UIM_GET_ATR
    if (!r.ok()) return "";
    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    const TlvView* t = findTlv(tlvs, 0x10);
    if (!t || t->len < 2) return "";
    uint8_t alen = t->u8(0);
    if (1u + alen > t->len) return "";
    return bytesToHex(t->data + 1, alen);
}

bool ensurePrimaryGwProvisioned(QmiClient& qmi, const ParsedCardStatus& cs) {
    if (!cs.ok || cs.slots.empty()) return false;
    if (cs.gwPrimaryIdx != 0xFFFF) return true;  // Already provisioned
    const auto& s0 = cs.slots[0];
    if (s0.cardState != 1) return false;
    for (const auto& app : s0.apps) {
        if ((app.appType == 2 || app.appType == 1) && !app.aidHex.empty()) {
            auto aid = hexToBytes(app.aidHex);
            TlvWriter w;
            uint8_t sessChange[2] = {0x00, 0x01};  // PRIMARY_GW, ACTIVATE
            w.addBytes(0x01, sessChange, 2);
            std::vector<uint8_t> appInfo;
            appInfo.push_back(0x01);  // slot 1 (1-based)
            appInfo.push_back(static_cast<uint8_t>(aid.size()));
            appInfo.insert(appInfo.end(), aid.begin(), aid.end());
            w.addRaw(0x10, appInfo);
            auto r = qmi.sendRecv(QMI_SVC_UIM, 0x0038, w.bytes(), 6000);  // UIM_CHANGE_PROVISIONING_SESSION
            RLOGI("ensurePrimaryGwProvisioned: ok=%d res=%u err=%u", r.transportOk, r.res, r.err);
            return r.ok();
        }
    }
    return false;
}

static uint8_t resolveUimSessionType(QmiClient& qmi, const std::string& pathHex, const std::string& aidHex) {
    // MF-only files (e.g. EF_ICCID 0x2FE2 under 3F00): use CARD_ON_SLOT_1 (0x06)
    if (pathHex.empty() || pathHex == "3F00" || pathHex == "3f00") {
        return 0x06;
    }
    auto cs = queryQmiCardStatus(qmi);
    bool is1x = false;
    if (cs.ok && !cs.slots.empty() && !aidHex.empty()) {
        for (const auto& app : cs.slots[0].apps) {
            if ((app.appType == 3 || app.appType == 4) && app.aidHex == aidHex) {
                is1x = true;
                break;
            }
        }
    }
    if (pathHex.find("7F25") != std::string::npos || pathHex.find("7f25") != std::string::npos) {
        is1x = true;
    }
    if (is1x) {
        return (cs.c1xPrimaryIdx != 0xFFFF) ? 0x01 : 0x03;  // PRIMARY_1X / SECONDARY_1X
    }
    return (cs.gwPrimaryIdx != 0xFFFF) ? 0x00 : 0x02;      // PRIMARY_GW / SECONDARY_GW
}

static std::vector<uint8_t> buildUimSessionTlv(uint8_t sessionType) {
    // Provisioning & slot sessions ALWAYS use aid_len = 0
    return {sessionType, 0x00};
}

static std::vector<uint8_t> buildUimFileIdTlv(uint16_t fileId, const std::string& pathHex) {
    std::vector<uint8_t> path = hexToBytes(pathHex);
    if (path.empty()) {
        // Default MF (3F00)
        path = {0x00, 0x3F};
    } else if (path.size() >= 2) {
        // Swap each 16-bit big-endian DF element to little-endian? QMI UIM expects raw big-endian path bytes.
        // Wait: libqmi stores raw EF path as uint16 LE words or bytes? In QMI UIM wire format:
        // file_id (u16 LE) + path_len (u8) + path bytes (ISO 7816 big-endian, e.g., 00 3F FF 7F? Actually LE u16: 00 3F!).
        // Keep Android path bytes as-is or swap each 2B pair to LE:
        for (size_t i = 0; i + 1 < path.size(); i += 2) {
            std::swap(path[i], path[i + 1]);
        }
    }
    std::vector<uint8_t> out;
    out.push_back(static_cast<uint8_t>(fileId & 0xFF));
    out.push_back(static_cast<uint8_t>((fileId >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(path.size()));
    out.insert(out.end(), path.begin(), path.end());
    return out;
}

static bool qmiReadTransparent(QmiClient& qmi, const std::string& aidHex, uint16_t fileId,
                               const std::string& pathHex, uint16_t offset, uint16_t length,
                               std::vector<uint8_t>& outData, uint8_t* sw1, uint8_t* sw2) {
    uint8_t sessType = resolveUimSessionType(qmi, pathHex, aidHex);
    TlvWriter w;
    w.addRaw(0x01, buildUimSessionTlv(sessType));
    w.addRaw(0x02, buildUimFileIdTlv(fileId, pathHex));
    uint8_t readInfo[4] = {
        static_cast<uint8_t>(offset & 0xFF),
        static_cast<uint8_t>((offset >> 8) & 0xFF),
        static_cast<uint8_t>(length & 0xFF),
        static_cast<uint8_t>((length >> 8) & 0xFF),
    };
    w.addBytes(0x03, readInfo, 4);
    auto r = qmi.sendRecv(QMI_SVC_UIM, 0x0020, w.bytes());  // UIM_READ_TRANSPARENT
    if (!r.transportOk) return false;
    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 2) {
        *sw1 = t->u8(0);
        *sw2 = t->u8(1);
    } else {
        *sw1 = r.ok() ? 0x90 : 0x6F;
        *sw2 = 0x00;
    }
    if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 2) {
        uint16_t clen = t->u16(0);
        if (2u + clen <= t->len) {
            outData.assign(t->data + 2, t->data + 2 + clen);
        }
    }
    return r.ok();
}

static std::string decodeBcdIccid(const std::vector<uint8_t>& raw) {
    std::string out;
    for (uint8_t b : raw) {
        uint8_t lo = b & 0x0F;
        uint8_t hi = (b >> 4) & 0x0F;
        if (lo <= 9) out.push_back('0' + lo);
        if (hi <= 9) out.push_back('0' + hi);
    }
    return out;
}

std::string queryQmiIccid(QmiClient& qmi) {
    std::vector<uint8_t> data;
    uint8_t sw1 = 0, sw2 = 0;
    if (!qmiReadTransparent(qmi, "", 0x2FE2, "3F00", 0, 10, data, &sw1, &sw2)) return "";
    return decodeBcdIccid(data);
}

std::string queryQmiImsi(QmiClient& qmi, const std::string& aidHex) {
    std::vector<uint8_t> data;
    uint8_t sw1 = 0, sw2 = 0;
    // Try USIM path 3F007FFF then GSM path 3F007F20
    if (!qmiReadTransparent(qmi, aidHex, 0x6F07, "3F007FFF", 0, 9, data, &sw1, &sw2)) {
        if (!qmiReadTransparent(qmi, aidHex, 0x6F07, "3F007F20", 0, 9, data, &sw1, &sw2)) {
            return "";
        }
    }
    if (data.size() < 2) return "";
    uint8_t len = data[0];
    std::string imsi;
    uint8_t first = (data[1] >> 4) & 0x0F;
    if (first <= 9) imsi.push_back('0' + first);
    for (uint8_t i = 2; i <= len && i < data.size(); ++i) {
        uint8_t lo = data[i] & 0x0F;
        uint8_t hi = (data[i] >> 4) & 0x0F;
        if (lo <= 9) imsi.push_back('0' + lo);
        if (hi <= 9) imsi.push_back('0' + hi);
    }
    return imsi;
}

RadioSimImpl::RadioSimImpl(QmiClient& qmi) : qmi_(qmi) {}

ScopedAStatus RadioSimImpl::setResponseFunctions(
    const std::shared_ptr<IRadioSimResponse>& resp,
    const std::shared_ptr<IRadioSimIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioSim::setResponseFunctions");
    return ok();
}

void RadioSimImpl::notifySimStatusChanged() {
    std::shared_ptr<IRadioSimIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ind = ind_;
    }
    if (ind) ind->simStatusChanged(RadioIndicationType::UNSOLICITED);
}

ScopedAStatus RadioSimImpl::getIccCardStatus(int32_t serial) {
    CardStatus cs;
    cs.cardState = CardStatus::STATE_ABSENT;
    cs.universalPinState = PinState::UNKNOWN;
    cs.gsmUmtsSubscriptionAppIndex = -1;
    cs.cdmaSubscriptionAppIndex = -1;
    cs.imsSubscriptionAppIndex = -1;
    cs.slotMap.physicalSlotId = 0;
    cs.slotMap.portId = 0;
    cs.supportedMepMode = MultipleEnabledProfilesMode::NONE;

    auto parsed = queryQmiCardStatus(qmi_);
    if (parsed.ok && !parsed.slots.empty() && parsed.slots[0].cardState == 1 && parsed.gwPrimaryIdx == 0xFFFF) {
        if (ensurePrimaryGwProvisioned(qmi_, parsed)) {
            parsed = queryQmiCardStatus(qmi_);
        }
    }
    if (parsed.ok && !parsed.slots.empty()) {
        const auto& s0 = parsed.slots[0];
        if (s0.cardState == 1) {
            cs.cardState = CardStatus::STATE_PRESENT;
        } else if (s0.cardState == 2) {
            cs.cardState = (s0.errorCode == 3 || s0.errorCode == 1)
                               ? static_cast<int32_t>(CardStatus::STATE_ABSENT)
                               : static_cast<int32_t>(CardStatus::STATE_ERROR);
        } else {
            cs.cardState = CardStatus::STATE_ABSENT;
        }
        cs.universalPinState = mapPinState(s0.upinState);

        for (size_t i = 0; i < s0.apps.size(); ++i) {
            const auto& qa = s0.apps[i];
            AppStatus as;
            as.appType = (qa.appType <= 5) ? qa.appType : AppStatus::APP_TYPE_UNKNOWN;
            switch (qa.appState) {
                case 1: as.appState = AppStatus::APP_STATE_DETECTED; break;
                case 2: as.appState = AppStatus::APP_STATE_PIN; break;
                case 3: as.appState = AppStatus::APP_STATE_PUK; break;
                case 4: as.appState = AppStatus::APP_STATE_SUBSCRIPTION_PERSO; break;
                case 7: as.appState = AppStatus::APP_STATE_READY; break;
                default: as.appState = AppStatus::APP_STATE_UNKNOWN; break;
            }
            as.persoSubstate = PersoSubstate::UNKNOWN;
            as.aidPtr = qa.aidHex;
            as.pin1Replaced = qa.upinReplaced;
            as.pin1 = mapPinState(qa.pin1State);
            as.pin2 = mapPinState(qa.pin2State);
            cs.applications.push_back(as);
            if ((as.appType == AppStatus::APP_TYPE_SIM || as.appType == AppStatus::APP_TYPE_USIM) &&
                cs.gsmUmtsSubscriptionAppIndex < 0) {
                cs.gsmUmtsSubscriptionAppIndex = static_cast<int32_t>(i);
            } else if ((as.appType == AppStatus::APP_TYPE_RUIM || as.appType == AppStatus::APP_TYPE_CSIM) &&
                       cs.cdmaSubscriptionAppIndex < 0) {
                cs.cdmaSubscriptionAppIndex = static_cast<int32_t>(i);
            } else if (as.appType == AppStatus::APP_TYPE_ISIM && cs.imsSubscriptionAppIndex < 0) {
                cs.imsSubscriptionAppIndex = static_cast<int32_t>(i);
            }
        }
        if (cs.cardState == CardStatus::STATE_PRESENT) {
            cs.iccid = queryQmiIccid(qmi_);
            cs.atr = queryQmiAtr(qmi_, 1);
            RLOGI("getIccCardStatus: PRESENT iccid=%s atr_len=%zu",
                  maskSerial(cs.iccid).c_str(), cs.atr.size());
        }
    }

    RLOGI("getIccCardStatus: state=%d apps=%zu gwIdx=%d",
          cs.cardState, cs.applications.size(), cs.gsmUmtsSubscriptionAppIndex);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getIccCardStatusResponse(makeResp(serial), cs);
    return ok();
}

ScopedAStatus RadioSimImpl::getImsiForApp(int32_t serial, const std::string& aid) {
    std::string imsi = queryQmiImsi(qmi_, aid);
    RadioError err = imsi.empty() ? RadioError::SIM_ABSENT : RadioError::NONE;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getImsiForAppResponse(makeResp(serial, err), imsi);
    return ok();
}

ScopedAStatus RadioSimImpl::iccIoForApp(int32_t serial, const IccIo& io) {
    IccIoResult res;
    RadioError err = RadioError::NONE;
    std::vector<uint8_t> data;
    uint8_t sw1 = 0x6F, sw2 = 0x00;

    if (io.command == 0xB0) {  // READ BINARY
        uint16_t off = static_cast<uint16_t>(((io.p1 & 0xFF) << 8) | (io.p2 & 0xFF));
        uint16_t len = static_cast<uint16_t>(io.p3 & 0xFF);
        bool okRead = qmiReadTransparent(qmi_, io.aid, static_cast<uint16_t>(io.fileId),
                                         io.path, off, len, data, &sw1, &sw2);
        res.sw1 = sw1;
        res.sw2 = sw2;
        res.simResponse = bytesToHex(data.data(), data.size());
        if (!okRead && data.empty()) err = RadioError::GENERIC_FAILURE;
    } else if (io.command == 0xB2) {  // READ RECORD
        uint8_t sessType = resolveUimSessionType(qmi_, io.path, io.aid);
        TlvWriter w;
        w.addRaw(0x01, buildUimSessionTlv(sessType));
        w.addRaw(0x02, buildUimFileIdTlv(static_cast<uint16_t>(io.fileId), io.path));
        uint8_t recInfo[4] = {
            static_cast<uint8_t>(io.p1 & 0xFF),
            0x00,
            static_cast<uint8_t>(io.p3 & 0xFF),
            0x00,
        };
        w.addBytes(0x03, recInfo, 4);
        auto r = qmi_.sendRecv(QMI_SVC_UIM, 0x0021, w.bytes());  // UIM_READ_RECORD
        if (r.transportOk) {
            auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
            if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 2) {
                sw1 = t->u8(0); sw2 = t->u8(1);
            } else if (r.ok()) {
                sw1 = 0x90; sw2 = 0x00;
            }
            if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 2) {
                uint16_t clen = t->u16(0);
                if (2u + clen <= t->len) {
                    res.simResponse = bytesToHex(t->data + 2, clen);
                }
            }
        }
        res.sw1 = sw1;
        res.sw2 = sw2;
        if (!r.ok() && res.simResponse.empty()) err = RadioError::GENERIC_FAILURE;
    } else if (io.command == 0xC0) {  // GET RESPONSE -> UIM_GET_FILE_ATTRIBUTES (0x0024)
        uint8_t sessType = resolveUimSessionType(qmi_, io.path, io.aid);
        TlvWriter w;
        w.addRaw(0x01, buildUimSessionTlv(sessType));
        w.addRaw(0x02, buildUimFileIdTlv(static_cast<uint16_t>(io.fileId), io.path));
        auto r = qmi_.sendRecv(QMI_SVC_UIM, 0x0024, w.bytes());
        if (r.transportOk) {
            auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
            if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 2) {
                sw1 = t->u8(0); sw2 = t->u8(1);
            } else if (r.ok()) {
                sw1 = 0x90; sw2 = 0x00;
            }
            if (const TlvView* t = findTlv(tlvs, 0x11); t && t->len >= 26) {
                // Live-verified on G0345D: offset 24 = raw_fcp_len (u16 LE), offset 26.. = real USIM FCP template (0x62 ...)
                uint16_t rawLen = t->u16(24);
                if (rawLen > 0 && 26u + rawLen <= t->len) {
                    res.simResponse = bytesToHex(t->data + 26, rawLen);
                }
            }
        }
        res.sw1 = sw1;
        res.sw2 = sw2;
        if (!r.ok() && res.simResponse.empty()) err = RadioError::GENERIC_FAILURE;
    } else if (io.command == 0xD6 || io.command == 0xDC) {
        // Minimal write transparent / record support
        res.sw1 = 0x6A;
        res.sw2 = 0x81;
        err = RadioError::REQUEST_NOT_SUPPORTED;
    } else {
        err = RadioError::REQUEST_NOT_SUPPORTED;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->iccIoForAppResponse(makeResp(serial, err), res);
    return ok();
}

ScopedAStatus RadioSimImpl::areUiccApplicationsEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->areUiccApplicationsEnabledResponse(makeResp(serial), true);
    return ok();
}

ScopedAStatus RadioSimImpl::enableUiccApplications(int32_t serial, bool /*enable*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->enableUiccApplicationsResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioSimImpl::supplyIccPinForApp(
    int32_t serial, const std::string& pin, const std::string& aid) {
    uint8_t sessType = resolveUimSessionType(qmi_, "3F007FFF", aid);
    TlvWriter w;
    w.addRaw(0x01, buildUimSessionTlv(sessType));
    std::vector<uint8_t> vp;
    vp.push_back(1);  // PIN1
    vp.push_back(static_cast<uint8_t>(pin.size()));
    vp.insert(vp.end(), pin.begin(), pin.end());
    w.addRaw(0x02, vp);
    auto r = qmi_.sendRecv(QMI_SVC_UIM, 0x0026, w.bytes());  // UIM_VERIFY_PIN
    int32_t retries = -1;
    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 1) retries = t->u8(0);
    RadioError err = r.ok() ? RadioError::NONE : RadioError::PASSWORD_INCORRECT;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->supplyIccPinForAppResponse(makeResp(serial, err), retries);
    return ok();
}

ScopedAStatus RadioSimImpl::getFacilityLockForApp(
    int32_t serial, const std::string& /*fac*/, const std::string& /*pwd*/,
    int32_t /*svcClass*/, const std::string& /*appId*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getFacilityLockForAppResponse(makeResp(serial), 0);
    return ok();
}

ScopedAStatus RadioSimImpl::getAllowedCarriers(int32_t serial) {
    CarrierRestrictions cr;
    cr.status = CarrierRestrictions::CarrierRestrictionStatus::NOT_RESTRICTED;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getAllowedCarriersResponse(makeResp(serial), cr, SimLockMultiSimPolicy::NO_MULTISIM_POLICY);
    return ok();
}

ScopedAStatus RadioSimImpl::setAllowedCarriers(
    int32_t serial, const CarrierRestrictions& /*cr*/, SimLockMultiSimPolicy /*pol*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setAllowedCarriersResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioSimImpl::getCdmaSubscriptionSource(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCdmaSubscriptionSourceResponse(makeResp(serial), CdmaSubscriptionSource::RUIM_SIM);
    return ok();
}

ScopedAStatus RadioSimImpl::setCdmaSubscriptionSource(int32_t serial, CdmaSubscriptionSource /*sub*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCdmaSubscriptionSourceResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioSimImpl::getSimPhonebookCapacity(int32_t serial) {
    PhonebookCapacity cap;
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSimPhonebookCapacityResponse(makeResp(serial), cap);
    return ok();
}

ScopedAStatus RadioSimImpl::reportStkServiceIsRunning(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->reportStkServiceIsRunningResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioSimImpl::changeIccPin2ForApp(int32_t serial, const std::string&, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->changeIccPin2ForAppResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioSimImpl::changeIccPinForApp(int32_t serial, const std::string&, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->changeIccPinForAppResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioSimImpl::getCdmaSubscription(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCdmaSubscriptionResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), "", "", "", "", "");
    return ok();
}
ScopedAStatus RadioSimImpl::getSimPhonebookRecords(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSimPhonebookRecordsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioSimImpl::iccCloseLogicalChannel(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->iccCloseLogicalChannelResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioSimImpl::iccCloseLogicalChannelWithSessionInfo(int32_t serial, const SessionInfo&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->iccCloseLogicalChannelWithSessionInfoResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioSimImpl::iccOpenLogicalChannel(int32_t serial, const std::string&, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->iccOpenLogicalChannelResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1, {});
    return ok();
}
ScopedAStatus RadioSimImpl::iccTransmitApduBasicChannel(int32_t serial, const SimApdu&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->iccTransmitApduBasicChannelResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    return ok();
}
ScopedAStatus RadioSimImpl::iccTransmitApduLogicalChannel(int32_t serial, const SimApdu&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->iccTransmitApduLogicalChannelResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    return ok();
}
ScopedAStatus RadioSimImpl::requestIccSimAuthentication(int32_t serial, int32_t, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->requestIccSimAuthenticationResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    return ok();
}
ScopedAStatus RadioSimImpl::responseAcknowledgement() { return ok(); }
ScopedAStatus RadioSimImpl::sendEnvelope(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendEnvelopeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), "");
    return ok();
}
ScopedAStatus RadioSimImpl::sendEnvelopeWithStatus(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendEnvelopeWithStatusResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    return ok();
}
ScopedAStatus RadioSimImpl::sendTerminalResponseToSim(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->sendTerminalResponseToSimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioSimImpl::setCarrierInfoForImsiEncryption(int32_t serial, const ImsiEncryptionInfo&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCarrierInfoForImsiEncryptionResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioSimImpl::setFacilityLockForApp(int32_t serial, const std::string&, bool, const std::string&, int32_t, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setFacilityLockForAppResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioSimImpl::setSimCardPower(int32_t serial, CardPowerState) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSimCardPowerResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioSimImpl::setUiccSubscription(int32_t serial, const SelectUiccSub&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setUiccSubscriptionResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioSimImpl::supplyIccPin2ForApp(int32_t serial, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->supplyIccPin2ForAppResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioSimImpl::supplyIccPuk2ForApp(int32_t serial, const std::string&, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->supplyIccPuk2ForAppResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioSimImpl::supplyIccPukForApp(int32_t serial, const std::string&, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->supplyIccPukForAppResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioSimImpl::supplySimDepersonalization(int32_t serial, PersoSubstate p, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->supplySimDepersonalizationResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), p, -1);
    return ok();
}
ScopedAStatus RadioSimImpl::updateSimPhonebookRecords(int32_t serial, const PhonebookRecordInfo&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->updateSimPhonebookRecordsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}

}  // namespace g0345d::radio
