#pragma once

#include <C2Component.h>
#include <C2Config.h>
#include <SimpleC2Component.h>
#include <SimpleC2Interface.h>
#include <util/C2InterfaceHelper.h>

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace android {

struct VenusCodecInfo {
    const char *name;
    const char *mediaType;
    uint32_t v4l2PixFmt;
    C2Config::profile_t defaultProfile;
    C2Config::level_t defaultLevel;
    std::vector<uint32_t> profiles;
};

const std::vector<VenusCodecInfo> &GetVenusCodecInfos();
const VenusCodecInfo *FindVenusCodecInfo(const std::string &name);

class VenusDecIntf : public C2InterfaceHelper {
public:
    VenusDecIntf(const std::shared_ptr<C2ReflectorHelper> &helper,
                 const VenusCodecInfo &info);

    std::shared_ptr<C2StreamPictureSizeInfo::output> size() const { return mSize; }
    std::shared_ptr<C2StreamColorAspectsInfo::output> colorAspects() const { return mColorAspects; }
    std::shared_ptr<C2StreamColorAspectsInfo::output> codedColorAspects() const { return mCodedColorAspects; }
    uint32_t getPixelFormat() const { return mPixelFormat->value; }
    c2_status_t setSize(uint32_t w, uint32_t h);

private:
    std::shared_ptr<C2ComponentNameSetting> mName;
    std::shared_ptr<C2ComponentDomainSetting> mDomain;
    std::shared_ptr<C2ComponentKindSetting> mKind;
    std::shared_ptr<C2PortMediaTypeSetting::input> mInputMediaType;
    std::shared_ptr<C2PortMediaTypeSetting::output> mOutputMediaType;
    std::shared_ptr<C2StreamBufferTypeSetting::input> mInputFormat;
    std::shared_ptr<C2StreamBufferTypeSetting::output> mOutputFormat;
    std::shared_ptr<C2StreamProfileLevelInfo::input> mProfileLevel;
    std::shared_ptr<C2StreamPictureSizeInfo::output> mSize;
    std::shared_ptr<C2StreamMaxPictureSizeTuning::output> mMaxSize;
    std::shared_ptr<C2StreamMaxBufferSizeInfo::input> mMaxInputSize;
    std::shared_ptr<C2StreamPixelFormatInfo::output> mPixelFormat;
    std::shared_ptr<C2PortBlockPoolsTuning::output> mOutputPoolIds;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mDefaultColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mCodedColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mColorAspects;
    std::shared_ptr<C2PortReorderBufferDepthTuning::output> mReorderDepth;
    std::shared_ptr<C2PortActualDelayTuning::input> mActualInputDelay;
    std::shared_ptr<C2PortActualDelayTuning::output> mActualOutputDelay;
    std::shared_ptr<C2ActualPipelineDelayTuning> mActualPipelineDelay;
};

class C2VenusDec : public SimpleC2Component {
public:
    C2VenusDec(const VenusCodecInfo &info,
               c2_node_id_t id,
               const std::shared_ptr<VenusDecIntf> &intf);
    ~C2VenusDec() override;

    c2_status_t onInit() override;
    c2_status_t onStop() override;
    void onReset() override;
    void onRelease() override;
    c2_status_t onFlush_sm() override;
    void process(const std::unique_ptr<C2Work> &work,
                 const std::shared_ptr<C2BlockPool> &pool) override;
    c2_status_t drain(uint32_t drainMode,
                      const std::shared_ptr<C2BlockPool> &pool) override;

private:
    struct MmapBuf {
        void *ptr = nullptr;
        size_t len = 0;
        bool queued = false;
    };

    bool openDevice();
    void closeDevice();
    bool setupCapture();
    void unmapCapture();
    void drainEventsAndOutput(const std::shared_ptr<C2BlockPool> &pool,
                              const std::unique_ptr<C2Work> &currentWork,
                              bool waitForEos,
                              bool eosMode);
    bool handleSourceChange();
    bool emitDecodedFrame(uint32_t bufIdx, uint32_t bytesused, uint64_t tsUs,
                          uint32_t v4l2Flags,
                          const std::shared_ptr<C2BlockPool> &pool,
                          const std::unique_ptr<C2Work> &currentWork,
                          bool isEos);
    int findFreeOutputBuf();
    void reclaimOutputBufs();

    VenusCodecInfo mInfo;
    std::shared_ptr<VenusDecIntf> mIntf;

    int mFd = -1;
    bool mOutStreaming = false;
    bool mCapStreaming = false;
    bool mSentStop = false;
    bool mSignalledError = false;
    bool mPendingSizeUpdate = false;

    uint32_t mWidth = 320;
    uint32_t mHeight = 240;
    uint32_t mCropW = 320;
    uint32_t mCropH = 240;
    uint32_t mCropLeft = 0;
    uint32_t mCropTop = 0;
    uint32_t mStride = 320;
    uint32_t mSliceHeight = 240;

    std::vector<MmapBuf> mOutBufs;
    std::vector<MmapBuf> mCapBufs;
    std::vector<uint8_t> mSavedCsd;
    bool mNeedCsdPrepend = true;
    uint64_t mInFrameCount = 0;
    uint64_t mOutFrameCount = 0;

    struct PendingMeta {
        uint64_t frameIndex;
        uint64_t timestamp;
        uint32_t flags;
    };
    std::deque<PendingMeta> mPendingFrames;
};

} // namespace android
