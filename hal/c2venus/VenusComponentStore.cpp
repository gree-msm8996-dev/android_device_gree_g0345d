#define LOG_TAG "VenusComponentStore"

#include "C2VenusDec.h"
#include "C2VenusEnc.h"

#include <C2Component.h>
#include <C2PlatformSupport.h>
#include <log/log.h>
#include <util/C2InterfaceHelper.h>

#include <memory>
#include <mutex>
#include <vector>

namespace android {

class VenusComponentStore : public C2ComponentStore {
public:
    VenusComponentStore()
        : mReflector(std::make_shared<C2ReflectorHelper>()),
          mPlatformStore(GetCodec2PlatformComponentStore()) {
        for (const auto &info : GetVenusCodecInfos()) {
            auto t = std::make_shared<C2Component::Traits>();
            t->name = info.name;
            t->domain = C2Component::DOMAIN_VIDEO;
            t->kind = C2Component::KIND_DECODER;
            t->rank = 10; // Prefer hardware Venus over software codecs (rank >= 0x100)
            t->mediaType = info.mediaType;
            mTraits.push_back(t);
        }
        for (const auto &info : GetVenusEncCodecInfos()) {
            auto t = std::make_shared<C2Component::Traits>();
            t->name = info.name;
            t->domain = C2Component::DOMAIN_VIDEO;
            t->kind = C2Component::KIND_ENCODER;
            t->rank = 10; // Prefer hardware Venus over software codecs (rank >= 0x100)
            t->mediaType = info.mediaType;
            mTraits.push_back(t);
        }
    }

    ~VenusComponentStore() override = default;

    C2String getName() const override { return "default"; }

    c2_status_t createComponent(
            C2String name, std::shared_ptr<C2Component> *const component) override {
        if (const VenusCodecInfo *info = FindVenusCodecInfo(name)) {
            auto intf = std::make_shared<VenusDecIntf>(mReflector, *info);
            *component = std::make_shared<C2VenusDec>(*info, nextId(), intf);
            ALOGI("Created Venus decoder component: %s", name.c_str());
            return C2_OK;
        }
        if (const VenusEncCodecInfo *encInfo = FindVenusEncCodecInfo(name)) {
            auto intf = std::make_shared<VenusEncIntf>(mReflector, *encInfo);
            *component = std::make_shared<C2VenusEnc>(*encInfo, nextId(), intf);
            ALOGI("Created Venus encoder component: %s", name.c_str());
            return C2_OK;
        }
        return C2_NOT_FOUND;
    }

    c2_status_t createInterface(
            C2String name, std::shared_ptr<C2ComponentInterface> *const interface) override {
        if (const VenusCodecInfo *info = FindVenusCodecInfo(name)) {
            auto intf = std::make_shared<VenusDecIntf>(mReflector, *info);
            *interface = std::make_shared<SimpleC2Interface<VenusDecIntf>>(info->name, nextId(), intf);
            return C2_OK;
        }
        if (const VenusEncCodecInfo *encInfo = FindVenusEncCodecInfo(name)) {
            auto intf = std::make_shared<VenusEncIntf>(mReflector, *encInfo);
            *interface = std::make_shared<SimpleC2Interface<VenusEncIntf>>(encInfo->name, nextId(), intf);
            return C2_OK;
        }
        return C2_NOT_FOUND;
    }

    std::vector<std::shared_ptr<const C2Component::Traits>> listComponents() override {
        return mTraits;
    }

    c2_status_t copyBuffer(
            std::shared_ptr<C2GraphicBuffer> src, std::shared_ptr<C2GraphicBuffer> dst) override {
        return mPlatformStore ? mPlatformStore->copyBuffer(src, dst) : C2_OMITTED;
    }

    c2_status_t query_sm(
            const std::vector<C2Param *> &stackParams,
            const std::vector<C2Param::Index> &heapParamIndices,
            std::vector<std::unique_ptr<C2Param>> *const heapParams) const override {
        return mPlatformStore ? mPlatformStore->query_sm(stackParams, heapParamIndices, heapParams)
                              : C2_OK;
    }

    c2_status_t config_sm(
            const std::vector<C2Param *> &params,
            std::vector<std::unique_ptr<C2SettingResult>> *const failures) override {
        return mPlatformStore ? mPlatformStore->config_sm(params, failures) : C2_OK;
    }

    std::shared_ptr<C2ParamReflector> getParamReflector() const override {
        return mReflector;
    }

    c2_status_t querySupportedParams_nb(
            std::vector<std::shared_ptr<C2ParamDescriptor>> *const params) const override {
        return mPlatformStore ? mPlatformStore->querySupportedParams_nb(params) : C2_OK;
    }

    c2_status_t querySupportedValues_sm(
            std::vector<C2FieldSupportedValuesQuery> &fields) const override {
        return mPlatformStore ? mPlatformStore->querySupportedValues_sm(fields) : C2_OK;
    }

private:
    c2_node_id_t nextId() {
        std::lock_guard<std::mutex> lock(mMutex);
        return ++mNextId;
    }

    std::shared_ptr<C2ReflectorHelper> mReflector;
    std::shared_ptr<C2ComponentStore> mPlatformStore;
    std::vector<std::shared_ptr<const C2Component::Traits>> mTraits;
    std::mutex mMutex;
    c2_node_id_t mNextId = 100;
};

std::shared_ptr<C2ComponentStore> CreateVenusComponentStore() {
    static std::mutex sMutex;
    static std::shared_ptr<C2ComponentStore> sStore;
    std::lock_guard<std::mutex> lock(sMutex);
    if (!sStore) {
        sStore = std::make_shared<VenusComponentStore>();
    }
    return sStore;
}

} // namespace android
