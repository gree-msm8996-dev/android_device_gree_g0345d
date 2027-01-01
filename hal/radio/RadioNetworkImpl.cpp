#include "RadioHal.h"

#include <aidl/android/hardware/radio/network/AccessTechnologySpecificInfo.h>
#include <aidl/android/hardware/radio/network/CellIdentity.h>
#include <aidl/android/hardware/radio/network/CellIdentityGsm.h>
#include <aidl/android/hardware/radio/network/CellIdentityLte.h>
#include <aidl/android/hardware/radio/network/CellIdentityWcdma.h>
#include <aidl/android/hardware/radio/network/EmergencyRegResult.h>
#include <aidl/android/hardware/radio/network/GsmSignalStrength.h>
#include <aidl/android/hardware/radio/network/LteSignalStrength.h>
#include <aidl/android/hardware/radio/network/RegState.h>
#include <aidl/android/hardware/radio/network/RegStateResult.h>
#include <aidl/android/hardware/radio/network/SignalStrength.h>
#include <aidl/android/hardware/radio/network/UsageSetting.h>
#include <aidl/android/hardware/radio/network/WcdmaSignalStrength.h>

#include <climits>
#include <optional>
#include <cstdio>

namespace g0345d::radio {

using ::aidl::android::hardware::radio::AccessNetwork;
using ::aidl::android::hardware::radio::RadioTechnologyFamily;
using ::aidl::android::hardware::radio::network::AccessTechnologySpecificInfo;
using ::aidl::android::hardware::radio::network::CdmaRoamingType;
using ::aidl::android::hardware::radio::network::CellIdentity;
using ::aidl::android::hardware::radio::network::CellIdentityGsm;
using ::aidl::android::hardware::radio::network::CellIdentityLte;
using ::aidl::android::hardware::radio::network::CellIdentityWcdma;
using ::aidl::android::hardware::radio::network::EmergencyMode;
using ::aidl::android::hardware::radio::network::EmergencyNetworkScanTrigger;
using ::aidl::android::hardware::radio::network::EmergencyRegResult;
using ::aidl::android::hardware::radio::network::IRadioNetworkIndication;
using ::aidl::android::hardware::radio::network::IRadioNetworkResponse;
using ::aidl::android::hardware::radio::network::NetworkScanRequest;
using ::aidl::android::hardware::radio::network::NrDualConnectivityState;
using ::aidl::android::hardware::radio::network::RadioAccessSpecifier;
using ::aidl::android::hardware::radio::network::RadioBandMode;
using ::aidl::android::hardware::radio::network::RegState;
using ::aidl::android::hardware::radio::network::RegStateResult;
using ::aidl::android::hardware::radio::network::SignalStrength;
using ::aidl::android::hardware::radio::network::SignalThresholdInfo;
using ::aidl::android::hardware::radio::network::UsageSetting;

static RadioTechnology mapQmiRadioIf(uint8_t rif) {
    switch (rif) {
        case 1: return RadioTechnology::IS95A;
        case 2: return RadioTechnology::EVDO_A;
        case 4: return RadioTechnology::GSM;
        case 5: return RadioTechnology::UMTS;
        case 8: return RadioTechnology::LTE;
        case 9: return RadioTechnology::TD_SCDMA;
        default: return RadioTechnology::UNKNOWN;
    }
}

static std::string fmtMcc(uint16_t mcc) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%03u", mcc);
    return buf;
}

static std::string fmtMnc(uint16_t mnc, bool threeDigit = false) {
    char buf[8];
    snprintf(buf, sizeof(buf), threeDigit ? "%03u" : "%02u", mnc);
    return buf;
}

RadioNetworkImpl::RadioNetworkImpl(QmiClient& qmi) : qmi_(qmi) {
    usageSetting_ = UsageSetting::VOICE_CENTRIC;
}

ScopedAStatus RadioNetworkImpl::setResponseFunctions(
    const std::shared_ptr<IRadioNetworkResponse>& resp,
    const std::shared_ptr<IRadioNetworkIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioNetwork::setResponseFunctions");
    return ok();
}

void RadioNetworkImpl::notifyNetworkStateChanged() {
    std::shared_ptr<IRadioNetworkIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ind = ind_;
    }
    if (!ind) return;
    ind->networkStateChanged(RadioIndicationType::UNSOLICITED);

    // Safety net for initial attach / SIM hot-swap: after a serving-system change,
    // actively query NAS signal info once so the status bar does not stay empty if
    // the modem's signal-info indication is delayed or missed.
    auto r = qmi_.sendRecv(QMI_SVC_NAS, 0x004F, {}, 1000);
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        SignalStrength ss = buildSignalStrength(tlvs);
        ind->currentSignalStrength(RadioIndicationType::UNSOLICITED, ss);
    }
}

SignalStrength RadioNetworkImpl::buildSignalStrength(const std::vector<TlvView>& tlvs) {
    SignalStrength ss;
    // Set AIDL "invalid" sentinels
    ss.gsm.signalStrength = 99;
    ss.gsm.bitErrorRate = 99;
    ss.gsm.timingAdvance = INT_MAX;
    ss.wcdma.signalStrength = 99;
    ss.wcdma.bitErrorRate = 99;
    ss.wcdma.rscp = 255;
    ss.wcdma.ecno = 255;
    ss.lte.signalStrength = 99;
    ss.lte.rsrp = INT_MAX;
    ss.lte.rsrq = INT_MAX;
    ss.lte.rssnr = INT_MAX;
    ss.lte.cqi = INT_MAX;
    ss.lte.timingAdvance = INT_MAX;
    ss.lte.cqiTableIndex = INT_MAX;
    ss.cdma.dbm = INT_MAX;
    ss.cdma.ecio = INT_MAX;
    ss.evdo.dbm = INT_MAX;
    ss.evdo.ecio = INT_MAX;
    ss.evdo.signalNoiseRatio = INT_MAX;
    ss.tdscdma.signalStrength = 99;
    ss.tdscdma.bitErrorRate = 99;
    ss.tdscdma.rscp = 255;
    ss.nr.ssRsrp = INT_MAX;
    ss.nr.ssRsrq = INT_MAX;
    ss.nr.ssSinr = INT_MAX;
    ss.nr.csiRsrp = INT_MAX;
    ss.nr.csiRsrq = INT_MAX;
    ss.nr.csiSinr = INT_MAX;

    if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 1) {  // GSM rssi (dBm int8)
        int rssi = t->i8(0);
        int asu = (rssi + 113) / 2;
        if (asu < 0) asu = 0;
        if (asu > 31) asu = 31;
        ss.gsm.signalStrength = asu;
    }
    if (const TlvView* t = findTlv(tlvs, 0x13); t && t->len >= 3) {  // WCDMA rssi(i8 dBm), ecio(i16 0.1dB)
        int rssi = t->i8(0);
        int ecio = t->i16(1);
        int asu = (rssi + 113) / 2;
        if (asu < 0) asu = 0;
        if (asu > 31) asu = 31;
        ss.wcdma.signalStrength = asu;
        int rscp = rssi + 120;  // TS 27.007 ASU (dBm + 120)
        if (rscp < 0) rscp = 0;
        if (rscp > 96) rscp = 96;
        ss.wcdma.rscp = rscp;
        int ecno = (ecio + 240) / 5;  // 0.1 dB -> Ec/No ASU
        if (ecno < 0) ecno = 0;
        if (ecno > 49) ecno = 49;
        ss.wcdma.ecno = ecno;
    }
    if (const TlvView* t = findTlv(tlvs, 0x19); t && t->len >= 2) {  // WCDMA RSCP (dBm int16)
        int rscpDbm = t->i16(0);
        if (rscpDbm <= 0 && rscpDbm >= -120) {
            ss.wcdma.rscp = rscpDbm + 120;
        }
    }
    if (const TlvView* t = findTlv(tlvs, 0x14); t && t->len >= 6) {  // LTE rssi(i8), rsrq(i8), rsrp(i16), snr(i16)
        int rssi = t->i8(0);
        int rsrq = -t->i8(1);
        int rsrp = -t->i16(2);
        int snr = t->i16(4);  // already in 0.1 dB units (e.g. -26 = -2.6 dB)
        int asu = (rssi + 113) / 2;
        if (asu < 0) asu = 0;
        if (asu > 31) asu = 31;
        ss.lte.signalStrength = asu;
        ss.lte.rsrq = (rsrq >= 3 && rsrq <= 20) ? rsrq : INT_MAX;
        ss.lte.rsrp = (rsrp >= 44 && rsrp <= 140) ? rsrp : INT_MAX;
        ss.lte.rssnr = (snr >= -200 && snr <= 300) ? snr : INT_MAX;
    }
    return ss;
}

void RadioNetworkImpl::notifySignalStrengthInd(const std::vector<uint8_t>& tlvPayload) {
    auto tlvs = parseTlvs(tlvPayload.data(), tlvPayload.size());
    SignalStrength ss = buildSignalStrength(tlvs);
    std::shared_ptr<IRadioNetworkIndication> ind;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ind = ind_;
    }
    if (ind) ind->currentSignalStrength(RadioIndicationType::UNSOLICITED, ss);
}

RegStateResult RadioNetworkImpl::queryRegState(bool isData) {
    RegStateResult out;
    out.regState = RegState::NOT_REG_MT_NOT_SEARCHING_OP;
    out.rat = RadioTechnology::UNKNOWN;
    out.reasonForDenial = ::aidl::android::hardware::radio::network::RegistrationFailCause::NONE;

    auto r = qmi_.sendRecv(QMI_SVC_NAS, 0x0024);  // NAS_GET_SERVING_SYSTEM
    if (!r.ok()) return out;

    auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
    uint8_t reg = 0, csAttach = 0, psAttach = 0;
    RadioTechnology rat = RadioTechnology::UNKNOWN;
    if (const TlvView* t = findTlv(tlvs, 0x01); t && t->len >= 5) {
        reg = t->u8(0);
        csAttach = t->u8(1);
        psAttach = t->u8(2);
        uint8_t nradio = t->u8(4);
        if (nradio > 0 && t->len >= 6) {
            rat = mapQmiRadioIf(t->u8(5));
        }
    }

    uint8_t attached = isData ? psAttach : csAttach;
    uint8_t roam = 1;  // 0=roaming, 1=home
    if (const TlvView* t = findTlv(tlvs, 0x10); t && t->len >= 1) {
        roam = t->u8(0);
    }

    // On LTE-only networks (e.g. China Telecom 46011), cs_attach can be 2 while ps_attach==1.
    // Report REG_HOME/REG_ROAMING for both data and voice when LTE is registered so Android shows 4G + carrier.
    bool registered = (reg == 1) && (attached == 1 || (rat == RadioTechnology::LTE && psAttach == 1));
    if (registered) {
        out.regState = (roam == 0) ? RegState::REG_ROAMING : RegState::REG_HOME;
        out.rat = rat;
    } else if (reg == 2 || reg == 4) {
        out.regState = RegState::NOT_REG_MT_SEARCHING_OP;
    } else if (reg == 3) {
        out.regState = RegState::REG_DENIED;
    }

    std::string mccStr, mncStr;
    if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 4) {
        uint16_t mcc = t->u16(0);
        uint16_t mnc = t->u16(2);
        if (mcc > 0 && mcc < 1000) {
            mccStr = fmtMcc(mcc);
            mncStr = fmtMnc(mnc);
            out.registeredPlmn = mccStr + mncStr;
        }
    }

    // Fill CellIdentity from NAS_GET_SERVING_SYSTEM (0x1D cell_id, 0x24 tac), NAS_GET_SYS_INFO (0x19), and NAS_GET_RF_BAND_INFO (0x0031)
    if (out.regState == RegState::REG_HOME || out.regState == RegState::REG_ROAMING) {
        if (rat == RadioTechnology::LTE) {
            CellIdentityLte lte;
            lte.mcc = mccStr;
            lte.mnc = mncStr;
            lte.ci = INT_MAX;
            lte.pci = INT_MAX;
            lte.tac = INT_MAX;
            lte.earfcn = INT_MAX;
            lte.bandwidth = INT_MAX;
            if (const TlvView* t = findTlv(tlvs, 0x1D); t && t->len >= 4) {
                lte.ci = static_cast<int32_t>(t->u32(0));
            }
            if (const TlvView* t = findTlv(tlvs, 0x24); t && t->len >= 2) {
                lte.tac = t->u16(0);
            }
            auto si = qmi_.sendRecv(QMI_SVC_NAS, 0x004D);
            if (si.ok()) {
                auto sit = parseTlvs(si.tlvPayload.data(), si.tlvPayload.size());
                // Live-verified TLV 0x19 (29 bytes): cell_id_valid@11, cell_id@12..15, tac_valid@26, tac@27..28
                if (const TlvView* t = findTlv(sit, 0x19); t && t->len >= 29) {
                    if (t->u8(11) == 1) lte.ci = static_cast<int32_t>(t->u32(12));
                    if (t->u8(26) == 1) lte.tac = t->u16(27);
                }
            }
            auto rf = qmi_.sendRecv(QMI_SVC_NAS, 0x0031);
            if (rf.ok()) {
                auto rft = parseTlvs(rf.tlvPayload.data(), rf.tlvPayload.size());
                if (const TlvView* t = findTlv(rft, 0x01); t && t->len >= 6 && t->u8(0) >= 1) {
                    lte.earfcn = t->u16(4);
                }
            }
            out.cellIdentity = CellIdentity::make<CellIdentity::Tag::lte>(lte);
        } else {
            auto si = qmi_.sendRecv(QMI_SVC_NAS, 0x004D);
            if (si.ok()) {
                auto sit = parseTlvs(si.tlvPayload.data(), si.tlvPayload.size());
                if (rat == RadioTechnology::UMTS) {
                    CellIdentityWcdma w;
                    w.mcc = mccStr;
                    w.mnc = mncStr;
                    w.lac = INT_MAX;
                    w.cid = INT_MAX;
                    w.psc = INT_MAX;
                    w.uarfcn = INT_MAX;
                    if (const TlvView* t = findTlv(sit, 0x1D); t && t->len >= 15) {
                        w.lac = t->u16(7);
                        w.cid = static_cast<int32_t>(t->u32(9));
                    }
                    out.cellIdentity = CellIdentity::make<CellIdentity::Tag::wcdma>(w);
                } else if (rat == RadioTechnology::GSM) {
                    CellIdentityGsm g;
                    g.mcc = mccStr;
                    g.mnc = mncStr;
                    g.lac = INT_MAX;
                    g.cid = INT_MAX;
                    g.arfcn = INT_MAX;
                    g.bsic = 0x7F;
                    if (const TlvView* t = findTlv(sit, 0x1C); t && t->len >= 15) {
                        g.lac = t->u16(7);
                        g.cid = static_cast<int32_t>(t->u32(9));
                    }
                    out.cellIdentity = CellIdentity::make<CellIdentity::Tag::gsm>(g);
                }
            }
        }
    }
    return out;
}

ScopedAStatus RadioNetworkImpl::getVoiceRegistrationState(int32_t serial) {
    auto res = queryRegState(false);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getVoiceRegistrationStateResponse(makeResp(serial), res);
    return ok();
}

ScopedAStatus RadioNetworkImpl::getDataRegistrationState(int32_t serial) {
    auto res = queryRegState(true);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getDataRegistrationStateResponse(makeResp(serial), res);
    return ok();
}

ScopedAStatus RadioNetworkImpl::getOperator(int32_t serial) {
    std::string longName, shortName, numeric;
    auto r = qmi_.sendRecv(QMI_SVC_NAS, 0x0024);
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 5) {
            uint16_t mcc = t->u16(0);
            uint16_t mnc = t->u16(2);
            uint8_t dlen = t->u8(4);
            if (mcc > 0 && mcc < 1000) numeric = fmtMcc(mcc) + fmtMnc(mnc);
            if (5u + dlen <= t->len && dlen > 0) {
                longName.assign(reinterpret_cast<const char*>(t->data + 5), dlen);
                shortName = longName;
            }
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getOperatorResponse(makeResp(serial), longName, shortName, numeric);
    return ok();
}

ScopedAStatus RadioNetworkImpl::getSignalStrength(int32_t serial) {
    std::vector<TlvView> empty;
    SignalStrength ss = buildSignalStrength(empty);
    auto r = qmi_.sendRecv(QMI_SVC_NAS, 0x004F);  // NAS_GET_SIGNAL_INFO
    if (r.ok()) {
        auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
        ss = buildSignalStrength(tlvs);
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSignalStrengthResponse(makeResp(serial), ss);
    return ok();
}

ScopedAStatus RadioNetworkImpl::getVoiceRadioTechnology(int32_t serial) {
    auto rs = queryRegState(false);
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getVoiceRadioTechnologyResponse(makeResp(serial), rs.rat);
    return ok();
}

ScopedAStatus RadioNetworkImpl::getNetworkSelectionMode(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getNetworkSelectionModeResponse(makeResp(serial), false);
    return ok();
}

ScopedAStatus RadioNetworkImpl::setNetworkSelectionModeAutomatic(int32_t serial) {
    TlvWriter w;
    w.addU8(0x01, 1);  // automatic
    qmi_.sendRecv(QMI_SVC_NAS, 0x0022, w.bytes());  // NAS_INITIATE_NETWORK_REGISTER
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setNetworkSelectionModeAutomaticResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioNetworkImpl::setNetworkSelectionModeManual(
    int32_t serial, const std::string& /*op*/, AccessNetwork /*ran*/) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setNetworkSelectionModeManualResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}

ScopedAStatus RadioNetworkImpl::getAllowedNetworkTypesBitmap(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getAllowedNetworkTypesBitmapResponse(makeResp(serial), allowedNetworkTypes_);
    return ok();
}

ScopedAStatus RadioNetworkImpl::setAllowedNetworkTypesBitmap(int32_t serial, int32_t bitmap) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        allowedNetworkTypes_ = bitmap;
    }
    // Map to QMI NAS_SET_SYSTEM_SELECTION_PREFERENCE (0x0033) mode_pref bitmask:
    // bit0=CDMA1x, bit1=EVDO, bit2=GSM, bit3=UMTS, bit4=LTE, bit5=TD-SCDMA
    uint16_t modePref = 0x001C;  // GSM|UMTS|LTE default
    if (bitmap & 0x0003) modePref |= 0x0004;
    if (bitmap & 0x0F04) modePref |= 0x0008;
    if (bitmap & 0x2000) modePref |= 0x0010;
    TlvWriter w;
    w.addU16(0x11, modePref);
    qmi_.sendRecv(QMI_SVC_NAS, 0x0033, w.bytes());
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setAllowedNetworkTypesBitmapResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioNetworkImpl::getAvailableBandModes(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getAvailableBandModesResponse(makeResp(serial), {RadioBandMode::BAND_MODE_UNSPECIFIED});
    return ok();
}
ScopedAStatus RadioNetworkImpl::getAvailableNetworks(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getAvailableNetworksResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    return ok();
}
ScopedAStatus RadioNetworkImpl::getBarringInfo(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getBarringInfoResponse(makeResp(serial), CellIdentity{}, {});
    return ok();
}
ScopedAStatus RadioNetworkImpl::getCdmaRoamingPreference(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCdmaRoamingPreferenceResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), CdmaRoamingType::HOME_NETWORK);
    return ok();
}
ScopedAStatus RadioNetworkImpl::getCellInfoList(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getCellInfoListResponse(makeResp(serial), {});
    return ok();
}
ScopedAStatus RadioNetworkImpl::getImsRegistrationState(int32_t serial) {
    bool isRegistered = false;
    if (qmi_.hasService(QMI_SVC_IMSA)) {
        auto r = qmi_.sendRecv(QMI_SVC_IMSA, 0x0020, {}, 2000);  // IMSA_GET_REGISTRATION_STATUS
        if (r.ok()) {
            auto tlvs = parseTlvs(r.tlvPayload.data(), r.tlvPayload.size());
            if (const TlvView* t = findTlv(tlvs, 0x12); t && t->len >= 4) {
                // 0=NOT_REG, 1=REGISTERING, 2=REGISTERED, 3=LIMITED
                isRegistered = (t->u32() == 2);
            }
        }
    }
    std::shared_ptr<IRadioNetworkResponse> resp;
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp = resp_;
    }
    if (resp) {
        resp->getImsRegistrationStateResponse(makeResp(serial), isRegistered,
                RadioTechnologyFamily::THREE_GPP);
    }
    return ok();
}
ScopedAStatus RadioNetworkImpl::getSystemSelectionChannels(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getSystemSelectionChannelsResponse(makeResp(serial), {});
    return ok();
}
ScopedAStatus RadioNetworkImpl::isNrDualConnectivityEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->isNrDualConnectivityEnabledResponse(makeResp(serial), false);
    return ok();
}
ScopedAStatus RadioNetworkImpl::responseAcknowledgement() { return ok(); }
ScopedAStatus RadioNetworkImpl::setBandMode(int32_t serial, RadioBandMode) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setBandModeResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setBarringPassword(int32_t serial, const std::string&, const std::string&, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setBarringPasswordResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setCdmaRoamingPreference(int32_t serial, CdmaRoamingType) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCdmaRoamingPreferenceResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setCellInfoListRate(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCellInfoListRateResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setIndicationFilter(int32_t serial, int32_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setIndicationFilterResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setLinkCapacityReportingCriteria(int32_t serial, int32_t, int32_t, int32_t, const std::vector<int32_t>&, const std::vector<int32_t>&, AccessNetwork) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setLinkCapacityReportingCriteriaResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setLocationUpdates(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setLocationUpdatesResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setNrDualConnectivityState(int32_t serial, NrDualConnectivityState) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setNrDualConnectivityStateResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setSignalStrengthReportingCriteria(int32_t serial, const std::vector<SignalThresholdInfo>&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSignalStrengthReportingCriteriaResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setSuppServiceNotifications(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSuppServiceNotificationsResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setSystemSelectionChannels(int32_t serial, bool, const std::vector<RadioAccessSpecifier>&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSystemSelectionChannelsResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::startNetworkScan(int32_t serial, const NetworkScanRequest&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->startNetworkScanResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::stopNetworkScan(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->stopNetworkScanResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::supplyNetworkDepersonalization(int32_t serial, const std::string&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->supplyNetworkDepersonalizationResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    return ok();
}
ScopedAStatus RadioNetworkImpl::setUsageSetting(int32_t serial, UsageSetting u) {
    std::lock_guard<std::mutex> lk(mu_);
    usageSetting_ = u;
    if (resp_) resp_->setUsageSettingResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::getUsageSetting(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->getUsageSettingResponse(makeResp(serial), usageSetting_);
    return ok();
}
ScopedAStatus RadioNetworkImpl::setEmergencyMode(int32_t serial, EmergencyMode) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setEmergencyModeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), EmergencyRegResult{});
    return ok();
}
ScopedAStatus RadioNetworkImpl::triggerEmergencyNetworkScan(int32_t serial, const EmergencyNetworkScanTrigger&) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->triggerEmergencyNetworkScanResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::cancelEmergencyNetworkScan(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->cancelEmergencyNetworkScanResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::exitEmergencyMode(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->exitEmergencyModeResponse(makeResp(serial));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setNullCipherAndIntegrityEnabled(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setNullCipherAndIntegrityEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::isNullCipherAndIntegrityEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->isNullCipherAndIntegrityEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    return ok();
}
ScopedAStatus RadioNetworkImpl::isN1ModeEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->isN1ModeEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    return ok();
}
ScopedAStatus RadioNetworkImpl::setN1ModeEnabled(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setN1ModeEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::isCellularIdentifierTransparencyEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->isCellularIdentifierTransparencyEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    return ok();
}
ScopedAStatus RadioNetworkImpl::setCellularIdentifierTransparencyEnabled(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setCellularIdentifierTransparencyEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::setSecurityAlgorithmsUpdatedEnabled(int32_t serial, bool) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->setSecurityAlgorithmsUpdatedEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    return ok();
}
ScopedAStatus RadioNetworkImpl::isSecurityAlgorithmsUpdatedEnabled(int32_t serial) {
    std::lock_guard<std::mutex> lk(mu_);
    if (resp_) resp_->isSecurityAlgorithmsUpdatedEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    return ok();
}

// ---------------------------------------------------------------------------
// IRadioIms (AIDL v2) compatibility service.
// The vendor IMS stack itself is G0345dImsService; the framework still requires
// this radio HAL interface when android.hardware.telephony.ims is declared.
// ---------------------------------------------------------------------------
RadioImsImpl::RadioImsImpl(QmiClient&) {}

ScopedAStatus RadioImsImpl::setResponseFunctions(
    const std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse>& resp,
    const std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsIndication>& ind) {
    std::lock_guard<std::mutex> lk(mu_);
    resp_ = resp;
    ind_ = ind;
    RLOGI("IRadioIms::setResponseFunctions");
    return ok();
}

ScopedAStatus RadioImsImpl::setSrvccCallInfo(
    int32_t serial,
    const std::vector<::aidl::android::hardware::radio::ims::SrvccCall>&) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->setSrvccCallInfoResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioImsImpl::updateImsRegistrationInfo(
    int32_t serial,
    const ::aidl::android::hardware::radio::ims::ImsRegistration&) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->updateImsRegistrationInfoResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioImsImpl::startImsTraffic(
    int32_t serial, int32_t,
    ::aidl::android::hardware::radio::ims::ImsTrafficType,
    ::aidl::android::hardware::radio::AccessNetwork,
    ::aidl::android::hardware::radio::ims::ImsCall::Direction) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->startImsTrafficResponse(makeResp(serial), std::nullopt);
    return ok();
}

ScopedAStatus RadioImsImpl::stopImsTraffic(int32_t serial, int32_t) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->stopImsTrafficResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioImsImpl::triggerEpsFallback(
    int32_t serial,
    ::aidl::android::hardware::radio::ims::EpsFallbackReason) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->triggerEpsFallbackResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioImsImpl::sendAnbrQuery(
    int32_t serial,
    ::aidl::android::hardware::radio::ims::ImsStreamType,
    ::aidl::android::hardware::radio::ims::ImsStreamDirection,
    int32_t) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->sendAnbrQueryResponse(makeResp(serial));
    return ok();
}

ScopedAStatus RadioImsImpl::updateImsCallStatus(
    int32_t serial,
    const std::vector<::aidl::android::hardware::radio::ims::ImsCall>&) {
    std::shared_ptr<::aidl::android::hardware::radio::ims::IRadioImsResponse> resp;
    { std::lock_guard<std::mutex> lk(mu_); resp = resp_; }
    if (resp) resp->updateImsCallStatusResponse(makeResp(serial));
    return ok();
}

}  // namespace g0345d::radio
