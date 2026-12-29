#pragma once

#include <C2Component.h>
#include <C2Config.h>
#include <SimpleC2Component.h>
#include <SimpleC2Interface.h>
#include <util/C2InterfaceHelper.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace android {

struct VenusEncCodecInfo {
    const char *name;
    const char *mediaType;
    uint32_t v4l2PixFmt;
    C2Config::profile_t defaultProfile;
    C2Config::level_t defaultLevel;
    std::vector<uint32_t> profiles;
};

const std::vector<VenusEncCodecInfo> &GetVenusEncCodecInfos();
const VenusEncCodecInfo *FindVenusEncCodecInfo(const std::string &name);

class VenusEncIntf : public C2InterfaceHelper {
public:
    VenusEncIntf(const std::shared_ptr<C2ReflectorHelper> &helper,
                 const VenusEncCodecInfo &info);

    std::shared_ptr<C2StreamPictureSizeInfo::input> size() const { return mSize; }
    std::shared_ptr<C2StreamFrameRateInfo::output> frameRate() const { return mFrameRate; }
    std::shared_ptr<C2StreamBitrateInfo::output> bitrate() const { return mBitrate; }
    std::shared_ptr<C2StreamBitrateModeTuning::output> bitrateMode() const { return mBitrateMode; }
    std::shared_ptr<C2StreamSyncFrameIntervalTuning::output> syncFramePeriod() const { return mSyncFramePeriod; }
    std::shared_ptr<C2StreamProfileLevelInfo::output> profileLevel() const { return mProfileLevel; }
    std::shared_ptr<C2StreamColorAspectsInfo::output> codedColorAspects() const { return mCodedColorAspects; }
    bool takeRequestSyncFrame();

private:
    std::shared_ptr<C2ComponentNameSetting> mName;
    std::shared_ptr<C2ComponentDomainSetting> mDomain;
    std::shared_ptr<C2ComponentKindSetting> mKind;
    std::shared_ptr<C2PortMediaTypeSetting::input> mInputMediaType;
    std::shared_ptr<C2PortMediaTypeSetting::output> mOutputMediaType;
    std::shared_ptr<C2StreamBufferTypeSetting::input> mInputFormat;
    std::shared_ptr<C2StreamBufferTypeSetting::output> mOutputFormat;
    std::shared_ptr<C2StreamPictureSizeInfo::input> mSize;
    std::shared_ptr<C2StreamPixelFormatInfo::input> mPixelFormat;
    std::shared_ptr<C2StreamUsageTuning::input> mUsage;
    std::shared_ptr<C2StreamFrameRateInfo::output> mFrameRate;
    std::shared_ptr<C2StreamBitrateInfo::output> mBitrate;
    std::shared_ptr<C2StreamBitrateModeTuning::output> mBitrateMode;
    std::shared_ptr<C2StreamSyncFrameIntervalTuning::output> mSyncFramePeriod;
    std::shared_ptr<C2StreamRequestSyncFrameTuning::output> mRequestSyncFrame;
    std::shared_ptr<C2StreamProfileLevelInfo::output> mProfileLevel;
    std::shared_ptr<C2StreamColorAspectsInfo::input> mColorAspects;
    std::shared_ptr<C2StreamColorAspectsInfo::output> mCodedColorAspects;
    std::shared_ptr<C2PortBlockPoolsTuning::output> mOutputPoolIds;
    std::shared_ptr<C2PortActualDelayTuning::input> mActualInputDelay;
    std::shared_ptr<C2PortActualDelayTuning::output> mActualOutputDelay;
    std::shared_ptr<C2ActualPipelineDelayTuning> mActualPipelineDelay;
};

class C2VenusEnc : public SimpleC2Component {
public:
    C2VenusEnc(const VenusEncCodecInfo &info,
               c2_node_id_t id,
               const std::shared_ptr<VenusEncIntf> &intf);
    ~C2VenusEnc() override;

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

    struct PendingFrame {
        uint64_t frameIndex = 0;
        uint64_t timestampUs = 0;
        uint32_t flags = 0;
    };

    bool openDevice();
    void closeDevice();
    bool configureAndStart(uint32_t width, uint32_t height);
    void stopAndUnmap();
    void setCtrl(uint32_t id, int32_t val, const char *name);
    int findFreeOutputBuf();
    void reclaimOutputBufs();
    void drainOutput(const std::shared_ptr<C2BlockPool> &pool,
                     const std::unique_ptr<C2Work> &currentWork,
                     bool waitForEos,
                     bool eosMode);
    bool emitEncodedPacket(uint32_t bufIdx, uint32_t bytesused, uint64_t tsUs,
                           uint32_t v4l2Flags,
                           const std::shared_ptr<C2BlockPool> &pool,
                           const std::unique_ptr<C2Work> &currentWork,
                           bool isEos);

    VenusEncCodecInfo mInfo;
    std::shared_ptr<VenusEncIntf> mIntf;

    int mFd = -1;
    bool mConfigured = false;
    bool mOutStreaming = false;
    bool mCapStreaming = false;
    bool mSentStop = false;
    bool mSentCsd = false;
    bool mSignalledError = false;

    uint32_t mWidth = 0;
    uint32_t mHeight = 0;
    uint32_t mAlignedW = 0;
    uint32_t mAlignedH = 0;
    uint32_t mYStride = 0;
    uint32_t mYScLines = 0;
    uint32_t mOutSizeImage = 0;
    uint32_t mCapSizeImage = 0;

    std::vector<MmapBuf> mOutBufs;
    std::vector<MmapBuf> mCapBufs;
    std::deque<PendingFrame> mPending;

    uint64_t mInFrameCount = 0;
    uint64_t mOutFrameCount = 0;
    uint32_t mLastBitrate = 0;
};

} // namespace android
