#define LOG_TAG "C2VenusDec"

#include "C2VenusDec.h"

#include <C2Debug.h>
#include <C2PlatformSupport.h>
#include <errno.h>
#include <fcntl.h>
#include <hardware/gralloc.h>
#include <linux/videodev2.h>
#include <log/log.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

#ifndef V4L2_BUF_FLAG_LAST
#define V4L2_BUF_FLAG_LAST 0x00100000
#endif

namespace android {

static constexpr uint32_t kMaxInputSize = 2 * 1024 * 1024;
static constexpr uint32_t kMinW = 32, kMinH = 32;
static constexpr uint32_t kMaxW = 3840, kMaxH = 2160;
static constexpr int kNumOutBufs = 16;
static constexpr uint32_t kDefaultCapBufs = 12;
static constexpr uint32_t kMaxCapBufs = 24;

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

const std::vector<VenusCodecInfo> &GetVenusCodecInfos() {
    static const std::vector<VenusCodecInfo> kInfos = {
        {
            "c2.v4l2.avc.decoder",
            "video/avc",
            V4L2_PIX_FMT_H264,
            PROFILE_AVC_HIGH,
            LEVEL_AVC_5_1,
            {
                PROFILE_AVC_BASELINE,
                PROFILE_AVC_CONSTRAINED_BASELINE,
                PROFILE_AVC_MAIN,
                PROFILE_AVC_HIGH,
                PROFILE_AVC_CONSTRAINED_HIGH,
            },
        },
        {
            "c2.v4l2.hevc.decoder",
            "video/hevc",
            V4L2_PIX_FMT_HEVC,
            PROFILE_HEVC_MAIN,
            LEVEL_HEVC_MAIN_5_1,
            {
                PROFILE_HEVC_MAIN,
                PROFILE_HEVC_MAIN_STILL,
            },
        },
        {
            "c2.v4l2.vp8.decoder",
            "video/x-vnd.on2.vp8",
            V4L2_PIX_FMT_VP8,
            PROFILE_VP8_0,
            LEVEL_UNUSED,
            { PROFILE_VP8_0 },
        },
        {
            "c2.v4l2.vp9.decoder",
            "video/x-vnd.on2.vp9",
            V4L2_PIX_FMT_VP9,
            PROFILE_VP9_0,
            LEVEL_VP9_5,
            { PROFILE_VP9_0 },
        },
    };
    return kInfos;
}

const VenusCodecInfo *FindVenusCodecInfo(const std::string &name) {
    for (const auto &info : GetVenusCodecInfos()) {
        if (name == info.name) return &info;
    }
    return nullptr;
}

VenusDecIntf::VenusDecIntf(const std::shared_ptr<C2ReflectorHelper> &helper,
                           const VenusCodecInfo &info)
    : C2InterfaceHelper(helper) {
    setDerivedInstance(this);

    addParameter(
        DefineParam(mName, C2_PARAMKEY_COMPONENT_NAME)
            .withConstValue(AllocSharedString<C2ComponentNameSetting>(info.name))
            .build());

    addParameter(
        DefineParam(mDomain, C2_PARAMKEY_COMPONENT_DOMAIN)
            .withConstValue(new C2ComponentDomainSetting(C2Component::DOMAIN_VIDEO))
            .build());

    addParameter(
        DefineParam(mKind, C2_PARAMKEY_COMPONENT_KIND)
            .withConstValue(new C2ComponentKindSetting(C2Component::KIND_DECODER))
            .build());

    addParameter(
        DefineParam(mInputMediaType, C2_PARAMKEY_INPUT_MEDIA_TYPE)
            .withConstValue(AllocSharedString<C2PortMediaTypeSetting::input>(info.mediaType))
            .build());

    addParameter(
        DefineParam(mOutputMediaType, C2_PARAMKEY_OUTPUT_MEDIA_TYPE)
            .withConstValue(AllocSharedString<C2PortMediaTypeSetting::output>("video/raw"))
            .build());

    addParameter(
        DefineParam(mInputFormat, C2_PARAMKEY_INPUT_STREAM_BUFFER_TYPE)
            .withConstValue(new C2StreamBufferTypeSetting::input(0u, C2BufferData::LINEAR))
            .build());

    addParameter(
        DefineParam(mOutputFormat, C2_PARAMKEY_OUTPUT_STREAM_BUFFER_TYPE)
            .withConstValue(new C2StreamBufferTypeSetting::output(0u, C2BufferData::GRAPHIC))
            .build());

    addParameter(
        DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
            .withDefault(new C2StreamProfileLevelInfo::input(0u, info.defaultProfile, info.defaultLevel))
            .withFields({
                C2F(mProfileLevel, profile).oneOf(info.profiles),
                C2F(mProfileLevel, level).inRange(LEVEL_AVC_1, LEVEL_HEVC_MAIN_5_2),
            })
            .withSetter(+[](bool, C2P<C2StreamProfileLevelInfo::input> &me) -> C2R {
                if (!me.F(me.v.profile).supportsAtAll(me.v.profile)) {
                    me.set().profile = me.v.profile;
                }
                return C2R::Ok();
            })
            .build());

    addParameter(
        DefineParam(mSize, C2_PARAMKEY_PICTURE_SIZE)
            .withDefault(new C2StreamPictureSizeInfo::output(0u, 320, 240))
            .withFields({
                C2F(mSize, width).inRange(kMinW, kMaxW, 2),
                C2F(mSize, height).inRange(kMinH, kMaxH, 2),
            })
            .withSetter(+[](bool, const C2P<C2StreamPictureSizeInfo::output> &old,
                            C2P<C2StreamPictureSizeInfo::output> &me) -> C2R {
                C2R res = C2R::Ok();
                if (!me.F(me.v.width).supportsAtAll(me.v.width)) {
                    res = res.plus(C2SettingResultBuilder::BadValue(me.F(me.v.width)));
                    me.set().width = old.v.width;
                }
                if (!me.F(me.v.height).supportsAtAll(me.v.height)) {
                    res = res.plus(C2SettingResultBuilder::BadValue(me.F(me.v.height)));
                    me.set().height = old.v.height;
                }
                return res;
            })
            .build());

    addParameter(
        DefineParam(mMaxSize, C2_PARAMKEY_MAX_PICTURE_SIZE)
            .withDefault(new C2StreamMaxPictureSizeTuning::output(0u, 1920, 1080))
            .withFields({
                C2F(mMaxSize, width).inRange(kMinW, kMaxW, 2),
                C2F(mMaxSize, height).inRange(kMinH, kMaxH, 2),
            })
            .withSetter(+[](bool, const C2P<C2StreamMaxPictureSizeTuning::output> &old,
                            C2P<C2StreamMaxPictureSizeTuning::output> &me) -> C2R {
                C2R res = C2R::Ok();
                if (!me.F(me.v.width).supportsAtAll(me.v.width)) {
                    me.set().width = old.v.width;
                }
                if (!me.F(me.v.height).supportsAtAll(me.v.height)) {
                    me.set().height = old.v.height;
                }
                return res;
            })
            .build());

    addParameter(
        DefineParam(mMaxInputSize, C2_PARAMKEY_INPUT_MAX_BUFFER_SIZE)
            .withDefault(new C2StreamMaxBufferSizeInfo::input(0u, kMaxInputSize))
            .withFields({
                C2F(mMaxInputSize, value).any(),
            })
            .withSetter(Setter<decltype(*mMaxInputSize)>::StrictValueWithNoDeps)
            .build());

    addParameter(
        DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
            .withDefault(new C2StreamPixelFormatInfo::output(0u, HAL_PIXEL_FORMAT_YCbCr_420_888))
            .withFields({
                C2F(mPixelFormat, value).oneOf({
                    HAL_PIXEL_FORMAT_YCbCr_420_888,
                }),
            })
            .withSetter(Setter<decltype(*mPixelFormat)>::StrictValueWithNoDeps)
            .build());

    C2BlockPool::local_id_t poolIds[] = { C2BlockPool::BASIC_GRAPHIC };
    addParameter(
        DefineParam(mOutputPoolIds, C2_PARAMKEY_OUTPUT_BLOCK_POOLS)
            .withDefault(C2PortBlockPoolsTuning::output::AllocShared(poolIds))
            .withFields({ C2F(mOutputPoolIds, m.values[0]).any(),
                          C2F(mOutputPoolIds, m.values).inRange(0, 1) })
            .withSetter(Setter<C2PortBlockPoolsTuning::output>::NonStrictValuesWithNoDeps)
            .build());

    addParameter(
        DefineParam(mDefaultColorAspects, C2_PARAMKEY_DEFAULT_COLOR_ASPECTS)
            .withDefault(new C2StreamColorAspectsInfo::input(
                0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                C2Color::TRANSFER_170M, C2Color::MATRIX_BT709))
            .withFields({
                C2F(mDefaultColorAspects, range).inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                C2F(mDefaultColorAspects, primaries).inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                C2F(mDefaultColorAspects, transfer).inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                C2F(mDefaultColorAspects, matrix).inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
            })
            .withSetter(+[](bool, C2P<C2StreamColorAspectsInfo::input> &) -> C2R { return C2R::Ok(); })
            .build());

    addParameter(
        DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
            .withDefault(new C2StreamColorAspectsInfo::output(
                0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_UNSPECIFIED,
                C2Color::TRANSFER_UNSPECIFIED, C2Color::MATRIX_UNSPECIFIED))
            .withFields({
                C2F(mCodedColorAspects, range).inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                C2F(mCodedColorAspects, primaries).inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                C2F(mCodedColorAspects, transfer).inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                C2F(mCodedColorAspects, matrix).inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
            })
            .withSetter(+[](bool, C2P<C2StreamColorAspectsInfo::output> &) -> C2R { return C2R::Ok(); })
            .build());

    addParameter(
        DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
            .withDefault(new C2StreamColorAspectsInfo::output(
                0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                C2Color::TRANSFER_170M, C2Color::MATRIX_BT709))
            .withFields({
                C2F(mColorAspects, range).inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                C2F(mColorAspects, primaries).inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                C2F(mColorAspects, transfer).inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                C2F(mColorAspects, matrix).inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
            })
            .withSetter(+[](bool, C2P<C2StreamColorAspectsInfo::output> &) -> C2R { return C2R::Ok(); })
            .build());

    addParameter(
        DefineParam(mReorderDepth, C2_PARAMKEY_OUTPUT_REORDER_DEPTH)
            .withDefault(new C2PortReorderBufferDepthTuning::output(0u))
            .withFields({ C2F(mReorderDepth, value).inRange(0, 16) })
            .withSetter(Setter<decltype(*mReorderDepth)>::StrictValueWithNoDeps)
            .build());

    addParameter(
        DefineParam(mActualInputDelay, C2_PARAMKEY_INPUT_DELAY)
            .withConstValue(new C2PortActualDelayTuning::input(0u))
            .build());

    addParameter(
        DefineParam(mActualOutputDelay, C2_PARAMKEY_OUTPUT_DELAY)
            .withConstValue(new C2PortActualDelayTuning::output(16u))
            .build());

    addParameter(
        DefineParam(mActualPipelineDelay, C2_PARAMKEY_PIPELINE_DELAY)
            .withConstValue(new C2ActualPipelineDelayTuning(0u))
            .build());
}

c2_status_t VenusDecIntf::setSize(uint32_t w, uint32_t h) {
    C2StreamPictureSizeInfo::output s(0u, w, h);
    std::vector<std::unique_ptr<C2SettingResult>> failures;
    return config({&s}, C2_MAY_BLOCK, &failures);
}

C2VenusDec::C2VenusDec(const VenusCodecInfo &info,
                       c2_node_id_t id,
                       const std::shared_ptr<VenusDecIntf> &intf)
    : SimpleC2Component(std::make_shared<SimpleC2Interface<VenusDecIntf>>(info.name, id, intf)),
      mInfo(info),
      mIntf(intf) {}

C2VenusDec::~C2VenusDec() {
    onRelease();
}

static bool decSupportsFmt(int fd, uint32_t bufType, uint32_t pixfmt) {
    struct v4l2_fmtdesc desc = {};
    desc.type = bufType;
    for (uint32_t i = 0; i < 32; ++i) {
        desc.index = i;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &desc) < 0) break;
        if (desc.pixelformat == pixfmt) return true;
    }
    return false;
}

bool C2VenusDec::openDevice() {
    if (mFd >= 0) return true;

    for (int i = 0; i < 32; ++i) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/video%d", i);
        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        struct v4l2_capability cap = {};
        bool match = false;
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                                ? cap.device_caps
                                : cap.capabilities;
            bool isM2M = (caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0;
            bool isVenus = strstr(reinterpret_cast<const char *>(cap.driver), "venus") != nullptr;
            if (isM2M && isVenus &&
                decSupportsFmt(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, mInfo.v4l2PixFmt) &&
                decSupportsFmt(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, V4L2_PIX_FMT_NV12)) {
                match = true;
            }
        }
        if (match) {
            mFd = fd;
            ALOGI("Opened Venus decoder %s for %s (driver=%s card=%s)",
                  path, mInfo.name,
                  reinterpret_cast<const char *>(cap.driver),
                  reinterpret_cast<const char *>(cap.card));
            break;
        }
        close(fd);
    }
    if (mFd < 0) {
        ALOGE("No Venus V4L2 decoder node found for %s (pixfmt=0x%x)", mInfo.name, mInfo.v4l2PixFmt);
        return false;
    }

    struct v4l2_event_subscription sub = {};
    sub.type = V4L2_EVENT_SOURCE_CHANGE;
    if (xioctl(mFd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) {
        ALOGE("SUBSCRIBE SOURCE_CHANGE failed: %s", strerror(errno));
    }
    sub.type = V4L2_EVENT_EOS;
    xioctl(mFd, VIDIOC_SUBSCRIBE_EVENT, &sub);

    auto sz = mIntf->size();
    mWidth = std::max<uint32_t>(sz->width, kMinW);
    mHeight = std::max<uint32_t>(sz->height, kMinH);
    mCropW = mWidth;
    mCropH = mHeight;

    struct v4l2_format fmt = {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    fmt.fmt.pix_mp.width = mWidth;
    fmt.fmt.pix_mp.height = mHeight;
    fmt.fmt.pix_mp.pixelformat = mInfo.v4l2PixFmt;
    fmt.fmt.pix_mp.num_planes = 1;
    fmt.fmt.pix_mp.plane_fmt[0].sizeimage = kMaxInputSize;
    if (xioctl(mFd, VIDIOC_S_FMT, &fmt) < 0) {
        ALOGE("S_FMT OUTPUT (0x%x) failed: %s", mInfo.v4l2PixFmt, strerror(errno));
        closeDevice();
        return false;
    }

    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fmt.fmt.pix_mp.width = mWidth;
    fmt.fmt.pix_mp.height = mHeight;
    fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix_mp.num_planes = 1;
    if (xioctl(mFd, VIDIOC_S_FMT, &fmt) < 0) {
        ALOGE("S_FMT CAPTURE NV12 failed: %s", strerror(errno));
        closeDevice();
        return false;
    }
    mStride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    mSliceHeight = fmt.fmt.pix_mp.height;

    struct v4l2_requestbuffers req = {};
    req.count = kNumOutBufs;
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mFd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        ALOGE("REQBUFS OUT failed: %s", strerror(errno));
        closeDevice();
        return false;
    }
    mOutBufs.resize(req.count);
    for (uint32_t i = 0; i < req.count; i++) {
        struct v4l2_plane pl = {};
        struct v4l2_buffer b = {};
        b.type = req.type;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &pl;
        if (xioctl(mFd, VIDIOC_QUERYBUF, &b) < 0) {
            ALOGE("QUERYBUF OUT[%u] failed: %s", i, strerror(errno));
            closeDevice();
            return false;
        }
        mOutBufs[i].len = pl.length;
        mOutBufs[i].ptr = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, pl.m.mem_offset);
        if (mOutBufs[i].ptr == MAP_FAILED) {
            mOutBufs[i].ptr = nullptr;
            ALOGE("mmap OUT[%u] failed: %s", i, strerror(errno));
            closeDevice();
            return false;
        }
    }

    enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(mFd, VIDIOC_STREAMON, &outType) < 0) {
        ALOGE("STREAMON OUT failed: %s", strerror(errno));
        closeDevice();
        return false;
    }
    mOutStreaming = true;
    mSentStop = false;
    mNeedCsdPrepend = true;
    mInFrameCount = 0;
    mOutFrameCount = 0;
    ALOGI("Opened Venus decoder %s (%ux%u, outBufs=%zu)", mInfo.name, mWidth, mHeight, mOutBufs.size());
    return true;
}

void C2VenusDec::unmapCapture() {
    if (mCapStreaming && mFd >= 0) {
        enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(mFd, VIDIOC_STREAMOFF, &capType);
        mCapStreaming = false;
    }
    for (auto &mb : mCapBufs) {
        if (mb.ptr) munmap(mb.ptr, mb.len);
    }
    mCapBufs.clear();
    if (mFd >= 0) {
        struct v4l2_requestbuffers req = {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        req.memory = V4L2_MEMORY_MMAP;
        xioctl(mFd, VIDIOC_REQBUFS, &req);
    }
}

void C2VenusDec::closeDevice() {
    unmapCapture();
    if (mOutStreaming && mFd >= 0) {
        enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(mFd, VIDIOC_STREAMOFF, &outType);
        mOutStreaming = false;
    }
    for (auto &mb : mOutBufs) {
        if (mb.ptr) munmap(mb.ptr, mb.len);
    }
    mOutBufs.clear();
    if (mFd >= 0) {
        close(mFd);
        mFd = -1;
    }
    mPendingFrames.clear();
    mSentStop = false;
}

bool C2VenusDec::setupCapture() {
    unmapCapture();

    struct v4l2_format cf = {};
    cf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(mFd, VIDIOC_G_FMT, &cf) < 0) {
        ALOGE("G_FMT CAP failed: %s", strerror(errno));
        return false;
    }
    mWidth = cf.fmt.pix_mp.width;
    mHeight = cf.fmt.pix_mp.height;
    mStride = cf.fmt.pix_mp.plane_fmt[0].bytesperline;
    if (mStride == 0) mStride = mWidth;
    mSliceHeight = mHeight;

    // Query crop rectangle (default to coded size)
    mCropLeft = 0;
    mCropTop = 0;
    mCropW = mWidth;
    mCropH = mHeight;
    struct v4l2_selection sel = {};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sel.target = V4L2_SEL_TGT_COMPOSE;
    if (xioctl(mFd, VIDIOC_G_SELECTION, &sel) == 0 && sel.r.width > 0 && sel.r.height > 0) {
        mCropLeft = sel.r.left;
        mCropTop = sel.r.top;
        mCropW = sel.r.width;
        mCropH = sel.r.height;
    }

    mIntf->setSize(mCropW, mCropH);
    mPendingSizeUpdate = true;

    uint32_t minCap = 0;
    struct v4l2_control ctrl = {};
    ctrl.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
    if (xioctl(mFd, VIDIOC_G_CTRL, &ctrl) == 0 && ctrl.value > 0) {
        minCap = static_cast<uint32_t>(ctrl.value);
    }
    struct v4l2_requestbuffers req = {};
    req.count = std::min<uint32_t>(kMaxCapBufs, std::max<uint32_t>(kDefaultCapBufs, minCap + 4));
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mFd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        ALOGE("REQBUFS CAP failed: %s", strerror(errno));
        return false;
    }
    mCapBufs.resize(req.count);
    for (uint32_t i = 0; i < req.count; i++) {
        struct v4l2_plane pl = {};
        struct v4l2_buffer b = {};
        b.type = req.type;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &pl;
        if (xioctl(mFd, VIDIOC_QUERYBUF, &b) < 0) {
            ALOGE("QUERYBUF CAP[%u] failed: %s", i, strerror(errno));
            return false;
        }
        mCapBufs[i].len = pl.length;
        mCapBufs[i].ptr = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, pl.m.mem_offset);
        if (mCapBufs[i].ptr == MAP_FAILED) {
            mCapBufs[i].ptr = nullptr;
            ALOGE("mmap CAP[%u] failed: %s", i, strerror(errno));
            return false;
        }
        if (xioctl(mFd, VIDIOC_QBUF, &b) < 0) {
            ALOGE("QBUF CAP[%u] failed: %s", i, strerror(errno));
            return false;
        }
        mCapBufs[i].queued = true;
    }

    enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(mFd, VIDIOC_STREAMON, &capType) < 0) {
        ALOGE("STREAMON CAP failed: %s", strerror(errno));
        return false;
    }
    mCapStreaming = true;
    ALOGI("Venus CAPTURE ready: coded=%ux%u crop=%ux%u@(%u,%u) stride=%u bufs=%zu",
          mWidth, mHeight, mCropW, mCropH, mCropLeft, mCropTop, mStride, mCapBufs.size());
    return true;
}

bool C2VenusDec::handleSourceChange() {
    return setupCapture();
}

void C2VenusDec::reclaimOutputBufs() {
    if (!mOutStreaming || mFd < 0) return;
    for (;;) {
        struct v4l2_plane pl = {};
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.length = 1;
        b.m.planes = &pl;
        if (xioctl(mFd, VIDIOC_DQBUF, &b) < 0) break;
        if (b.index < mOutBufs.size()) mOutBufs[b.index].queued = false;
    }
}

int C2VenusDec::findFreeOutputBuf() {
    reclaimOutputBufs();
    for (size_t i = 0; i < mOutBufs.size(); i++) {
        if (!mOutBufs[i].queued) return static_cast<int>(i);
    }
    // Wait briefly for Venus to consume an input buffer
    for (int retry = 0; retry < 40; retry++) {
        struct pollfd pfd = { .fd = mFd, .events = POLLOUT };
        if (poll(&pfd, 1, 20) > 0) {
            reclaimOutputBufs();
            for (size_t i = 0; i < mOutBufs.size(); i++) {
                if (!mOutBufs[i].queued) return static_cast<int>(i);
            }
        }
    }
    return -1;
}

static void copyNv12ToGraphicView(const uint8_t *srcNv12,
                                  uint32_t srcStride,
                                  uint32_t srcSliceH,
                                  uint32_t cropLeft,
                                  uint32_t cropTop,
                                  uint32_t cropW,
                                  uint32_t cropH,
                                  C2GraphicView &dst) {
    const C2PlanarLayout &layout = dst.layout();
    uint8_t *dstY = dst.data()[C2PlanarLayout::PLANE_Y];
    uint8_t *dstU = dst.data()[C2PlanarLayout::PLANE_U];
    uint8_t *dstV = dst.data()[C2PlanarLayout::PLANE_V];
    const auto &py = layout.planes[C2PlanarLayout::PLANE_Y];
    const auto &pu = layout.planes[C2PlanarLayout::PLANE_U];
    const auto &pv = layout.planes[C2PlanarLayout::PLANE_V];

    const uint8_t *srcY = srcNv12 + cropTop * srcStride + cropLeft;
    const uint8_t *srcUV = srcNv12 + srcSliceH * srcStride + (cropTop / 2) * srcStride + (cropLeft & ~1u);

    for (uint32_t y = 0; y < cropH; y++) {
        memcpy(dstY + y * py.rowInc, srcY + y * srcStride, cropW);
    }

    uint32_t cw = (cropW + 1) / 2;
    uint32_t ch = (cropH + 1) / 2;
    if (pu.colInc == 2 && pv.colInc == 2 && (dstV == dstU + 1)) {
        // Fast path: destination is NV12 interleaved
        for (uint32_t y = 0; y < ch; y++) {
            memcpy(dstU + y * pu.rowInc, srcUV + y * srcStride, cw * 2);
        }
    } else if (pu.colInc == 2 && pv.colInc == 2 && (dstU == dstV + 1)) {
        // NV21 interleaved (swap U and V)
        for (uint32_t y = 0; y < ch; y++) {
            const uint8_t *srow = srcUV + y * srcStride;
            uint8_t *du = dstU + y * pu.rowInc;
            uint8_t *dv = dstV + y * pv.rowInc;
            for (uint32_t x = 0; x < cw; x++) {
                du[x * 2] = srow[x * 2];
                dv[x * 2] = srow[x * 2 + 1];
            }
        }
    } else {
        // Generic planar / semi-planar copy
        for (uint32_t y = 0; y < ch; y++) {
            const uint8_t *srow = srcUV + y * srcStride;
            uint8_t *du = dstU + y * pu.rowInc;
            uint8_t *dv = dstV + y * pv.rowInc;
            for (uint32_t x = 0; x < cw; x++) {
                du[x * pu.colInc] = srow[x * 2];
                dv[x * pv.colInc] = srow[x * 2 + 1];
            }
        }
    }
}

bool C2VenusDec::emitDecodedFrame(uint32_t bufIdx, uint32_t bytesused, uint64_t tsUs,
                                  uint32_t v4l2Flags,
                                  const std::shared_ptr<C2BlockPool> &pool,
                                  const std::unique_ptr<C2Work> &currentWork,
                                  bool isEos) {
    if (bytesused == 0 || !pool) return false;

    std::shared_ptr<C2GraphicBlock> block;
    C2MemoryUsage usage = { C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE };
    c2_status_t err = pool->fetchGraphicBlock(mCropW, mCropH, HAL_PIXEL_FORMAT_YCbCr_420_888, usage, &block);
    if (err != C2_OK || !block) {
        ALOGE("fetchGraphicBlock(%ux%u) failed: %d", mCropW, mCropH, err);
        return false;
    }

    C2GraphicView wView = block->map().get();
    if (wView.error() != C2_OK) {
        ALOGE("block->map() failed: %d", wView.error());
        return false;
    }

    const uint8_t *src = static_cast<const uint8_t *>(mCapBufs[bufIdx].ptr);
    copyNv12ToGraphicView(src, mStride, mSliceHeight, mCropLeft, mCropTop, mCropW, mCropH, wView);

    mOutFrameCount++;
    if (mOutFrameCount <= 3 || (mOutFrameCount % 300) == 0) {
        ALOGI("Emitted frame #%llu (%ux%u, ts=%llu, pending=%zu)",
              static_cast<unsigned long long>(mOutFrameCount),
              mCropW, mCropH,
              static_cast<unsigned long long>(tsUs),
              mPendingFrames.size());
    }

    std::shared_ptr<C2Buffer> outBuf = createGraphicBuffer(block, C2Rect(mCropW, mCropH));
    bool sendSizeUpdate = mPendingSizeUpdate;
    mPendingSizeUpdate = false;
    uint32_t outW = mCropW, outH = mCropH;

    // Match timestamp to pending frameIndex (or fallback to FIFO front / currentWork)
    uint64_t targetFrameIdx = currentWork ? currentWork->input.ordinal.frameIndex.peekull() : 0;
    uint64_t targetTs = tsUs;
    bool matchedPending = false;
    if (!mPendingFrames.empty()) {
        auto it = mPendingFrames.begin();
        for (; it != mPendingFrames.end(); ++it) {
            if (it->timestamp == tsUs) break;
        }
        if (it == mPendingFrames.end()) it = mPendingFrames.begin();
        targetFrameIdx = it->frameIndex;
        targetTs = it->timestamp;
        mPendingFrames.erase(it);
        matchedPending = true;
    }

    auto fillWork = [&](const std::unique_ptr<C2Work> &w) {
        w->workletsProcessed = 1;
        auto &out = w->worklets.front()->output;
        out.buffers.clear();
        out.buffers.push_back(outBuf);
        out.ordinal.timestamp = targetTs;
        out.ordinal.frameIndex = targetFrameIdx;
        out.flags = (isEos || (v4l2Flags & V4L2_BUF_FLAG_LAST))
                        ? C2FrameData::FLAG_END_OF_STREAM
                        : static_cast<C2FrameData::flags_t>(0);
        if (sendSizeUpdate) {
            out.configUpdate.push_back(C2Param::Copy(*std::make_shared<C2StreamPictureSizeInfo::output>(0u, outW, outH)));
        }
        w->result = C2_OK;
    };

    if (currentWork && currentWork->workletsProcessed == 0 &&
        (!matchedPending || targetFrameIdx == currentWork->input.ordinal.frameIndex.peekull())) {
        fillWork(currentWork);
    } else {
        finish(targetFrameIdx, fillWork);
    }
    return true;
}

void C2VenusDec::drainEventsAndOutput(const std::shared_ptr<C2BlockPool> &pool,
                                      const std::unique_ptr<C2Work> &currentWork,
                                      bool waitForEos,
                                      bool eosMode) {
    if (mFd < 0) return;

    bool gotEos = false;
    int emitted = 0;

    auto drainOnce = [&](int timeoutMs) -> int {
        struct pollfd pfd = { .fd = mFd, .events = POLLIN | POLLPRI };
        int pr = poll(&pfd, 1, timeoutMs);
        if (pr <= 0) return pr;

        if (pfd.revents & POLLPRI) {
            struct v4l2_event ev = {};
            while (xioctl(mFd, VIDIOC_DQEVENT, &ev) == 0) {
                if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
                    if (!handleSourceChange()) {
                        mSignalledError = true;
                        return -1;
                    }
                } else if (ev.type == V4L2_EVENT_EOS) {
                    gotEos = true;
                }
            }
        }

        if (mCapStreaming && (pfd.revents & POLLIN)) {
            for (;;) {
                struct v4l2_plane pl = {};
                struct v4l2_buffer b = {};
                b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                b.memory = V4L2_MEMORY_MMAP;
                b.length = 1;
                b.m.planes = &pl;
                if (xioctl(mFd, VIDIOC_DQBUF, &b) < 0) break;
                mCapBufs[b.index].queued = false;

                uint64_t tsUs = static_cast<uint64_t>(b.timestamp.tv_sec) * 1000000ULL +
                                static_cast<uint64_t>(b.timestamp.tv_usec);
                bool last = (b.flags & V4L2_BUF_FLAG_LAST) != 0;
                if (pl.bytesused > 0) {
                    if (emitDecodedFrame(b.index, pl.bytesused, tsUs, b.flags, pool,
                                         currentWork, last && eosMode)) {
                        emitted++;
                    }
                }
                pl.bytesused = 0;
                if (xioctl(mFd, VIDIOC_QBUF, &b) == 0) mCapBufs[b.index].queued = true;
                if (last) {
                    gotEos = true;
                    break;
                }
            }
        }
        return pr;
    };

    if (waitForEos) {
        for (int iter = 0; iter < 80 && !gotEos; iter++) {
            int pr = drainOnce(50);
            if (pr < 0) return;
            if (pr == 0 && iter > 10 && mPendingFrames.empty()) break;
        }
    } else if (!mCapStreaming) {
        bool startedCapNow = false;
        for (int iter = 0; iter < 8 && !gotEos; iter++) {
            int pr = drainOnce(5);
            if (pr < 0) return;
            if (mCapStreaming && !startedCapNow) {
                startedCapNow = true;
                // One extra short check to pick up any immediately decoded frames.
                if (drainOnce(5) < 0) return;
                break;
            }
        }
    } else {
        // Non-blocking drain of all ready events and CAPTURE frames first.
        if (drainOnce(0) < 0) return;
        if (emitted == 0 && !mPendingFrames.empty()) {
            if (mPendingFrames.size() >= 14) {
                // Mild backpressure when pipeline is nearly full.
                for (int iter = 0; iter < 4 && emitted == 0 && !gotEos; iter++) {
                    if (drainOnce(10) < 0) return;
                }
            } else {
                if (drainOnce(4) < 0) return;
            }
        }
    }

    // In EOS mode, make sure currentWork is always completed WITH FLAG_END_OF_STREAM
    // even if Venus sent a separate 0-byte LAST buffer after the final decoded frame.
    if (eosMode && currentWork) {
        if (currentWork->workletsProcessed == 0) {
            currentWork->workletsProcessed = 1;
            currentWork->worklets.front()->output.flags = C2FrameData::FLAG_END_OF_STREAM;
            currentWork->worklets.front()->output.ordinal = currentWork->input.ordinal;
            currentWork->result = C2_OK;
        } else {
            auto &outFlags = currentWork->worklets.front()->output.flags;
            outFlags = static_cast<C2FrameData::flags_t>(outFlags | C2FrameData::FLAG_END_OF_STREAM);
        }
        ALOGI("EOS completed: frameIdx=%llu gotEos=%d emitted=%d pending=%zu",
              static_cast<unsigned long long>(currentWork->input.ordinal.frameIndex.peekull()),
              gotEos ? 1 : 0, emitted, mPendingFrames.size());
    }
}

c2_status_t C2VenusDec::onInit() {
    if (!openDevice()) {
        mSignalledError = true;
        return C2_CORRUPTED;
    }
    mSignalledError = false;
    return C2_OK;
}

c2_status_t C2VenusDec::onStop() {
    closeDevice();
    mSavedCsd.clear();
    mNeedCsdPrepend = true;
    return C2_OK;
}

void C2VenusDec::onReset() {
    closeDevice();
    mSavedCsd.clear();
    mNeedCsdPrepend = true;
    mSignalledError = false;
}

void C2VenusDec::onRelease() {
    closeDevice();
    mSavedCsd.clear();
    mNeedCsdPrepend = true;
}

c2_status_t C2VenusDec::onFlush_sm() {
    if (mFd < 0) return C2_OK;
    // Follow qcom-venus vdec.c seek state order: STREAMOFF(OUTPUT) first, then CAPTURE.
    if (mOutStreaming) {
        enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(mFd, VIDIOC_STREAMOFF, &outType);
        mOutStreaming = false;
    }
    if (mCapStreaming) {
        enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(mFd, VIDIOC_STREAMOFF, &capType);
        mCapStreaming = false;
    }
    struct v4l2_event ev = {};
    while (xioctl(mFd, VIDIOC_DQEVENT, &ev) == 0) {}

    for (auto &mb : mOutBufs) mb.queued = false;
    for (auto &mb : mCapBufs) mb.queued = false;
    mPendingFrames.clear();
    mSentStop = false;
    mNeedCsdPrepend = true;
    mInFrameCount = 0;
    mOutFrameCount = 0;

    enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(mFd, VIDIOC_STREAMON, &outType) == 0) mOutStreaming = true;

    if (!mCapBufs.empty()) {
        for (size_t i = 0; i < mCapBufs.size(); i++) {
            struct v4l2_plane pl = {};
            struct v4l2_buffer b = {};
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = static_cast<uint32_t>(i);
            b.length = 1;
            b.m.planes = &pl;
            if (xioctl(mFd, VIDIOC_QBUF, &b) == 0) mCapBufs[i].queued = true;
        }
        enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (xioctl(mFd, VIDIOC_STREAMON, &capType) == 0) mCapStreaming = true;
    }
    ALOGI("onFlush_sm: flushed %s (capBufs=%zu, savedCsd=%zu)",
          mInfo.name, mCapBufs.size(), mSavedCsd.size());
    return C2_OK;
}

void C2VenusDec::process(const std::unique_ptr<C2Work> &work,
                         const std::shared_ptr<C2BlockPool> &pool) {
    work->result = C2_OK;
    work->workletsProcessed = 0;
    work->worklets.front()->output.flags = work->input.flags;

    if (mSignalledError) {
        work->result = C2_BAD_VALUE;
        work->workletsProcessed = 1;
        return;
    }
    if (mFd < 0 && !openDevice()) {
        mSignalledError = true;
        work->result = C2_CORRUPTED;
        work->workletsProcessed = 1;
        return;
    }

    bool isCsd = (work->input.flags & C2FrameData::FLAG_CODEC_CONFIG) != 0;
    bool isEos = (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;

    std::vector<uint8_t> inData;
    if (!work->input.buffers.empty()) {
        C2ReadView rView = mDummyReadView;
        rView = work->input.buffers[0]->data().linearBlocks().front().map().get();
        if (rView.error() == C2_OK && rView.capacity() > 0) {
            inData.assign(rView.data(), rView.data() + rView.capacity());
        }
    }

    if (isCsd) {
        if (!mNeedCsdPrepend) {
            mSavedCsd.clear();
        }
        if (!inData.empty()) {
            mSavedCsd.insert(mSavedCsd.end(), inData.begin(), inData.end());
        }
        mNeedCsdPrepend = true;
        work->workletsProcessed = 1;
        work->worklets.front()->output.flags = static_cast<C2FrameData::flags_t>(0);
        work->worklets.front()->output.ordinal = work->input.ordinal;
        work->worklets.front()->output.buffers.clear();
        return;
    }

    if (inData.empty() && !isEos) {
        work->workletsProcessed = 1;
        work->worklets.front()->output.flags = static_cast<C2FrameData::flags_t>(0);
        work->worklets.front()->output.ordinal = work->input.ordinal;
        work->worklets.front()->output.buffers.clear();
        return;
    }

    if (!inData.empty()) {
        if (mSentStop) {
            struct v4l2_decoder_cmd cmd = {};
            cmd.cmd = V4L2_DEC_CMD_START;
            xioctl(mFd, VIDIOC_DECODER_CMD, &cmd);
            mSentStop = false;
        }
        int outIdx = findFreeOutputBuf();
        if (outIdx < 0) {
            ALOGE("No free Venus OUTPUT buffer");
            work->result = C2_TIMED_OUT;
            work->workletsProcessed = 1;
            return;
        }
        size_t copyLen = 0;
        uint8_t *dst = static_cast<uint8_t *>(mOutBufs[outIdx].ptr);
        if (mNeedCsdPrepend && !mSavedCsd.empty() &&
            mSavedCsd.size() + inData.size() <= mOutBufs[outIdx].len) {
            memcpy(dst, mSavedCsd.data(), mSavedCsd.size());
            copyLen += mSavedCsd.size();
            mNeedCsdPrepend = false;
        }
        size_t rem = std::min(inData.size(), mOutBufs[outIdx].len - copyLen);
        memcpy(dst + copyLen, inData.data(), rem);
        copyLen += rem;

        uint64_t tsUs = work->input.ordinal.timestamp.peekull();
        struct v4l2_plane pl = {};
        pl.bytesused = static_cast<uint32_t>(copyLen);
        pl.length = static_cast<uint32_t>(mOutBufs[outIdx].len);
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = static_cast<uint32_t>(outIdx);
        b.length = 1;
        b.m.planes = &pl;
        b.timestamp.tv_sec = static_cast<long>(tsUs / 1000000ULL);
        b.timestamp.tv_usec = static_cast<long>(tsUs % 1000000ULL);

        if (xioctl(mFd, VIDIOC_QBUF, &b) < 0) {
            ALOGE("QBUF OUT[%d] len=%zu failed: %s", outIdx, copyLen, strerror(errno));
            work->result = C2_CORRUPTED;
            work->workletsProcessed = 1;
            return;
        }
        mOutBufs[outIdx].queued = true;
        mInFrameCount++;
        if (mInFrameCount <= 3 || (mInFrameCount % 300) == 0) {
            ALOGI("Queued input frame #%llu (len=%zu, csd=%zu, ts=%llu, pending=%zu)",
                  static_cast<unsigned long long>(mInFrameCount),
                  copyLen, mSavedCsd.size(),
                  static_cast<unsigned long long>(tsUs),
                  mPendingFrames.size() + 1);
        }
        mPendingFrames.push_back({
            work->input.ordinal.frameIndex.peekull(),
            tsUs,
            work->input.flags,
        });
    }

    if (isEos && !mSentStop) {
        // First ensure SOURCE_CHANGE is processed if capture isn't streaming yet
        if (!mCapStreaming) drainEventsAndOutput(pool, nullptr, false, false);
        struct v4l2_decoder_cmd cmd = {};
        cmd.cmd = V4L2_DEC_CMD_STOP;
        xioctl(mFd, VIDIOC_DECODER_CMD, &cmd);
        mSentStop = true;
        drainEventsAndOutput(pool, work, true, true);
    } else {
        drainEventsAndOutput(pool, work, false, false);
    }
}

c2_status_t C2VenusDec::drain(uint32_t /* drainMode */,
                              const std::shared_ptr<C2BlockPool> &pool) {
    if (mFd >= 0 && !mSentStop) {
        struct v4l2_decoder_cmd cmd = {};
        cmd.cmd = V4L2_DEC_CMD_STOP;
        xioctl(mFd, VIDIOC_DECODER_CMD, &cmd);
        mSentStop = true;
    }
    drainEventsAndOutput(pool, nullptr, true, false);
    return C2_OK;
}

} // namespace android
