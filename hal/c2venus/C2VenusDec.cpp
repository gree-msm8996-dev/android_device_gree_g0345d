#define LOG_TAG "C2VenusDec"

#include "C2VenusDec.h"

#include <C2AllocatorGralloc.h>
#include <C2Debug.h>
#include <C2PlatformSupport.h>
#include <arm_neon.h>
#include <errno.h>
#include <fcntl.h>
#include <hardware/gralloc.h>
#include <linux/dma-buf.h>
#include <linux/videodev2.h>
#include <log/log.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

#ifndef V4L2_BUF_FLAG_LAST
#define V4L2_BUF_FLAG_LAST 0x00100000
#endif

namespace android {

static constexpr uint32_t kMaxInputSize = 2 * 1024 * 1024;
static constexpr uint32_t kMinW = 32, kMinH = 32;
static constexpr uint32_t kMaxW = 3840, kMaxH = 2176;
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

static uint64_t nowMonotonicNs() {
    struct timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

static bool extractDmabufFd(const std::shared_ptr<C2GraphicBlock> &block,
                            int *outFd, size_t *outLen) {
    if (!block || !outFd || !outLen) return false;
    native_handle_t *nh = UnwrapNativeCodec2GrallocHandle(block->handle());
    if (!nh) return false;
    bool ok = false;
    if (nh->numFds >= 1 && nh->data[0] >= 0) {
        int fd = nh->data[0];
        off_t sz = lseek(fd, 0, SEEK_END);
        if (sz > 0) {
            *outFd = fd;
            *outLen = static_cast<size_t>(sz);
            ok = true;
        }
    }
    native_handle_delete(nh);
    return ok;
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
            {
                LEVEL_AVC_1, LEVEL_AVC_1B, LEVEL_AVC_1_1, LEVEL_AVC_1_2, LEVEL_AVC_1_3,
                LEVEL_AVC_2, LEVEL_AVC_2_1, LEVEL_AVC_2_2,
                LEVEL_AVC_3, LEVEL_AVC_3_1, LEVEL_AVC_3_2,
                LEVEL_AVC_4, LEVEL_AVC_4_1, LEVEL_AVC_4_2,
                LEVEL_AVC_5, LEVEL_AVC_5_1, LEVEL_AVC_5_2,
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
                PROFILE_HEVC_MAIN_10,
                PROFILE_HEVC_MAIN_STILL,
            },
            {
                LEVEL_HEVC_MAIN_1, LEVEL_HEVC_MAIN_2, LEVEL_HEVC_MAIN_2_1,
                LEVEL_HEVC_MAIN_3, LEVEL_HEVC_MAIN_3_1,
                LEVEL_HEVC_MAIN_4, LEVEL_HEVC_MAIN_4_1,
                LEVEL_HEVC_MAIN_5, LEVEL_HEVC_MAIN_5_1, LEVEL_HEVC_MAIN_5_2,
                LEVEL_HEVC_HIGH_4, LEVEL_HEVC_HIGH_4_1,
                LEVEL_HEVC_HIGH_5, LEVEL_HEVC_HIGH_5_1, LEVEL_HEVC_HIGH_5_2,
            },
        },
        {
            "c2.v4l2.vp8.decoder",
            "video/x-vnd.on2.vp8",
            V4L2_PIX_FMT_VP8,
            PROFILE_VP8_0,
            LEVEL_UNUSED,
            { PROFILE_VP8_0 },
            { LEVEL_UNUSED },
        },
        {
            "c2.v4l2.vp9.decoder",
            "video/x-vnd.on2.vp9",
            V4L2_PIX_FMT_VP9,
            PROFILE_VP9_0,
            LEVEL_VP9_5,
            { PROFILE_VP9_0 },
            {
                LEVEL_VP9_1, LEVEL_VP9_1_1,
                LEVEL_VP9_2, LEVEL_VP9_2_1,
                LEVEL_VP9_3, LEVEL_VP9_3_1,
                LEVEL_VP9_4, LEVEL_VP9_4_1,
                LEVEL_VP9_5, LEVEL_VP9_5_1, LEVEL_VP9_5_2,
            },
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
                C2F(mProfileLevel, level).oneOf(info.levels),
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
            .withDefault(new C2StreamMaxPictureSizeTuning::output(0u, 3840, 2160))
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
            .withConstValue(new C2PortActualDelayTuning::output(8u))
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

void C2VenusDec::wakeCapThread() {
    if (mWakeFd >= 0) {
        uint64_t one = 1;
        ssize_t n = write(mWakeFd, &one, sizeof(one));
        (void)n;
    }
    mCapCv.notify_all();
}

void C2VenusDec::startCapThread() {
    if (mCapThread.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mCapStopReq = false;
        mCapPauseReq = false;
        mCapPaused = false;
    }
    mCapThread = std::thread(&C2VenusDec::capThreadLoop, this);
}

void C2VenusDec::stopCapThread() {
    if (!mCapThread.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mCapStopReq = true;
        mCapPauseReq = false;
    }
    wakeCapThread();
    mCapThread.join();
    std::lock_guard<std::mutex> lk(mMutex);
    mCapStopReq = false;
    mCapPauseReq = false;
    mCapPaused = false;
}

void C2VenusDec::pauseCapThread() {
    if (!mCapThread.joinable()) return;
    std::unique_lock<std::mutex> lk(mMutex);
    mCapPauseReq = true;
    if (mWakeFd >= 0) {
        uint64_t one = 1;
        ssize_t n = write(mWakeFd, &one, sizeof(one));
        (void)n;
    }
    mCapCv.notify_all();
    mCapCv.wait(lk, [&]() { return mCapPaused || mCapStopReq; });
}

void C2VenusDec::resumeCapThread() {
    if (!mCapThread.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mCapPauseReq = false;
    }
    wakeCapThread();
}

bool C2VenusDec::hasEmptyCapSlotLocked() const {
    for (const auto &cb : mCapBufs) {
        if (!cb.queued) return true;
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

    mWakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (mWakeFd < 0) {
        ALOGE("eventfd failed: %s", strerror(errno));
        closeDevice();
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
    setDecoderFps(60);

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
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mOutStreaming = true;
        mSentStop = false;
        mNeedCsdPrepend = true;
        mInFrameCount = 0;
        mOutFrameCount = 0;
        mLastLogWallNs = nowMonotonicNs();
        mLastLogFrames = 0;
        mEosPending = false;
        mEosComplete = false;
    }
    startCapThread();
    ALOGI("Opened Venus decoder %s (%ux%u, outBufs=%zu)", mInfo.name, mWidth, mHeight, mOutBufs.size());
    return true;
}

void C2VenusDec::setDecoderFps(uint32_t fps) {
    if (mFd < 0 || fps == 0) return;
    struct v4l2_streamparm parm = {};
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    parm.parm.capture.timeperframe.numerator = 1;
    parm.parm.capture.timeperframe.denominator = fps;
    if (xioctl(mFd, VIDIOC_S_PARM, &parm) < 0) {
        ALOGW("VIDIOC_S_PARM(%ufps) failed: %s", fps, strerror(errno));
    }
}

bool C2VenusDec::queueCapDmabufSlot(uint32_t idx, std::shared_ptr<C2GraphicBlock> block) {
    if (!block) return false;
    int fd = -1;
    size_t len = 0;
    uint32_t needSize = 0;
    int devFd = -1;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (mFd < 0 || !mUseCapDmabuf || idx >= mCapBufs.size()) return false;
        devFd = mFd;
        needSize = mCapSizeImage;
    }
    if (!extractDmabufFd(block, &fd, &len) || len < needSize) {
        ALOGW("DMABUF slot[%u] extract failed or too small: fd=%d len=%zu need=%u",
              idx, fd, len, needSize);
        return false;
    }

    struct v4l2_plane pl = {};
    pl.m.fd = fd;
    pl.length = static_cast<uint32_t>(len);
    struct v4l2_buffer b = {};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_DMABUF;
    b.index = idx;
    b.length = 1;
    b.m.planes = &pl;
    if (xioctl(devFd, VIDIOC_QBUF, &b) < 0) {
        ALOGW("DMABUF QBUF CAP[%u] fd=%d len=%zu failed: %s (errno=%d)",
              idx, fd, len, strerror(errno), errno);
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (idx < mCapBufs.size()) {
            mCapBufs[idx].block = std::move(block);
            mCapBufs[idx].dmabufFd = fd;
            mCapBufs[idx].dmabufLen = len;
            mCapBufs[idx].queued = true;
        }
    }
    return true;
}

bool C2VenusDec::refillCaptureBlocksAsync(const std::shared_ptr<C2BlockPool> &pool) {
    if (!pool) return false;
    std::vector<uint32_t> emptySlots;
    uint32_t width = 0, height = 0;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (!mUseCapDmabuf || mFd < 0 || mCapStopReq || mCapPauseReq) return true;
        width = mWidth;
        height = mHeight;
        for (uint32_t i = 0; i < mCapBufs.size(); i++) {
            if (!mCapBufs[i].queued) emptySlots.push_back(i);
        }
    }
    if (emptySlots.empty()) return true;

    C2MemoryUsage usage = { C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE };
    bool allocOk = true;
    for (uint32_t idx : emptySlots) {
        {
            std::lock_guard<std::mutex> lk(mMutex);
            if (!mUseCapDmabuf || mCapStopReq || mCapPauseReq) break;
            if (idx >= mCapBufs.size() || mCapBufs[idx].queued) continue;
        }
        std::shared_ptr<C2GraphicBlock> block;
        c2_status_t err = pool->fetchGraphicBlock(
            width, height, HAL_PIXEL_FORMAT_YCbCr_420_888, usage, &block);
        if (err != C2_OK || !block) {
            allocOk = false;
            break;
        }
        if (!queueCapDmabufSlot(idx, std::move(block))) {
            allocOk = false;
            break;
        }
    }
    return allocOk;
}

void C2VenusDec::unmapCapture() {
    bool capStreaming = false;
    bool useDmabuf = false;
    int devFd = -1;
    std::vector<CapSlot> oldBufs;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        devFd = mFd;
        capStreaming = mCapStreaming;
        useDmabuf = mUseCapDmabuf;
        mCapStreaming = false;
        mUseCapDmabuf = false;
        mCapNeedsRestart = false;
        oldBufs.swap(mCapBufs);
    }
    if (capStreaming && devFd >= 0) {
        enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(devFd, VIDIOC_STREAMOFF, &capType);
    }
    for (auto &cb : oldBufs) {
        if (cb.ptr) munmap(cb.ptr, cb.len);
        cb.block.reset();
        cb.dmabufFd = -1;
        cb.dmabufLen = 0;
        cb.queued = false;
    }
    oldBufs.clear();
    if (devFd >= 0) {
        struct v4l2_requestbuffers req = {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        req.memory = useDmabuf ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP;
        xioctl(devFd, VIDIOC_REQBUFS, &req);
    }
}

void C2VenusDec::closeDevice() {
    stopCapThread();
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
    std::lock_guard<std::mutex> lk(mMutex);
    if (mFd >= 0) {
        close(mFd);
        mFd = -1;
    }
    if (mWakeFd >= 0) {
        close(mWakeFd);
        mWakeFd = -1;
    }
    mPool.reset();
    mPendingFrames.clear();
    mSentStop = false;
    mEosPending = false;
    mEosComplete = false;
}

bool C2VenusDec::setupCapture(const std::shared_ptr<C2BlockPool> &pool) {
    unmapCapture();

    int devFd = -1;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        devFd = mFd;
    }
    if (devFd < 0) return false;

    struct v4l2_format cf = {};
    cf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(devFd, VIDIOC_G_FMT, &cf) < 0) {
        ALOGE("G_FMT CAP failed: %s (errno=%d)", strerror(errno), errno);
        return false;
    }
    uint32_t gFmtPixfmt = cf.fmt.pix_mp.pixelformat;
    uint32_t gFmtSizeImage = cf.fmt.pix_mp.plane_fmt[0].sizeimage;

    // Query crop rectangle BEFORE S_FMT because qcom-venus vdec_s_fmt resets inst->crop to coded size!
    // Note: qcom-venus vdec_g_selection() requires non-MPLANE V4L2_BUF_TYPE_VIDEO_CAPTURE.
    uint32_t cropLeft = 0;
    uint32_t cropTop = 0;
    uint32_t cropW = cf.fmt.pix_mp.width;
    uint32_t cropH = cf.fmt.pix_mp.height;
    struct v4l2_selection sel = {};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    sel.target = V4L2_SEL_TGT_COMPOSE;
    if (xioctl(devFd, VIDIOC_G_SELECTION, &sel) == 0 && sel.r.width > 0 && sel.r.height > 0) {
        cropLeft = sel.r.left;
        cropTop = sel.r.top;
        cropW = std::min<uint32_t>(sel.r.width, cf.fmt.pix_mp.width);
        cropH = std::min<uint32_t>(sel.r.height, cf.fmt.pix_mp.height);
    }

    // ALWAYS call S_FMT CAPTURE NV12 before REQBUFS.
    // On 10-bit HEVC, vdec_event_change sets inst->fmt_cap = VENUS_FMT_P010 in the kernel,
    // while vdec_g_fmt silently falls back to NV12 only in the returned struct.
    // Calling S_FMT forces inst->fmt_cap = VENUS_FMT_NV12 and output2_buf_size = NV12 size.
    struct v4l2_format sf = {};
    sf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    sf.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    sf.fmt.pix_mp.width = cf.fmt.pix_mp.width;
    sf.fmt.pix_mp.height = cf.fmt.pix_mp.height;
    sf.fmt.pix_mp.num_planes = 1;
    if (xioctl(devFd, VIDIOC_S_FMT, &sf) < 0) {
        ALOGE("S_FMT CAP NV12 failed: %s (errno=%d, G_FMT was 0x%x/%u)",
              strerror(errno), errno, gFmtPixfmt, gFmtSizeImage);
        return false;
    }

    uint32_t width = sf.fmt.pix_mp.width;
    uint32_t height = sf.fmt.pix_mp.height;
    uint32_t stride = sf.fmt.pix_mp.plane_fmt[0].bytesperline;
    if (stride == 0) stride = width;
    uint32_t sliceHeight = height;
    uint32_t capSizeImage = sf.fmt.pix_mp.plane_fmt[0].sizeimage;
    if (capSizeImage == 0) {
        capSizeImage = stride * sliceHeight * 3 / 2;
    }
    ALOGI("S_FMT CAP NV12: coded=%ux%u crop=%ux%u@(%u,%u) stride=%u sizeimage=%u (G_FMT was 0x%x/%u)",
          width, height, cropW, cropH, cropLeft, cropTop, stride, capSizeImage,
          gFmtPixfmt, gFmtSizeImage);

    {
        std::lock_guard<std::mutex> lk(mMutex);
        mWidth = width;
        mHeight = height;
        mCropLeft = cropLeft;
        mCropTop = cropTop;
        mCropW = cropW;
        mCropH = cropH;
        mStride = stride;
        mSliceHeight = sliceHeight;
        mCapSizeImage = capSizeImage;
        mPendingSizeUpdate = true;
    }

    // Request 60fps OPP on Venus so 4K decode runs at full 520 MHz.
    setDecoderFps(60);

    mIntf->setSize(cropW, cropH);

    uint32_t minCap = 0;
    struct v4l2_control ctrl = {};
    ctrl.id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE;
    if (xioctl(devFd, VIDIOC_G_CTRL, &ctrl) == 0 && ctrl.value > 0) {
        minCap = static_cast<uint32_t>(ctrl.value);
    }

    // Only use V4L2_MEMORY_DMABUF zero-copy when Venus splits internal UBWC DPB from
    // linear OPB (>1920x1088 per qcom-venus vdec.c). At <=1080p, CAPTURE buffers are
    // live DPB references so replacing DMABUF fds unmaps referenced IOVAs.
    const bool allowCapDmabuf = (width > 1920 && height > 1088);
    if (pool && allowCapDmabuf) {
        C2MemoryUsage usage = { C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE };
        std::shared_ptr<C2GraphicBlock> probeBlock;
        c2_status_t perr = pool->fetchGraphicBlock(
            width, height, HAL_PIXEL_FORMAT_YCbCr_420_888, usage, &probeBlock);
        int pfd = -1;
        size_t plen = 0;
        bool layoutOk = false;
        int32_t yRow = 0, uvRow = 0;
        size_t uvOff = 0, needOff = static_cast<size_t>(stride) * sliceHeight;
        bool isNv12 = false;
        if (perr == C2_OK && probeBlock && extractDmabufFd(probeBlock, &pfd, &plen)) {
            C2GraphicView v = probeBlock->map().get();
            if (v.error() == C2_OK) {
                const C2PlanarLayout &layout = v.layout();
                const uint8_t *dstY = v.data()[C2PlanarLayout::PLANE_Y];
                const uint8_t *dstU = v.data()[C2PlanarLayout::PLANE_U];
                const uint8_t *dstV = v.data()[C2PlanarLayout::PLANE_V];
                const auto &py = layout.planes[C2PlanarLayout::PLANE_Y];
                const auto &pu = layout.planes[C2PlanarLayout::PLANE_U];
                const auto &pv = layout.planes[C2PlanarLayout::PLANE_V];
                yRow = py.rowInc;
                uvRow = pu.rowInc;
                uvOff = (dstU >= dstY) ? static_cast<size_t>(dstU - dstY) : 0;
                isNv12 = (pu.colInc == 2 && pv.colInc == 2 && dstV == dstU + 1);
                layoutOk = (plen >= capSizeImage) && isNv12 &&
                           (yRow == static_cast<int32_t>(stride)) &&
                           (uvRow == static_cast<int32_t>(stride)) &&
                           (uvOff == needOff);
            }
        }
        ALOGI("DMABUF probe: err=%d fd=%d len=%zu need=%u yRow=%d uvRow=%d uvOff=%zu needOff=%zu nv12=%d ok=%d",
              perr, pfd, plen, capSizeImage, yRow, uvRow, uvOff, needOff, isNv12 ? 1 : 0, layoutOk ? 1 : 0);
        // Never queue the mapped probeBlock: GraphicBufferMapper::importBuffer() may swap its fd.
        probeBlock.reset();

        if (layoutOk) {
            struct v4l2_requestbuffers req = {};
            req.count = std::min<uint32_t>(11u, std::max<uint32_t>(minCap + 2u, 8u));
            req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            req.memory = V4L2_MEMORY_DMABUF;
            if (xioctl(devFd, VIDIOC_REQBUFS, &req) == 0 && req.count > 0) {
                {
                    std::lock_guard<std::mutex> lk(mMutex);
                    mUseCapDmabuf = true;
                    mCapBufs.resize(req.count);
                }
                uint32_t queued = 0;
                for (uint32_t i = 0; i < req.count; i++) {
                    std::shared_ptr<C2GraphicBlock> blk;
                    c2_status_t ferr = pool->fetchGraphicBlock(
                        width, height, HAL_PIXEL_FORMAT_YCbCr_420_888, usage, &blk);
                    if (ferr != C2_OK || !blk) {
                        ALOGW("DMABUF pre-fetch stopped at slot %u/%u (err=%d)", i, req.count, ferr);
                        break;
                    }
                    if (!queueCapDmabufSlot(i, std::move(blk))) break;
                    queued++;
                }
                uint32_t needMin = std::max<uint32_t>(1u, minCap);
                enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                int streamRet = -1;
                if (queued >= needMin) {
                    streamRet = xioctl(devFd, VIDIOC_STREAMON, &capType);
                }
                if (queued >= needMin && streamRet == 0) {
                    {
                        std::lock_guard<std::mutex> lk(mMutex);
                        mCapStreaming = true;
                        mCapNeedsRestart = false;
                    }
                    ALOGI("Venus CAPTURE ZERO-COPY DMABUF ready: coded=%ux%u crop=%ux%u@(%u,%u) stride=%u bufs=%u queued=%u minCap=%u",
                          width, height, cropW, cropH, cropLeft, cropTop, stride, req.count, queued, minCap);
                    return true;
                }
                ALOGW("DMABUF STREAMON failed or insufficient queued (%u < %u, streamRet=%d, err=%s/%d), falling back to MMAP",
                      queued, needMin, streamRet, strerror(errno), errno);
                {
                    std::lock_guard<std::mutex> lk(mMutex);
                    for (auto &cb : mCapBufs) {
                        cb.block.reset();
                        cb.dmabufFd = -1;
                        cb.dmabufLen = 0;
                        cb.queued = false;
                    }
                    mCapBufs.clear();
                    mUseCapDmabuf = false;
                }
                struct v4l2_requestbuffers clr = {};
                clr.count = 0;
                clr.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                clr.memory = V4L2_MEMORY_DMABUF;
                xioctl(devFd, VIDIOC_REQBUFS, &clr);
            } else {
                ALOGW("DMABUF REQBUFS failed: %s (errno=%d), falling back to MMAP", strerror(errno), errno);
            }
        }
    }

    // Fallback: V4L2_MEMORY_MMAP + multi-threaded NEON copy
    struct v4l2_requestbuffers req = {};
    req.count = std::min<uint32_t>(kMaxCapBufs, std::max<uint32_t>(kDefaultCapBufs, minCap + 4));
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(devFd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        ALOGE("REQBUFS CAP MMAP failed: %s (errno=%d)", strerror(errno), errno);
        return false;
    }
    std::vector<CapSlot> mmapBufs(req.count);
    for (uint32_t i = 0; i < req.count; i++) {
        struct v4l2_plane pl = {};
        struct v4l2_buffer b = {};
        b.type = req.type;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &pl;
        if (xioctl(devFd, VIDIOC_QUERYBUF, &b) < 0) {
            ALOGE("QUERYBUF CAP[%u] failed: %s (errno=%d)", i, strerror(errno), errno);
            return false;
        }
        mmapBufs[i].len = pl.length;
        mmapBufs[i].ptr = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED, devFd, pl.m.mem_offset);
        if (mmapBufs[i].ptr == MAP_FAILED) {
            mmapBufs[i].ptr = nullptr;
            ALOGE("mmap CAP[%u] failed: %s (errno=%d)", i, strerror(errno), errno);
            for (auto &mb : mmapBufs) {
                if (mb.ptr) munmap(mb.ptr, mb.len);
            }
            return false;
        }
        if (xioctl(devFd, VIDIOC_QBUF, &b) < 0) {
            ALOGE("QBUF CAP[%u] failed: %s (errno=%d)", i, strerror(errno), errno);
            for (auto &mb : mmapBufs) {
                if (mb.ptr) munmap(mb.ptr, mb.len);
            }
            return false;
        }
        mmapBufs[i].queued = true;
    }

    enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(devFd, VIDIOC_STREAMON, &capType) < 0) {
        ALOGE("STREAMON CAP MMAP failed: %s (errno=%d)", strerror(errno), errno);
        for (auto &mb : mmapBufs) {
            if (mb.ptr) munmap(mb.ptr, mb.len);
        }
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mCapBufs.swap(mmapBufs);
        mCapStreaming = true;
        mUseCapDmabuf = false;
        mCapNeedsRestart = false;
    }
    ALOGI("Venus CAPTURE MMAP ready: coded=%ux%u crop=%ux%u@(%u,%u) stride=%u bufs=%u minCap=%u",
          width, height, cropW, cropH, cropLeft, cropTop, stride, req.count, minCap);
    return true;
}

bool C2VenusDec::handleSourceChange(const std::shared_ptr<C2BlockPool> &pool) {
    return setupCapture(pool);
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

static void copyYRows(const uint8_t *srcY, uint32_t srcStride,
                      uint8_t *dstY, int32_t dstStride,
                      uint32_t y0, uint32_t y1, uint32_t cropW) {
    for (uint32_t y = y0; y < y1; y++) {
        memcpy(dstY + static_cast<ptrdiff_t>(y) * dstStride,
               srcY + static_cast<size_t>(y) * srcStride,
               cropW);
    }
}

static void copyUvRows(const uint8_t *srcUV, uint32_t srcStride,
                       uint8_t *dstU, int32_t uRowInc, int32_t uColInc,
                       uint8_t *dstV, int32_t vRowInc, int32_t vColInc,
                       uint32_t y0, uint32_t y1, uint32_t cw) {
    if (uColInc == 2 && vColInc == 2 && (dstV == dstU + 1)) {
        for (uint32_t y = y0; y < y1; y++) {
            memcpy(dstU + static_cast<ptrdiff_t>(y) * uRowInc,
                   srcUV + static_cast<size_t>(y) * srcStride,
                   cw * 2);
        }
    } else if (uColInc == 1 && vColInc == 1) {
        // Fast ARM64 NEON NV12 -> I420 planar deinterleave (32 bytes/iter)
        for (uint32_t y = y0; y < y1; y++) {
            const uint8_t *srow = srcUV + static_cast<size_t>(y) * srcStride;
            uint8_t *du = dstU + static_cast<ptrdiff_t>(y) * uRowInc;
            uint8_t *dv = dstV + static_cast<ptrdiff_t>(y) * vRowInc;
            uint32_t x = 0;
            for (; x + 16 <= cw; x += 16) {
                uint8x16x2_t uv = vld2q_u8(srow + x * 2);
                vst1q_u8(du + x, uv.val[0]);
                vst1q_u8(dv + x, uv.val[1]);
            }
            for (; x < cw; x++) {
                du[x] = srow[x * 2];
                dv[x] = srow[x * 2 + 1];
            }
        }
    } else if (uColInc == 2 && vColInc == 2 && (dstU == dstV + 1)) {
        // Fast ARM64 NEON NV12 -> NV21 chroma swap
        for (uint32_t y = y0; y < y1; y++) {
            const uint8_t *srow = srcUV + static_cast<size_t>(y) * srcStride;
            uint8_t *dv = dstV + static_cast<ptrdiff_t>(y) * vRowInc;
            uint32_t x = 0;
            for (; x + 16 <= cw; x += 16) {
                uint8x16x2_t uv = vld2q_u8(srow + x * 2);
                uint8x16x2_t vu = { uv.val[1], uv.val[0] };
                vst2q_u8(dv + x * 2, vu);
            }
            for (; x < cw; x++) {
                dv[x * 2] = srow[x * 2 + 1];
                dv[x * 2 + 1] = srow[x * 2];
            }
        }
    } else {
        for (uint32_t y = y0; y < y1; y++) {
            const uint8_t *srow = srcUV + static_cast<size_t>(y) * srcStride;
            uint8_t *du = dstU + static_cast<ptrdiff_t>(y) * uRowInc;
            uint8_t *dv = dstV + static_cast<ptrdiff_t>(y) * vRowInc;
            for (uint32_t x = 0; x < cw; x++) {
                du[x * uColInc] = srow[x * 2];
                dv[x * vColInc] = srow[x * 2 + 1];
            }
        }
    }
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
    uint32_t cw = (cropW + 1) / 2;
    uint32_t ch = (cropH + 1) / 2;

    if (static_cast<uint64_t>(cropW) * cropH >= 1920ULL * 1080ULL) {
        uint32_t yMid = cropH / 2;
        uint32_t cMid = ch / 2;
        std::thread t1(copyYRows, srcY, srcStride, dstY, py.rowInc, 0, yMid, cropW);
        std::thread t2(copyYRows, srcY, srcStride, dstY, py.rowInc, yMid, cropH, cropW);
        std::thread t3(copyUvRows, srcUV, srcStride, dstU, pu.rowInc, pu.colInc,
                       dstV, pv.rowInc, pv.colInc, 0, cMid, cw);
        copyUvRows(srcUV, srcStride, dstU, pu.rowInc, pu.colInc,
                   dstV, pv.rowInc, pv.colInc, cMid, ch, cw);
        t1.join();
        t2.join();
        t3.join();
    } else {
        copyYRows(srcY, srcStride, dstY, py.rowInc, 0, cropH, cropW);
        copyUvRows(srcUV, srcStride, dstU, pu.rowInc, pu.colInc,
                   dstV, pv.rowInc, pv.colInc, 0, ch, cw);
    }
}

bool C2VenusDec::emitDecodedFrameAsync(uint32_t bufIdx, uint32_t bytesused, uint64_t tsUs,
                                       uint32_t v4l2Flags,
                                       const std::shared_ptr<C2BlockPool> &pool) {
    if (bytesused == 0 || !pool) return false;

    bool useDmabuf = false;
    uint32_t cropLeft = 0, cropTop = 0, cropW = 0, cropH = 0;
    uint32_t stride = 0, sliceH = 0;
    const uint8_t *mmapSrc = nullptr;
    std::shared_ptr<C2GraphicBlock> block;

    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (bufIdx >= mCapBufs.size()) return false;
        useDmabuf = mUseCapDmabuf;
        cropLeft = mCropLeft;
        cropTop = mCropTop;
        cropW = mCropW;
        cropH = mCropH;
        stride = mStride;
        sliceH = mSliceHeight;
        if (useDmabuf) {
            block = std::move(mCapBufs[bufIdx].block);
            mCapBufs[bufIdx].dmabufFd = -1;
            mCapBufs[bufIdx].dmabufLen = 0;
        } else {
            mmapSrc = static_cast<const uint8_t *>(mCapBufs[bufIdx].ptr);
        }
    }

    if (useDmabuf) {
        if (!block) {
            ALOGE("DMABUF slot[%u] missing C2GraphicBlock", bufIdx);
            return false;
        }
    } else {
        if (!mmapSrc) {
            ALOGE("MMAP slot[%u] missing ptr", bufIdx);
            return false;
        }
        C2MemoryUsage usage = { C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE };
        c2_status_t err = pool->fetchGraphicBlock(cropW, cropH, HAL_PIXEL_FORMAT_YCbCr_420_888, usage, &block);
        if (err != C2_OK || !block) {
            ALOGE("fetchGraphicBlock(%ux%u) failed: %d", cropW, cropH, err);
            return false;
        }
        C2GraphicView wView = block->map().get();
        if (wView.error() != C2_OK) {
            ALOGE("block->map() failed: %d", wView.error());
            return false;
        }
        copyNv12ToGraphicView(mmapSrc, stride, sliceH, cropLeft, cropTop, cropW, cropH, wView);
    }

    std::shared_ptr<C2Buffer> outBuf = createGraphicBuffer(block, C2Rect(cropW, cropH));

    PendingMeta meta = {};
    bool matchedPending = false;
    bool sendSizeUpdate = false;
    bool markEos = (v4l2Flags & V4L2_BUF_FLAG_LAST) != 0;
    uint64_t frameNum = 0;
    size_t pendingAfter = 0;
    double fps = 0.0;
    bool shouldLog = false;

    {
        std::unique_lock<std::mutex> lk(mMutex);
        sendSizeUpdate = mPendingSizeUpdate;
        mPendingSizeUpdate = false;

        if (!mPendingFrames.empty()) {
            auto it = mPendingFrames.begin();
            for (; it != mPendingFrames.end(); ++it) {
                if (it->timestamp == tsUs) break;
            }
            if (it == mPendingFrames.end()) it = mPendingFrames.begin();
            meta = *it;
            mPendingFrames.erase(it);
            matchedPending = true;
        } else {
            meta.timestamp = tsUs;
            meta.readyForAsyncFinish = true;
        }

        if (mEosPending && matchedPending && meta.frameIndex == mEosFrameIndex) {
            markEos = true;
            mEosPending = false;
            mEosComplete = true;
        }

        mOutFrameCount++;
        frameNum = mOutFrameCount;
        pendingAfter = mPendingFrames.size();
        if (frameNum <= 3 || (frameNum % 300) == 0) {
            uint64_t nowNs = nowMonotonicNs();
            if (mLastLogWallNs > 0 && nowNs > mLastLogWallNs && frameNum > mLastLogFrames) {
                fps = static_cast<double>(frameNum - mLastLogFrames) * 1e9 /
                      static_cast<double>(nowNs - mLastLogWallNs);
            }
            mLastLogWallNs = nowNs;
            mLastLogFrames = frameNum;
            shouldLog = true;
        }

        // Wait only on the rare case where the frame being finished is the one
        // currently exiting process() so SimpleC2Component has inserted it into mPendingWork.
        if (matchedPending && !meta.readyForAsyncFinish) {
            mCapCv.wait_for(lk, std::chrono::milliseconds(50), [&]() {
                return !mInProcess || mCapPauseReq || mCapStopReq;
            });
            if (mCapPauseReq || mCapStopReq) {
                return true;
            }
            lk.unlock();
            usleep(1000);
        }
    }

    if (shouldLog) {
        ALOGI("Emitted frame #%llu (%ux%u, ts=%llu, fps=%.1f, mode=%s, pending=%zu)",
              static_cast<unsigned long long>(frameNum),
              cropW, cropH,
              static_cast<unsigned long long>(tsUs),
              fps,
              useDmabuf ? "ZC" : "MMAP",
              pendingAfter);
    }

    if (!matchedPending) {
        ALOGW("Decoded frame #%llu (ts=%llu) has no matching pending work",
              static_cast<unsigned long long>(frameNum),
              static_cast<unsigned long long>(tsUs));
        return true;
    }

    uint64_t targetFrameIdx = meta.frameIndex;
    uint64_t targetTs = meta.timestamp;
    uint32_t outW = cropW, outH = cropH;
    C2FrameData::flags_t outFlags = markEos
                                        ? C2FrameData::FLAG_END_OF_STREAM
                                        : static_cast<C2FrameData::flags_t>(0);

    finish(targetFrameIdx, [outBuf, targetTs, targetFrameIdx, outFlags, sendSizeUpdate, outW, outH](
                               const std::unique_ptr<C2Work> &w) {
        w->workletsProcessed = 1;
        auto &out = w->worklets.front()->output;
        out.buffers.clear();
        out.buffers.push_back(outBuf);
        out.ordinal.timestamp = targetTs;
        out.ordinal.frameIndex = targetFrameIdx;
        out.flags = outFlags;
        if (sendSizeUpdate) {
            out.configUpdate.push_back(
                C2Param::Copy(*std::make_shared<C2StreamPictureSizeInfo::output>(0u, outW, outH)));
        }
        w->result = C2_OK;
    });

    if (markEos) {
        mCapCv.notify_all();
    }
    return true;
}

void C2VenusDec::finishEosIfPending() {
    uint64_t eosIdx = 0;
    size_t pending = 0;
    {
        std::unique_lock<std::mutex> lk(mMutex);
        if (!mEosPending) {
            mEosComplete = true;
            mCapCv.notify_all();
            return;
        }
        eosIdx = mEosFrameIndex;
        mEosPending = false;
        pending = mPendingFrames.size();
        mCapCv.wait_for(lk, std::chrono::milliseconds(50), [&]() {
            return !mInProcess || mCapPauseReq || mCapStopReq;
        });
        if (mCapPauseReq || mCapStopReq) {
            return;
        }
    }
    usleep(1000);
    finish(eosIdx, [eosIdx](const std::unique_ptr<C2Work> &w) {
        w->workletsProcessed = 1;
        auto &out = w->worklets.front()->output;
        out.buffers.clear();
        out.flags = C2FrameData::FLAG_END_OF_STREAM;
        out.ordinal = w->input.ordinal;
        out.ordinal.frameIndex = eosIdx;
        w->result = C2_OK;
    });
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mEosComplete = true;
    }
    mCapCv.notify_all();
    ALOGI("EOS completed async: frameIdx=%llu pending=%zu",
          static_cast<unsigned long long>(eosIdx), pending);
}

void C2VenusDec::capThreadLoop() {
    for (;;) {
        int fd = -1;
        int wakeFd = -1;
        bool capStreaming = false;
        bool useDmabuf = false;
        bool needRestart = false;
        bool needRefill = false;
        bool eosPending = false;
        std::shared_ptr<C2BlockPool> pool;

        {
            std::unique_lock<std::mutex> lk(mMutex);
            if (mCapPauseReq) {
                mCapPaused = true;
                mCapCv.notify_all();
                mCapCv.wait(lk, [&]() { return !mCapPauseReq || mCapStopReq; });
                mCapPaused = false;
            }
            if (mCapStopReq) break;
            if (mEosComplete) {
                mCapCv.wait(lk, [&]() { return !mEosComplete || mCapPauseReq || mCapStopReq; });
                continue;
            }
            fd = mFd;
            wakeFd = mWakeFd;
            pool = mPool;
            capStreaming = mCapStreaming;
            useDmabuf = mUseCapDmabuf;
            needRestart = mCapNeedsRestart;
            needRefill = (capStreaming && useDmabuf && hasEmptyCapSlotLocked());
            eosPending = mEosPending;
        }

        if (fd < 0 || wakeFd < 0) {
            std::unique_lock<std::mutex> lk(mMutex);
            mCapCv.wait_for(lk, std::chrono::milliseconds(50), [&]() {
                return mCapStopReq || mCapPauseReq || mFd >= 0;
            });
            continue;
        }

        bool refillAllocOk = true;
        if (useDmabuf && needRestart && pool) {
            refillAllocOk = refillCaptureBlocksAsync(pool);
            bool hasQueued = false;
            {
                std::lock_guard<std::mutex> lk(mMutex);
                for (const auto &cb : mCapBufs) {
                    if (cb.queued) {
                        hasQueued = true;
                        break;
                    }
                }
            }
            if (hasQueued) {
                enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                if (xioctl(fd, VIDIOC_STREAMON, &capType) == 0) {
                    std::lock_guard<std::mutex> lk(mMutex);
                    mCapStreaming = true;
                    mCapNeedsRestart = false;
                    capStreaming = true;
                    needRestart = false;
                    ALOGI("Restarted DMABUF CAPTURE stream after flush");
                }
            }
        } else if (needRefill && pool) {
            refillAllocOk = refillCaptureBlocksAsync(pool);
        }

        int timeoutMs = !refillAllocOk ? 30 : ((needRefill || needRestart || eosPending) ? 5 : 100);
        struct pollfd pfds[2] = {
            { .fd = fd, .events = POLLIN | POLLPRI, .revents = 0 },
            { .fd = wakeFd, .events = POLLIN, .revents = 0 },
        };
        int pr = poll(pfds, 2, timeoutMs);

        if (pr > 0 && (pfds[1].revents & POLLIN)) {
            uint64_t val = 0;
            while (read(wakeFd, &val, sizeof(val)) > 0) {}
        }

        {
            std::lock_guard<std::mutex> lk(mMutex);
            if (mCapPauseReq || mCapStopReq) continue;
            pool = mPool;
            capStreaming = mCapStreaming;
            useDmabuf = mUseCapDmabuf;
        }

        if (pr <= 0) continue;

        if (pfds[0].revents & POLLPRI) {
            struct v4l2_event ev = {};
            while (xioctl(fd, VIDIOC_DQEVENT, &ev) == 0) {
                if (ev.type == V4L2_EVENT_SOURCE_CHANGE) {
                    if (!pool) {
                        std::unique_lock<std::mutex> lk(mMutex);
                        mCapCv.wait_for(lk, std::chrono::milliseconds(500), [&]() {
                            return mPool != nullptr || mCapPauseReq || mCapStopReq;
                        });
                        if (mCapPauseReq || mCapStopReq) break;
                        pool = mPool;
                    }
                    if (!handleSourceChange(pool)) {
                        std::lock_guard<std::mutex> lk(mMutex);
                        mSignalledError = true;
                        mCapCv.notify_all();
                        break;
                    }
                    std::lock_guard<std::mutex> lk(mMutex);
                    capStreaming = mCapStreaming;
                    useDmabuf = mUseCapDmabuf;
                } else if (ev.type == V4L2_EVENT_EOS) {
                    finishEosIfPending();
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(mMutex);
            if (mCapPauseReq || mCapStopReq) continue;
            capStreaming = mCapStreaming;
            useDmabuf = mUseCapDmabuf;
        }

        if (capStreaming && (pfds[0].revents & POLLIN)) {
            for (;;) {
                {
                    std::lock_guard<std::mutex> lk(mMutex);
                    if (mCapPauseReq || mCapStopReq || !mCapStreaming) break;
                }
                struct v4l2_plane pl = {};
                struct v4l2_buffer b = {};
                b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                b.memory = useDmabuf ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP;
                b.length = 1;
                b.m.planes = &pl;
                if (xioctl(fd, VIDIOC_DQBUF, &b) < 0) break;

                {
                    std::lock_guard<std::mutex> lk(mMutex);
                    if (b.index < mCapBufs.size()) mCapBufs[b.index].queued = false;
                }

                uint64_t tsUs = static_cast<uint64_t>(b.timestamp.tv_sec) * 1000000ULL +
                                static_cast<uint64_t>(b.timestamp.tv_usec);
                bool last = (b.flags & V4L2_BUF_FLAG_LAST) != 0;
                if (pl.bytesused > 0) {
                    emitDecodedFrameAsync(b.index, pl.bytesused, tsUs, b.flags, pool);
                }

                {
                    std::lock_guard<std::mutex> lk(mMutex);
                    if (mCapPauseReq || mCapStopReq || !mCapStreaming) break;
                }

                if (useDmabuf) {
                    std::shared_ptr<C2GraphicBlock> unusedBlock;
                    {
                        std::lock_guard<std::mutex> lk(mMutex);
                        if (b.index < mCapBufs.size() && mCapBufs[b.index].block) {
                            unusedBlock = std::move(mCapBufs[b.index].block);
                        }
                    }
                    if (unusedBlock) {
                        queueCapDmabufSlot(b.index, std::move(unusedBlock));
                    } else if (pool) {
                        refillCaptureBlocksAsync(pool);
                    }
                } else {
                    pl.bytesused = 0;
                    if (xioctl(fd, VIDIOC_QBUF, &b) == 0) {
                        std::lock_guard<std::mutex> lk(mMutex);
                        if (b.index < mCapBufs.size()) mCapBufs[b.index].queued = true;
                    }
                }
                if (last) {
                    finishEosIfPending();
                    break;
                }
            }
        }
    }
}

c2_status_t C2VenusDec::onInit() {
    if (!openDevice()) {
        std::lock_guard<std::mutex> lk(mMutex);
        mSignalledError = true;
        return C2_CORRUPTED;
    }
    std::lock_guard<std::mutex> lk(mMutex);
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
    std::lock_guard<std::mutex> lk(mMutex);
    mSignalledError = false;
}

void C2VenusDec::onRelease() {
    closeDevice();
    mSavedCsd.clear();
    mNeedCsdPrepend = true;
}

c2_status_t C2VenusDec::onFlush_sm() {
    if (mFd < 0) return C2_OK;
    pauseCapThread();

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
    size_t capCount = 0;
    bool useDmabuf = false;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        for (auto &cb : mCapBufs) {
            cb.queued = false;
            cb.block.reset();
            cb.dmabufFd = -1;
            cb.dmabufLen = 0;
        }
        capCount = mCapBufs.size();
        useDmabuf = mUseCapDmabuf;
        mPendingFrames.clear();
        mEosPending = false;
        mEosComplete = false;
        mSentStop = false;
        mNeedCsdPrepend = true;
        mInFrameCount = 0;
        mOutFrameCount = 0;
        mLastLogWallNs = nowMonotonicNs();
        mLastLogFrames = 0;
    }

    enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(mFd, VIDIOC_STREAMON, &outType) == 0) mOutStreaming = true;

    if (capCount > 0) {
        if (useDmabuf) {
            std::lock_guard<std::mutex> lk(mMutex);
            mCapNeedsRestart = true;
        } else {
            for (size_t i = 0; i < capCount; i++) {
                struct v4l2_plane pl = {};
                struct v4l2_buffer b = {};
                b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                b.memory = V4L2_MEMORY_MMAP;
                b.index = static_cast<uint32_t>(i);
                b.length = 1;
                b.m.planes = &pl;
                if (xioctl(mFd, VIDIOC_QBUF, &b) == 0) {
                    std::lock_guard<std::mutex> lk(mMutex);
                    mCapBufs[i].queued = true;
                }
            }
            enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            if (xioctl(mFd, VIDIOC_STREAMON, &capType) == 0) {
                std::lock_guard<std::mutex> lk(mMutex);
                mCapStreaming = true;
            }
        }
    }

    resumeCapThread();
    ALOGI("onFlush_sm: flushed %s (capBufs=%zu, savedCsd=%zu, dmabuf=%d)",
          mInfo.name, capCount, mSavedCsd.size(), useDmabuf ? 1 : 0);
    return C2_OK;
}

void C2VenusDec::process(const std::unique_ptr<C2Work> &work,
                         const std::shared_ptr<C2BlockPool> &pool) {
    work->result = C2_OK;
    work->workletsProcessed = 0;
    work->worklets.front()->output.flags = work->input.flags;

    bool signalledErr = false;
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mPool = pool;
        // All previously queued works have already returned from process()
        // and been inserted into SimpleC2Component's mPendingWork.
        for (auto &pm : mPendingFrames) {
            pm.readyForAsyncFinish = true;
        }
        mInProcess = true;
        signalledErr = mSignalledError;
    }

    struct InProcessGuard {
        std::mutex &mtx;
        std::condition_variable &cv;
        bool &flag;
        ~InProcessGuard() {
            {
                std::lock_guard<std::mutex> lk(mtx);
                flag = false;
            }
            cv.notify_all();
        }
    } guard{mMutex, mCapCv, mInProcess};

    if (signalledErr) {
        work->result = C2_BAD_VALUE;
        work->workletsProcessed = 1;
        return;
    }
    if (mFd < 0 && !openDevice()) {
        std::lock_guard<std::mutex> lk(mMutex);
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
            {
                std::lock_guard<std::mutex> lk(mMutex);
                mEosComplete = false;
            }
            wakeCapThread();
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
        size_t pendingCount = 0;
        {
            std::lock_guard<std::mutex> lk(mMutex);
            mPendingFrames.push_back({
                work->input.ordinal.frameIndex.peekull(),
                tsUs,
                work->input.flags,
                false,
                nowMonotonicNs(),
            });
            pendingCount = mPendingFrames.size();
        }
        if (mInFrameCount <= 3 || (mInFrameCount % 300) == 0) {
            ALOGI("Queued input frame #%llu (len=%zu, csd=%zu, ts=%llu, pending=%zu)",
                  static_cast<unsigned long long>(mInFrameCount),
                  copyLen, mSavedCsd.size(),
                  static_cast<unsigned long long>(tsUs),
                  pendingCount);
        }
        wakeCapThread();
    }

    if (isEos) {
        {
            std::lock_guard<std::mutex> lk(mMutex);
            mEosPending = true;
            mEosComplete = false;
            mEosFrameIndex = work->input.ordinal.frameIndex.peekull();
        }
        if (!mSentStop) {
            struct v4l2_decoder_cmd cmd = {};
            cmd.cmd = V4L2_DEC_CMD_STOP;
            xioctl(mFd, VIDIOC_DECODER_CMD, &cmd);
            mSentStop = true;
        }
        wakeCapThread();
    }
}

c2_status_t C2VenusDec::drain(uint32_t /* drainMode */,
                              const std::shared_ptr<C2BlockPool> &pool) {
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mPool = pool;
        mEosComplete = false;
    }
    if (mFd >= 0 && !mSentStop) {
        struct v4l2_decoder_cmd cmd = {};
        cmd.cmd = V4L2_DEC_CMD_STOP;
        xioctl(mFd, VIDIOC_DECODER_CMD, &cmd);
        mSentStop = true;
    }
    wakeCapThread();
    std::unique_lock<std::mutex> lk(mMutex);
    mCapCv.wait_for(lk, std::chrono::milliseconds(2000), [&]() {
        return mEosComplete || mPendingFrames.empty() || mSignalledError || mCapStopReq;
    });
    return C2_OK;
}

} // namespace android
