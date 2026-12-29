#define LOG_TAG "C2VenusEnc"

#include "C2VenusEnc.h"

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
#include <cmath>
#include <cstdio>
#include <cstring>

#ifndef V4L2_BUF_FLAG_LAST
#define V4L2_BUF_FLAG_LAST 0x00100000
#endif

#ifndef V4L2_CID_MPEG_VIDEO_H264_I_PERIOD
#define V4L2_CID_MPEG_VIDEO_H264_I_PERIOD (V4L2_CID_CODEC_BASE + 358)
#endif

namespace android {

static constexpr uint32_t kEncMinW = 96, kEncMinH = 96;
static constexpr uint32_t kEncMaxW = 3840, kEncMaxH = 2160;
static constexpr uint32_t kNumOutBufs = 6;
static constexpr uint32_t kNumCapBufs = 6;
static constexpr uint32_t kMinBitrate = 32000;
static constexpr uint32_t kMaxBitrate = 100000000;
static constexpr uint32_t kDefaultBitrate = 10000000;

static inline uint32_t alignUp(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

const std::vector<VenusEncCodecInfo> &GetVenusEncCodecInfos() {
    static const std::vector<VenusEncCodecInfo> kInfos = {
        {
            "c2.v4l2.avc.encoder",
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
            "c2.v4l2.hevc.encoder",
            "video/hevc",
            V4L2_PIX_FMT_HEVC,
            PROFILE_HEVC_MAIN,
            LEVEL_HEVC_MAIN_5_1,
            {
                PROFILE_HEVC_MAIN,
            },
        },
    };
    return kInfos;
}

const VenusEncCodecInfo *FindVenusEncCodecInfo(const std::string &name) {
    for (const auto &info : GetVenusEncCodecInfos()) {
        if (name == info.name) return &info;
    }
    return nullptr;
}

VenusEncIntf::VenusEncIntf(const std::shared_ptr<C2ReflectorHelper> &helper,
                           const VenusEncCodecInfo &info)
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
            .withConstValue(new C2ComponentKindSetting(C2Component::KIND_ENCODER))
            .build());

    addParameter(
        DefineParam(mInputMediaType, C2_PARAMKEY_INPUT_MEDIA_TYPE)
            .withConstValue(AllocSharedString<C2PortMediaTypeSetting::input>("video/raw"))
            .build());

    addParameter(
        DefineParam(mOutputMediaType, C2_PARAMKEY_OUTPUT_MEDIA_TYPE)
            .withConstValue(AllocSharedString<C2PortMediaTypeSetting::output>(info.mediaType))
            .build());

    addParameter(
        DefineParam(mInputFormat, C2_PARAMKEY_INPUT_STREAM_BUFFER_TYPE)
            .withConstValue(new C2StreamBufferTypeSetting::input(0u, C2BufferData::GRAPHIC))
            .build());

    addParameter(
        DefineParam(mOutputFormat, C2_PARAMKEY_OUTPUT_STREAM_BUFFER_TYPE)
            .withConstValue(new C2StreamBufferTypeSetting::output(0u, C2BufferData::LINEAR))
            .build());

    addParameter(
        DefineParam(mSize, C2_PARAMKEY_PICTURE_SIZE)
            .withDefault(new C2StreamPictureSizeInfo::input(0u, 1920, 1080))
            .withFields({
                C2F(mSize, width).inRange(kEncMinW, kEncMaxW, 2),
                C2F(mSize, height).inRange(kEncMinH, kEncMaxH, 2),
            })
            .withSetter(+[](bool, const C2P<C2StreamPictureSizeInfo::input> &old,
                            C2P<C2StreamPictureSizeInfo::input> &me) -> C2R {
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
        DefineParam(mPixelFormat, C2_PARAMKEY_PIXEL_FORMAT)
            .withDefault(new C2StreamPixelFormatInfo::input(0u, HAL_PIXEL_FORMAT_YCbCr_420_888))
            .withFields({
                C2F(mPixelFormat, value).oneOf({
                    HAL_PIXEL_FORMAT_YCbCr_420_888,
                    HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,
                    HAL_PIXEL_FORMAT_YCrCb_420_SP,
                    HAL_PIXEL_FORMAT_RGBA_8888,
                }),
            })
            .withSetter(Setter<decltype(*mPixelFormat)>::StrictValueWithNoDeps)
            .build());

    addParameter(
        DefineParam(mUsage, C2_PARAMKEY_INPUT_STREAM_USAGE)
            .withConstValue(new C2StreamUsageTuning::input(
                0u, C2MemoryUsage(C2MemoryUsage::CPU_READ).expected))
            .build());

    addParameter(
        DefineParam(mFrameRate, C2_PARAMKEY_FRAME_RATE)
            .withDefault(new C2StreamFrameRateInfo::output(0u, 30.0f))
            .withFields({ C2F(mFrameRate, value).inRange(1.0f, 60.0f) })
            .withSetter(+[](bool, const C2P<C2StreamFrameRateInfo::output> &old,
                            C2P<C2StreamFrameRateInfo::output> &me) -> C2R {
                if (!std::isfinite(me.v.value) || me.v.value < 1.0f) {
                    me.set().value = 30.0f;
                } else if (me.v.value > 60.0f) {
                    me.set().value = 60.0f;
                }
                (void)old;
                return C2R::Ok();
            })
            .build());

    addParameter(
        DefineParam(mBitrate, C2_PARAMKEY_BITRATE)
            .withDefault(new C2StreamBitrateInfo::output(0u, kDefaultBitrate))
            .withFields({ C2F(mBitrate, value).inRange(kMinBitrate, kMaxBitrate) })
            .withSetter(+[](bool, const C2P<C2StreamBitrateInfo::output> &,
                            C2P<C2StreamBitrateInfo::output> &me) -> C2R {
                me.set().value = std::clamp(me.v.value, kMinBitrate, kMaxBitrate);
                return C2R::Ok();
            })
            .build());

    addParameter(
        DefineParam(mBitrateMode, C2_PARAMKEY_BITRATE_MODE)
            .withDefault(new C2StreamBitrateModeTuning::output(0u, C2Config::BITRATE_VARIABLE))
            .withFields({
                C2F(mBitrateMode, value).oneOf({
                    C2Config::BITRATE_CONST,
                    C2Config::BITRATE_VARIABLE,
                    C2Config::BITRATE_VARIABLE_SKIP_ALLOWED,
                }),
            })
            .withSetter(Setter<decltype(*mBitrateMode)>::NonStrictValueWithNoDeps)
            .build());

    addParameter(
        DefineParam(mSyncFramePeriod, C2_PARAMKEY_SYNC_FRAME_INTERVAL)
            .withDefault(new C2StreamSyncFrameIntervalTuning::output(0u, 1000000))
            .withFields({ C2F(mSyncFramePeriod, value).any() })
            .withSetter(Setter<decltype(*mSyncFramePeriod)>::StrictValueWithNoDeps)
            .build());

    addParameter(
        DefineParam(mRequestSyncFrame, C2_PARAMKEY_REQUEST_SYNC_FRAME)
            .withDefault(new C2StreamRequestSyncFrameTuning::output(0u, C2_FALSE))
            .withFields({ C2F(mRequestSyncFrame, value).oneOf({ C2_FALSE, C2_TRUE }) })
            .withSetter(Setter<decltype(*mRequestSyncFrame)>::NonStrictValueWithNoDeps)
            .build());

    addParameter(
        DefineParam(mProfileLevel, C2_PARAMKEY_PROFILE_LEVEL)
            .withDefault(new C2StreamProfileLevelInfo::output(0u, info.defaultProfile, info.defaultLevel))
            .withFields({
                C2F(mProfileLevel, profile).oneOf(info.profiles),
                C2F(mProfileLevel, level).inRange(LEVEL_AVC_1, LEVEL_HEVC_MAIN_5_2),
            })
            .withSetter(+[](bool, C2P<C2StreamProfileLevelInfo::output> &) -> C2R {
                return C2R::Ok();
            })
            .build());

    addParameter(
        DefineParam(mColorAspects, C2_PARAMKEY_COLOR_ASPECTS)
            .withDefault(new C2StreamColorAspectsInfo::input(
                0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                C2Color::TRANSFER_170M, C2Color::MATRIX_BT709))
            .withFields({
                C2F(mColorAspects, range).inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                C2F(mColorAspects, primaries).inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                C2F(mColorAspects, transfer).inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                C2F(mColorAspects, matrix).inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
            })
            .withSetter(+[](bool, C2P<C2StreamColorAspectsInfo::input> &) -> C2R { return C2R::Ok(); })
            .build());

    addParameter(
        DefineParam(mCodedColorAspects, C2_PARAMKEY_VUI_COLOR_ASPECTS)
            .withDefault(new C2StreamColorAspectsInfo::output(
                0u, C2Color::RANGE_LIMITED, C2Color::PRIMARIES_BT709,
                C2Color::TRANSFER_170M, C2Color::MATRIX_BT709))
            .withFields({
                C2F(mCodedColorAspects, range).inRange(C2Color::RANGE_UNSPECIFIED, C2Color::RANGE_OTHER),
                C2F(mCodedColorAspects, primaries).inRange(C2Color::PRIMARIES_UNSPECIFIED, C2Color::PRIMARIES_OTHER),
                C2F(mCodedColorAspects, transfer).inRange(C2Color::TRANSFER_UNSPECIFIED, C2Color::TRANSFER_OTHER),
                C2F(mCodedColorAspects, matrix).inRange(C2Color::MATRIX_UNSPECIFIED, C2Color::MATRIX_OTHER),
            })
            .withSetter(+[](bool, C2P<C2StreamColorAspectsInfo::output> &) -> C2R { return C2R::Ok(); })
            .build());

    C2BlockPool::local_id_t poolIds[] = { C2BlockPool::BASIC_LINEAR };
    addParameter(
        DefineParam(mOutputPoolIds, C2_PARAMKEY_OUTPUT_BLOCK_POOLS)
            .withDefault(C2PortBlockPoolsTuning::output::AllocShared(poolIds))
            .withFields({
                C2F(mOutputPoolIds, m.values[0]).any(),
                C2F(mOutputPoolIds, m.values).inRange(0, 1),
            })
            .withSetter(Setter<C2PortBlockPoolsTuning::output>::NonStrictValuesWithNoDeps)
            .build());

    addParameter(
        DefineParam(mActualInputDelay, C2_PARAMKEY_INPUT_DELAY)
            .withConstValue(new C2PortActualDelayTuning::input(0u))
            .build());

    addParameter(
        DefineParam(mActualOutputDelay, C2_PARAMKEY_OUTPUT_DELAY)
            .withConstValue(new C2PortActualDelayTuning::output(2u))
            .build());

    addParameter(
        DefineParam(mActualPipelineDelay, C2_PARAMKEY_PIPELINE_DELAY)
            .withConstValue(new C2ActualPipelineDelayTuning(2u))
            .build());
}

bool VenusEncIntf::takeRequestSyncFrame() {
    if (!mRequestSyncFrame || mRequestSyncFrame->value == C2_FALSE) {
        return false;
    }
    C2StreamRequestSyncFrameTuning::output clear(0u, C2_FALSE);
    std::vector<std::unique_ptr<C2SettingResult>> failures;
    config({ &clear }, C2_MAY_BLOCK, &failures);
    return true;
}

static bool devSupportsFmt(int fd, uint32_t bufType, uint32_t pixfmt) {
    struct v4l2_fmtdesc desc = {};
    desc.type = bufType;
    for (uint32_t i = 0; i < 32; ++i) {
        desc.index = i;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &desc) < 0) break;
        if (desc.pixelformat == pixfmt) return true;
    }
    return false;
}

static int findStartCode(const uint8_t *data, size_t size, size_t pos, size_t *scLen) {
    for (size_t i = pos; i + 3 < size; ++i) {
        if (data[i] == 0 && data[i + 1] == 0) {
            if (data[i + 2] == 1) {
                *scLen = 3;
                return static_cast<int>(i);
            }
            if (i + 4 <= size && data[i + 2] == 0 && data[i + 3] == 1) {
                *scLen = 4;
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

static void inspectAnnexB(const uint8_t *data, size_t size, uint32_t v4l2Fmt,
                          std::vector<uint8_t> *outCsd, bool *outHasIdr) {
    if (outCsd) outCsd->clear();
    if (outHasIdr) *outHasIdr = false;
    size_t pos = 0;
    while (pos + 4 <= size) {
        size_t scLen = 0;
        int start = findStartCode(data, size, pos, &scLen);
        if (start < 0) break;
        size_t nalStart = static_cast<size_t>(start) + scLen;
        if (nalStart >= size) break;

        size_t nextScLen = 0;
        int nextStart = findStartCode(data, size, nalStart, &nextScLen);
        size_t nalEnd = (nextStart < 0) ? size : static_cast<size_t>(nextStart);

        uint8_t header = data[nalStart];
        if (v4l2Fmt == V4L2_PIX_FMT_H264) {
            uint8_t nalType = header & 0x1fu;
            if ((nalType == 7 || nalType == 8) && outCsd) {
                outCsd->insert(outCsd->end(), data + start, data + nalEnd);
            } else if (nalType == 5 && outHasIdr) {
                *outHasIdr = true;
            }
        } else if (v4l2Fmt == V4L2_PIX_FMT_HEVC) {
            uint8_t nalType = (header >> 1) & 0x3fu;
            if ((nalType == 32 || nalType == 33 || nalType == 34) && outCsd) {
                outCsd->insert(outCsd->end(), data + start, data + nalEnd);
            } else if ((nalType == 19 || nalType == 20) && outHasIdr) {
                *outHasIdr = true;
            }
        }
        pos = nalEnd;
    }
}

static inline uint8_t clampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void copyGraphicViewToNv12(const C2GraphicView &view, uint32_t width, uint32_t height,
                                  uint8_t *dstBase, uint32_t yStride, uint32_t yScLines) {
    const C2PlanarLayout &lay = view.layout();
    uint8_t *dstY = dstBase;
    uint8_t *dstUV = dstBase + static_cast<size_t>(yStride) * yScLines;
    const uint32_t uvStride = yStride;
    const uint32_t halfW = width / 2;
    const uint32_t halfH = height / 2;

    if (lay.type == C2PlanarLayout::TYPE_YUV) {
        const uint8_t *srcY = view.data()[C2PlanarLayout::PLANE_Y];
        const uint8_t *srcU = view.data()[C2PlanarLayout::PLANE_U];
        const uint8_t *srcV = view.data()[C2PlanarLayout::PLANE_V];
        const auto &py = lay.planes[C2PlanarLayout::PLANE_Y];
        const auto &pu = lay.planes[C2PlanarLayout::PLANE_U];
        const auto &pv = lay.planes[C2PlanarLayout::PLANE_V];
        if (!srcY || !srcU || !srcV) return;

        // Copy Y plane
        if (py.colInc == 1) {
            for (uint32_t y = 0; y < height; ++y) {
                std::memcpy(dstY + static_cast<size_t>(y) * yStride,
                            srcY + static_cast<size_t>(y) * py.rowInc,
                            width);
            }
        } else {
            for (uint32_t y = 0; y < height; ++y) {
                uint8_t *dy = dstY + static_cast<size_t>(y) * yStride;
                const uint8_t *sy = srcY + static_cast<size_t>(y) * py.rowInc;
                for (uint32_t x = 0; x < width; ++x) dy[x] = sy[x * py.colInc];
            }
        }

        // Copy UV plane into NV12 (interleaved U, V)
        if (pu.colInc == 2 && pv.colInc == 2 && pu.rowInc == pv.rowInc && srcV == srcU + 1) {
            for (uint32_t y = 0; y < halfH; ++y) {
                std::memcpy(dstUV + static_cast<size_t>(y) * uvStride,
                            srcU + static_cast<size_t>(y) * pu.rowInc,
                            width);
            }
        } else if (pu.colInc == 2 && pv.colInc == 2 && pu.rowInc == pv.rowInc && srcU == srcV + 1) {
            // NV21 -> NV12 swap
            for (uint32_t y = 0; y < halfH; ++y) {
                uint8_t *duv = dstUV + static_cast<size_t>(y) * uvStride;
                const uint8_t *su = srcU + static_cast<size_t>(y) * pu.rowInc;
                const uint8_t *sv = srcV + static_cast<size_t>(y) * pv.rowInc;
                for (uint32_t x = 0; x < halfW; ++x) {
                    duv[x * 2] = su[x * 2];
                    duv[x * 2 + 1] = sv[x * 2];
                }
            }
        } else {
            // Planar I420/YV12 or general stride -> NV12
            for (uint32_t y = 0; y < halfH; ++y) {
                uint8_t *duv = dstUV + static_cast<size_t>(y) * uvStride;
                const uint8_t *su = srcU + static_cast<size_t>(y) * pu.rowInc;
                const uint8_t *sv = srcV + static_cast<size_t>(y) * pv.rowInc;
                for (uint32_t x = 0; x < halfW; ++x) {
                    duv[x * 2] = su[x * pu.colInc];
                    duv[x * 2 + 1] = sv[x * pv.colInc];
                }
            }
        }
        return;
    }

    // Fallback: RGBA/RGB -> NV12 (BT.601 limited range)
    const uint8_t *src = view.data()[0];
    if (!src) return;
    const auto &p0 = lay.planes[0];
    const int32_t rInc = p0.colInc;
    const int32_t rowInc = p0.rowInc;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *sr = src + static_cast<size_t>(y) * rowInc;
        uint8_t *dy = dstY + static_cast<size_t>(y) * yStride;
        for (uint32_t x = 0; x < width; ++x) {
            int r = sr[x * rInc + 0];
            int g = sr[x * rInc + 1];
            int b = sr[x * rInc + 2];
            dy[x] = clampU8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
        }
    }
    for (uint32_t y = 0; y < halfH; ++y) {
        const uint8_t *sr = src + static_cast<size_t>(y * 2) * rowInc;
        uint8_t *duv = dstUV + static_cast<size_t>(y) * uvStride;
        for (uint32_t x = 0; x < halfW; ++x) {
            int r = sr[x * 2 * rInc + 0];
            int g = sr[x * 2 * rInc + 1];
            int b = sr[x * 2 * rInc + 2];
            duv[x * 2] = clampU8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            duv[x * 2 + 1] = clampU8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
}

C2VenusEnc::C2VenusEnc(const VenusEncCodecInfo &info,
                       c2_node_id_t id,
                       const std::shared_ptr<VenusEncIntf> &intf)
    : SimpleC2Component(std::make_shared<SimpleC2Interface<VenusEncIntf>>(info.name, id, intf)),
      mInfo(info),
      mIntf(intf) {}

C2VenusEnc::~C2VenusEnc() {
    onRelease();
}

void C2VenusEnc::setCtrl(uint32_t id, int32_t val, const char *name) {
    struct v4l2_control ctrl = {};
    ctrl.id = id;
    ctrl.value = val;
    if (xioctl(mFd, VIDIOC_S_CTRL, &ctrl) < 0) {
        ALOGW("S_CTRL %s (0x%x=%d) failed: %s", name, id, val, strerror(errno));
    }
}

bool C2VenusEnc::openDevice() {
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
                devSupportsFmt(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, V4L2_PIX_FMT_NV12) &&
                devSupportsFmt(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, mInfo.v4l2PixFmt)) {
                match = true;
            }
        }
        if (match) {
            mFd = fd;
            ALOGI("Opened Venus encoder %s for %s (driver=%s card=%s)",
                  path, mInfo.name,
                  reinterpret_cast<const char *>(cap.driver),
                  reinterpret_cast<const char *>(cap.card));
            return true;
        }
        close(fd);
    }

    ALOGE("No Venus V4L2 encoder node found for %s (pixfmt=0x%x)", mInfo.name, mInfo.v4l2PixFmt);
    return false;
}

bool C2VenusEnc::configureAndStart(uint32_t width, uint32_t height) {
    if (mConfigured && width == mWidth && height == mHeight) return true;
    stopAndUnmap();
    if (!openDevice()) return false;

    mWidth = std::clamp(width, kEncMinW, kEncMaxW) & ~1u;
    mHeight = std::clamp(height, kEncMinH, kEncMaxH) & ~1u;

    // 1. Set OUTPUT_MPLANE (raw NV12 input)
    struct v4l2_format fmt = {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    fmt.fmt.pix_mp.width = mWidth;
    fmt.fmt.pix_mp.height = mHeight;
    fmt.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
    fmt.fmt.pix_mp.num_planes = 1;
    if (xioctl(mFd, VIDIOC_S_FMT, &fmt) < 0) {
        ALOGE("S_FMT OUTPUT NV12 %ux%u failed: %s", mWidth, mHeight, strerror(errno));
        return false;
    }
    mAlignedW = fmt.fmt.pix_mp.width;
    mAlignedH = fmt.fmt.pix_mp.height;
    mYStride = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    if (mYStride == 0) mYStride = alignUp(mAlignedW, 128);
    mYScLines = alignUp(mHeight, 32);
    mOutSizeImage = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;

    // 2. Set CAPTURE_MPLANE (encoded H.264/HEVC output)
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    fmt.fmt.pix_mp.width = mWidth;
    fmt.fmt.pix_mp.height = mHeight;
    fmt.fmt.pix_mp.pixelformat = mInfo.v4l2PixFmt;
    fmt.fmt.pix_mp.num_planes = 1;
    if (xioctl(mFd, VIDIOC_S_FMT, &fmt) < 0) {
        ALOGE("S_FMT CAPTURE (0x%x) %ux%u failed: %s",
              mInfo.v4l2PixFmt, mWidth, mHeight, strerror(errno));
        return false;
    }
    mCapSizeImage = fmt.fmt.pix_mp.plane_fmt[0].sizeimage;

    // 3. Set crop selection (CRITICAL: venc.c requires V4L2_BUF_TYPE_VIDEO_OUTPUT, not _MPLANE)
    struct v4l2_selection sel = {};
    sel.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    sel.target = V4L2_SEL_TGT_CROP;
    sel.r.left = 0;
    sel.r.top = 0;
    sel.r.width = mWidth;
    sel.r.height = mHeight;
    if (xioctl(mFd, VIDIOC_S_SELECTION, &sel) < 0) {
        ALOGW("S_SELECTION CROP %ux%u failed: %s", mWidth, mHeight, strerror(errno));
    }

    // 4. Set frame rate
    float fpsF = mIntf->frameRate() ? mIntf->frameRate()->value : 30.0f;
    uint32_t fps = static_cast<uint32_t>(std::clamp(std::lround(fpsF), 1l, 60l));
    struct v4l2_streamparm parm = {};
    parm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    parm.parm.output.timeperframe.numerator = 1;
    parm.parm.output.timeperframe.denominator = fps;
    if (xioctl(mFd, VIDIOC_S_PARM, &parm) < 0) {
        ALOGW("S_PARM fps=%u failed: %s", fps, strerror(errno));
    }

    // 5. Set encoder controls
    uint32_t bitrate = mIntf->bitrate() ? mIntf->bitrate()->value : kDefaultBitrate;
    bitrate = std::clamp(bitrate, kMinBitrate, kMaxBitrate);
    mLastBitrate = bitrate;

    auto bm = mIntf->bitrateMode() ? mIntf->bitrateMode()->value : C2Config::BITRATE_VARIABLE;
    int32_t v4l2Bm = (bm == C2Config::BITRATE_CONST)
                         ? V4L2_MPEG_VIDEO_BITRATE_MODE_CBR
                         : V4L2_MPEG_VIDEO_BITRATE_MODE_VBR;

    int64_t syncUs = mIntf->syncFramePeriod() ? mIntf->syncFramePeriod()->value : 1000000;
    int32_t gop = 30;
    if (syncUs > 0) {
        gop = static_cast<int32_t>(std::clamp<int64_t>((syncUs * fps) / 1000000LL, 1, 300));
    }

    setCtrl(V4L2_CID_MPEG_VIDEO_HEADER_MODE,
            V4L2_MPEG_VIDEO_HEADER_MODE_JOINED_WITH_1ST_FRAME, "HEADER_MODE");
    setCtrl(V4L2_CID_MPEG_VIDEO_BITRATE_MODE, v4l2Bm, "BITRATE_MODE");
    setCtrl(V4L2_CID_MPEG_VIDEO_BITRATE, static_cast<int32_t>(bitrate), "BITRATE");
    setCtrl(V4L2_CID_MPEG_VIDEO_BITRATE_PEAK,
            static_cast<int32_t>(std::clamp<uint64_t>(static_cast<uint64_t>(bitrate) * 2u, bitrate, kMaxBitrate)),
            "BITRATE_PEAK");
    setCtrl(V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, "B_FRAMES");
    setCtrl(V4L2_CID_MPEG_VIDEO_GOP_SIZE, gop, "GOP_SIZE");

    bool isUhd = (mWidth > 1920 || mHeight > 1080);
    if (mInfo.v4l2PixFmt == V4L2_PIX_FMT_H264) {
        setCtrl(V4L2_CID_MPEG_VIDEO_H264_I_PERIOD, gop, "H264_I_PERIOD");
        int32_t v4l2Prof = V4L2_MPEG_VIDEO_H264_PROFILE_HIGH;
        auto reqProf = mIntf->profileLevel() ? mIntf->profileLevel()->profile : PROFILE_AVC_HIGH;
        if (reqProf == PROFILE_AVC_BASELINE) v4l2Prof = V4L2_MPEG_VIDEO_H264_PROFILE_BASELINE;
        else if (reqProf == PROFILE_AVC_CONSTRAINED_BASELINE) v4l2Prof = V4L2_MPEG_VIDEO_H264_PROFILE_CONSTRAINED_BASELINE;
        else if (reqProf == PROFILE_AVC_MAIN) v4l2Prof = V4L2_MPEG_VIDEO_H264_PROFILE_MAIN;
        setCtrl(V4L2_CID_MPEG_VIDEO_H264_PROFILE, v4l2Prof, "H264_PROFILE");
        int32_t v4l2Lvl = isUhd ? V4L2_MPEG_VIDEO_H264_LEVEL_5_1 : V4L2_MPEG_VIDEO_H264_LEVEL_4_1;
        setCtrl(V4L2_CID_MPEG_VIDEO_H264_LEVEL, v4l2Lvl, "H264_LEVEL");
    } else if (mInfo.v4l2PixFmt == V4L2_PIX_FMT_HEVC) {
        setCtrl(V4L2_CID_MPEG_VIDEO_HEVC_PROFILE, V4L2_MPEG_VIDEO_HEVC_PROFILE_MAIN, "HEVC_PROFILE");
        int32_t v4l2Lvl = isUhd ? V4L2_MPEG_VIDEO_HEVC_LEVEL_5_1 : V4L2_MPEG_VIDEO_HEVC_LEVEL_4_1;
        setCtrl(V4L2_CID_MPEG_VIDEO_HEVC_LEVEL, v4l2Lvl, "HEVC_LEVEL");
    }

    // 6. Allocate & mmap OUTPUT buffers
    struct v4l2_requestbuffers req = {};
    req.count = kNumOutBufs;
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mFd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        ALOGE("REQBUFS OUTPUT failed: %s", strerror(errno));
        return false;
    }
    mOutBufs.resize(req.count);
    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_plane pl = {};
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &pl;
        if (xioctl(mFd, VIDIOC_QUERYBUF, &b) < 0) {
            ALOGE("QUERYBUF OUTPUT %u failed: %s", i, strerror(errno));
            stopAndUnmap();
            return false;
        }
        void *p = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, pl.m.mem_offset);
        if (p == MAP_FAILED) {
            ALOGE("mmap OUTPUT %u failed: %s", i, strerror(errno));
            stopAndUnmap();
            return false;
        }
        mOutBufs[i] = { p, pl.length, false };
    }

    // 7. Allocate & mmap CAPTURE buffers
    memset(&req, 0, sizeof(req));
    req.count = kNumCapBufs;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(mFd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        ALOGE("REQBUFS CAPTURE failed: %s", strerror(errno));
        stopAndUnmap();
        return false;
    }
    mCapBufs.resize(req.count);
    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_plane pl = {};
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        b.length = 1;
        b.m.planes = &pl;
        if (xioctl(mFd, VIDIOC_QUERYBUF, &b) < 0) {
            ALOGE("QUERYBUF CAPTURE %u failed: %s", i, strerror(errno));
            stopAndUnmap();
            return false;
        }
        void *p = mmap(nullptr, pl.length, PROT_READ | PROT_WRITE, MAP_SHARED, mFd, pl.m.mem_offset);
        if (p == MAP_FAILED) {
            ALOGE("mmap CAPTURE %u failed: %s", i, strerror(errno));
            stopAndUnmap();
            return false;
        }
        mCapBufs[i] = { p, pl.length, false };

        pl.bytesused = 0;
        if (xioctl(mFd, VIDIOC_QBUF, &b) < 0) {
            ALOGE("initial QBUF CAPTURE %u failed: %s", i, strerror(errno));
            stopAndUnmap();
            return false;
        }
        mCapBufs[i].queued = true;
    }

    enum v4l2_buf_type capType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(mFd, VIDIOC_STREAMON, &capType) < 0) {
        ALOGE("STREAMON CAPTURE failed: %s", strerror(errno));
        stopAndUnmap();
        return false;
    }
    mCapStreaming = true;

    enum v4l2_buf_type outType = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(mFd, VIDIOC_STREAMON, &outType) < 0) {
        ALOGE("STREAMON OUTPUT failed: %s", strerror(errno));
        stopAndUnmap();
        return false;
    }
    mOutStreaming = true;

    mConfigured = true;
    mSentStop = false;
    mSentCsd = false;
    mInFrameCount = 0;
    mOutFrameCount = 0;
    ALOGI("Configured Venus encoder %ux%u (aligned %ux%u yStride=%u yScLines=%u outSz=%u capSz=%u fps=%u br=%u gop=%d)",
          mWidth, mHeight, mAlignedW, mAlignedH, mYStride, mYScLines,
          mOutSizeImage, mCapSizeImage, fps, bitrate, gop);
    return true;
}

void C2VenusEnc::stopAndUnmap() {
    if (mFd >= 0) {
        if (mOutStreaming) {
            enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
            xioctl(mFd, VIDIOC_STREAMOFF, &t);
            mOutStreaming = false;
        }
        if (mCapStreaming) {
            enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            xioctl(mFd, VIDIOC_STREAMOFF, &t);
            mCapStreaming = false;
        }
    }
    for (auto &b : mOutBufs) {
        if (b.ptr && b.len) munmap(b.ptr, b.len);
    }
    mOutBufs.clear();
    for (auto &b : mCapBufs) {
        if (b.ptr && b.len) munmap(b.ptr, b.len);
    }
    mCapBufs.clear();
    if (mFd >= 0) {
        struct v4l2_requestbuffers req = {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        req.memory = V4L2_MEMORY_MMAP;
        xioctl(mFd, VIDIOC_REQBUFS, &req);
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(mFd, VIDIOC_REQBUFS, &req);
    }
    mPending.clear();
    mConfigured = false;
    mSentStop = false;
    mSentCsd = false;
}

void C2VenusEnc::closeDevice() {
    stopAndUnmap();
    if (mFd >= 0) {
        close(mFd);
        mFd = -1;
    }
}

void C2VenusEnc::reclaimOutputBufs() {
    if (mFd < 0 || !mOutStreaming) return;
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

int C2VenusEnc::findFreeOutputBuf() {
    reclaimOutputBufs();
    for (size_t i = 0; i < mOutBufs.size(); ++i) {
        if (!mOutBufs[i].queued) return static_cast<int>(i);
    }
    return -1;
}

bool C2VenusEnc::emitEncodedPacket(uint32_t bufIdx, uint32_t bytesused, uint64_t tsUs,
                                   uint32_t v4l2Flags,
                                   const std::shared_ptr<C2BlockPool> &pool,
                                   const std::unique_ptr<C2Work> &currentWork,
                                   bool isEos) {
    if (bytesused == 0 || !pool || bufIdx >= mCapBufs.size()) return false;

    const uint8_t *src = static_cast<const uint8_t *>(mCapBufs[bufIdx].ptr);
    std::vector<uint8_t> csd;
    bool hasIdr = false;
    inspectAnnexB(src, bytesused, mInfo.v4l2PixFmt, mSentCsd ? nullptr : &csd, &hasIdr);
    bool isKey = ((v4l2Flags & V4L2_BUF_FLAG_KEYFRAME) != 0) || hasIdr;

    std::shared_ptr<C2LinearBlock> block;
    C2MemoryUsage usage = { C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE };
    c2_status_t err = pool->fetchLinearBlock(bytesused, usage, &block);
    if (err != C2_OK || !block) {
        ALOGE("fetchLinearBlock(%u) failed: %d", bytesused, err);
        return false;
    }
    C2WriteView wView = block->map().get();
    if (wView.error() != C2_OK) {
        ALOGE("linear block map() failed: %d", wView.error());
        return false;
    }
    std::memcpy(wView.data(), src, bytesused);

    std::shared_ptr<C2Buffer> outBuf = createLinearBuffer(block, 0, bytesused);
    if (isKey) {
        outBuf->setInfo(std::make_shared<C2StreamPictureTypeInfo::output>(0u, C2Config::SYNC_FRAME));
    }

    bool attachCsd = false;
    if (!mSentCsd && !csd.empty()) {
        attachCsd = true;
        mSentCsd = true;
    }

    mOutFrameCount++;
    if (mOutFrameCount <= 3 || (mOutFrameCount % 120) == 0) {
        ALOGI("Encoded #%llu %ux%u bytes=%u key=%d csd=%zu ts=%llu pending=%zu",
              static_cast<unsigned long long>(mOutFrameCount),
              mWidth, mHeight, bytesused, isKey ? 1 : 0, csd.size(),
              static_cast<unsigned long long>(tsUs), mPending.size());
    }

    uint64_t targetFrameIdx = currentWork ? currentWork->input.ordinal.frameIndex.peekull() : 0;
    uint64_t targetTs = tsUs;
    bool matchedPending = false;
    if (!mPending.empty()) {
        auto it = mPending.begin();
        for (; it != mPending.end(); ++it) {
            if (it->timestampUs == tsUs) break;
        }
        if (it == mPending.end()) it = mPending.begin();
        targetFrameIdx = it->frameIndex;
        targetTs = it->timestampUs;
        mPending.erase(it);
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
        if (attachCsd) {
            std::unique_ptr<C2StreamInitDataInfo::output> csdInfo =
                C2StreamInitDataInfo::output::AllocUnique(csd.size(), 0u);
            if (csdInfo) {
                std::memcpy(csdInfo->m.value, csd.data(), csd.size());
                out.configUpdate.push_back(std::move(csdInfo));
            }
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

void C2VenusEnc::drainOutput(const std::shared_ptr<C2BlockPool> &pool,
                             const std::unique_ptr<C2Work> &currentWork,
                             bool waitForEos,
                             bool eosMode) {
    if (mFd < 0 || !mCapStreaming) return;

    bool gotEos = false;
    int emitted = 0;

    auto drainOnce = [&](int timeoutMs) -> int {
        struct pollfd pfd = { .fd = mFd, .events = POLLIN };
        int pr = poll(&pfd, 1, timeoutMs);
        if (pr <= 0) return pr;
        if (pfd.revents & POLLIN) {
            for (;;) {
                struct v4l2_plane pl = {};
                struct v4l2_buffer b = {};
                b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
                b.memory = V4L2_MEMORY_MMAP;
                b.length = 1;
                b.m.planes = &pl;
                if (xioctl(mFd, VIDIOC_DQBUF, &b) < 0) break;
                if (b.index < mCapBufs.size()) mCapBufs[b.index].queued = false;

                uint64_t tsUs = static_cast<uint64_t>(b.timestamp.tv_sec) * 1000000ULL +
                                static_cast<uint64_t>(b.timestamp.tv_usec);
                bool last = (b.flags & V4L2_BUF_FLAG_LAST) != 0;
                if (pl.bytesused > 0) {
                    if (emitEncodedPacket(b.index, pl.bytesused, tsUs, b.flags,
                                          pool, currentWork, last && eosMode)) {
                        emitted++;
                    }
                }
                pl.bytesused = 0;
                if (xioctl(mFd, VIDIOC_QBUF, &b) == 0 && b.index < mCapBufs.size()) {
                    mCapBufs[b.index].queued = true;
                }
                if (last) {
                    gotEos = true;
                    break;
                }
            }
        }
        return pr;
    };

    if (waitForEos) {
        for (int iter = 0; iter < 50 && !gotEos; ++iter) {
            int pr = drainOnce(20);
            if (pr < 0) break;
            if (pr == 0 && iter > 5 && mPending.empty()) break;
        }
        // Complete any remaining unmatched pending frames so SimpleC2Component never leaks work.
        while (!mPending.empty()) {
            uint64_t fi = mPending.front().frameIndex;
            uint64_t ts = mPending.front().timestampUs;
            mPending.pop_front();
            if (currentWork && currentWork->workletsProcessed == 0 &&
                fi == currentWork->input.ordinal.frameIndex.peekull()) {
                currentWork->workletsProcessed = 1;
                currentWork->worklets.front()->output.ordinal.timestamp = ts;
                currentWork->worklets.front()->output.ordinal.frameIndex = fi;
                currentWork->worklets.front()->output.flags = C2FrameData::FLAG_END_OF_STREAM;
                currentWork->result = C2_OK;
            } else {
                finish(fi, [ts, fi](const std::unique_ptr<C2Work> &w) {
                    w->workletsProcessed = 1;
                    w->worklets.front()->output.ordinal.timestamp = ts;
                    w->worklets.front()->output.ordinal.frameIndex = fi;
                    w->worklets.front()->output.flags = C2FrameData::FLAG_DROP_FRAME;
                    w->result = C2_OK;
                });
            }
        }
    } else {
        drainOnce(0);
        if (emitted == 0 && !mPending.empty()) {
            drainOnce(mPending.size() >= kNumOutBufs - 1 ? 15 : 5);
        }
    }

    if (eosMode && currentWork) {
        if (currentWork->workletsProcessed == 0) {
            currentWork->workletsProcessed = 1;
            currentWork->worklets.front()->output.flags = C2FrameData::FLAG_END_OF_STREAM;
            currentWork->worklets.front()->output.ordinal = currentWork->input.ordinal;
            currentWork->result = C2_OK;
        } else {
            auto &f = currentWork->worklets.front()->output.flags;
            f = static_cast<C2FrameData::flags_t>(f | C2FrameData::FLAG_END_OF_STREAM);
        }
        ALOGI("EOS completed: frameIdx=%llu gotEos=%d emitted=%d",
              static_cast<unsigned long long>(currentWork->input.ordinal.frameIndex.peekull()),
              gotEos ? 1 : 0, emitted);
    }
}

c2_status_t C2VenusEnc::onInit() {
    if (!openDevice()) {
        mSignalledError = true;
        return C2_CORRUPTED;
    }
    mSignalledError = false;
    return C2_OK;
}

c2_status_t C2VenusEnc::onStop() {
    stopAndUnmap();
    return C2_OK;
}

void C2VenusEnc::onReset() {
    closeDevice();
    mSignalledError = false;
}

void C2VenusEnc::onRelease() {
    closeDevice();
}

c2_status_t C2VenusEnc::onFlush_sm() {
    stopAndUnmap();
    return C2_OK;
}

c2_status_t C2VenusEnc::drain(uint32_t drainMode,
                              const std::shared_ptr<C2BlockPool> &pool) {
    if (drainMode == NO_DRAIN) return C2_OK;
    if (mFd >= 0 && mOutStreaming && mCapStreaming && !mSentStop) {
        struct v4l2_encoder_cmd cmd = {};
        cmd.cmd = V4L2_ENC_CMD_STOP;
        xioctl(mFd, VIDIOC_ENCODER_CMD, &cmd);
        mSentStop = true;
    }
    drainOutput(pool, nullptr, true, false);
    if (drainMode == DRAIN_COMPONENT_WITH_EOS) {
        stopAndUnmap();
    }
    return C2_OK;
}

void C2VenusEnc::process(const std::unique_ptr<C2Work> &work,
                         const std::shared_ptr<C2BlockPool> &pool) {
    work->result = C2_OK;
    work->workletsProcessed = 0;

    if (mSignalledError) {
        work->result = C2_CORRUPTED;
        work->workletsProcessed = 1;
        return;
    }

    const bool eos = (work->input.flags & C2FrameData::FLAG_END_OF_STREAM) != 0;
    const uint64_t frameIndex = work->input.ordinal.frameIndex.peekull();
    const uint64_t tsUs = work->input.ordinal.timestamp.peekull();

    if (!work->input.buffers.empty() && work->input.buffers[0]) {
        const auto &inBuf = work->input.buffers[0];
        if (inBuf->data().graphicBlocks().empty()) {
            ALOGW("Input buffer has no graphic blocks");
            work->workletsProcessed = 1;
            work->worklets.front()->output.ordinal = work->input.ordinal;
            work->worklets.front()->output.flags = work->input.flags;
            return;
        }
        const C2ConstGraphicBlock gBlock = inBuf->data().graphicBlocks().front();
        C2GraphicView view = gBlock.map().get();
        if (view.error() != C2_OK) {
            ALOGE("Failed to map input graphic block: %d", view.error());
            work->result = C2_CORRUPTED;
            work->workletsProcessed = 1;
            return;
        }
        uint32_t w = gBlock.width();
        uint32_t h = gBlock.height();
        if (!configureAndStart(w, h)) {
            ALOGE("configureAndStart(%ux%u) failed", w, h);
            mSignalledError = true;
            work->result = C2_CORRUPTED;
            work->workletsProcessed = 1;
            return;
        }

        // Dynamic bitrate & force keyframe handling
        uint32_t br = mIntf->bitrate() ? mIntf->bitrate()->value : kDefaultBitrate;
        if (br != mLastBitrate) {
            mLastBitrate = br;
            setCtrl(V4L2_CID_MPEG_VIDEO_BITRATE, static_cast<int32_t>(br), "BITRATE_DYN");
            setCtrl(V4L2_CID_MPEG_VIDEO_BITRATE_PEAK,
                    static_cast<int32_t>(std::clamp<uint64_t>(static_cast<uint64_t>(br) * 2u, br, kMaxBitrate)),
                    "BITRATE_PEAK_DYN");
        }
        if (mIntf->takeRequestSyncFrame()) {
            setCtrl(V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1, "FORCE_KEY_FRAME");
        }

        int idx = findFreeOutputBuf();
        for (int tries = 0; idx < 0 && tries < 20; ++tries) {
            drainOutput(pool, work, false, false);
            struct pollfd pfd = { .fd = mFd, .events = POLLOUT };
            poll(&pfd, 1, 10);
            idx = findFreeOutputBuf();
        }
        if (idx < 0) {
            ALOGE("No free Venus OUTPUT buffer available");
            work->workletsProcessed = 1;
            work->worklets.front()->output.ordinal = work->input.ordinal;
            work->worklets.front()->output.flags = C2FrameData::FLAG_DROP_FRAME;
            return;
        }

        copyGraphicViewToNv12(view, mWidth, mHeight,
                              static_cast<uint8_t *>(mOutBufs[idx].ptr),
                              mYStride, mYScLines);

        uint32_t bytesUsed = mYStride * mYScLines + mYStride * alignUp((mHeight + 1u) / 2u, 16u);
        if (bytesUsed > mOutBufs[idx].len) bytesUsed = static_cast<uint32_t>(mOutBufs[idx].len);

        struct v4l2_plane pl = {};
        pl.bytesused = bytesUsed;
        pl.length = static_cast<uint32_t>(mOutBufs[idx].len);
        struct v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = static_cast<uint32_t>(idx);
        b.length = 1;
        b.m.planes = &pl;
        b.timestamp.tv_sec = static_cast<time_t>(tsUs / 1000000ULL);
        b.timestamp.tv_usec = static_cast<suseconds_t>(tsUs % 1000000ULL);

        if (xioctl(mFd, VIDIOC_QBUF, &b) < 0) {
            ALOGE("QBUF OUTPUT %d failed: %s", idx, strerror(errno));
            work->result = C2_CORRUPTED;
            work->workletsProcessed = 1;
            return;
        }
        mOutBufs[idx].queued = true;
        mPending.push_back({ frameIndex, tsUs, work->input.flags });
        mInFrameCount++;
    }

    if (eos) {
        if (mFd >= 0 && mOutStreaming && mCapStreaming && !mSentStop) {
            struct v4l2_encoder_cmd cmd = {};
            cmd.cmd = V4L2_ENC_CMD_STOP;
            if (xioctl(mFd, VIDIOC_ENCODER_CMD, &cmd) < 0) {
                ALOGW("V4L2_ENC_CMD_STOP failed: %s", strerror(errno));
            }
            mSentStop = true;
        }
        drainOutput(pool, work, true, true);
        stopAndUnmap();
    } else {
        drainOutput(pool, work, false, false);
        reclaimOutputBufs();
    }
}

} // namespace android
