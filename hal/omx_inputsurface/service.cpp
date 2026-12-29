/*
 * Minimal vendor HIDL IOmx/default service for Gree G0345D (Mainline Android 15).
 *
 * On this LineageOS 22.2 system image, libcodec2_client.so has the aconfig flag
 * android_media_codec_aidl_hal_input_surface() compiled to false, so
 * MediaCodec::CreatePersistentInputSurface() always falls back to
 * android.hardware.media.omx@1.0::IOmx/default -> createInputSurface().
 *
 * This service exposes ONLY IOmx::createInputSurface() backed by the existing
 * vendor/APEX GraphicBufferSource in libstagefright_bufferqueue_helper_novndk.so,
 * delegating encoder calls to the client's BpHwOmxNode (e.g. C2OMXNode in
 * media.swcodec / app process). No OMX codecs are hosted here (listNodes returns
 * empty, allocateNode returns NAME_NOT_FOUND).
 */

#define LOG_TAG "android.hardware.media.omx@1.0-service"

#include <android/log.h>
#include <cutils/native_handle.h>
#include <unistd.h>
#include <utils/Errors.h>
#include <utils/RefBase.h>
#include <utils/StrongPointer.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

using android::RefBase;
using android::sp;
using android::status_t;
using android::wp;

// Forward declarations matching AOSP/LineageOS 22.2 vendor HIDL ABI (libc++ __1).
namespace android {

class GraphicBuffer;

namespace hardware {

struct hidl_handle {
    const native_handle_t* mHandle;
    bool mOwnsHandle;
    hidl_handle();
    hidl_handle(const native_handle_t* handle);
    hidl_handle(const hidl_handle& other);
    ~hidl_handle();
    hidl_handle& operator=(const native_handle_t* handle);
    hidl_handle& operator=(hidl_handle&& other) noexcept;
};
static_assert(sizeof(hidl_handle) == 0x10, "hidl_handle size");

struct hidl_string {
    uint64_t mBuffer; // details::hidl_pointer<const char>
    uint32_t mSize;
    bool mOwnsBuffer;
    hidl_string();
    explicit hidl_string(const char* s);
    ~hidl_string();
};
static_assert(sizeof(hidl_string) == 0x10, "hidl_string size");

template <typename T>
struct hidl_vec {
    T* mBuffer;
    uint32_t mSize;
    bool mOwnsBuffer;
    hidl_vec() : mBuffer(nullptr), mSize(0), mOwnsBuffer(false) {}
    void setToExternal(T* data, size_t size, bool shouldOwn = false) {
        mBuffer = data;
        mSize = static_cast<uint32_t>(size);
        mOwnsBuffer = shouldOwn;
    }
    const T* data() const { return mBuffer; }
    size_t size() const { return mSize; }
};
static_assert(sizeof(hidl_vec<uint8_t>) == 0x10, "hidl_vec size");

template <typename T, size_t N, size_t... Rest>
struct hidl_array {
    T mBuffer[N];
};

struct hidl_memory {
    hidl_handle mHandle;
    uint64_t mSize;
    hidl_string mName;
    hidl_memory() : mHandle(), mSize(0), mName() {}
};
static_assert(sizeof(hidl_memory) == 0x28, "hidl_memory size");

struct hidl_death_recipient;

class Status final {
public:
    int32_t mException = 0;
    int32_t mErrorCode = 0;
    std::string mMessage;
};

namespace details {

class return_status {
public:
    Status mStatus;
    mutable bool mCheckedStatus = false;
    return_status() = default;
    return_status(const return_status& other) : mStatus(other.mStatus), mCheckedStatus(true) {
        other.mCheckedStatus = true;
    }
    return_status(return_status&& other) noexcept
        : mStatus(std::move(other.mStatus)), mCheckedStatus(other.mCheckedStatus) {
        other.mCheckedStatus = true;
    }
    ~return_status();
    return_status& operator=(return_status&& other) noexcept;
    void onValueRetrieval() const;
    bool isOk() const {
        mCheckedStatus = true;
        return mStatus.mException == 0;
    }
};

} // namespace details

template <typename T>
class Return : public details::return_status {
public:
    T mVal{};
    Return() = default;
    Return(T v) : mVal(std::move(v)) {}
    Return(const Return&) = default;
    Return(Return&&) noexcept = default;
    operator T() const {
        onValueRetrieval();
        return mVal;
    }
};

template <>
class Return<void> : public details::return_status {
public:
    Return() = default;
};

inline Return<void> Void() { return Return<void>(); }

void configureRpcThreadpool(size_t maxThreads, bool callerWillJoin);
void joinRpcThreadpool();

namespace graphics::common::V1_0 {
enum class Dataspace : int32_t {};
} // namespace graphics::common::V1_0

namespace graphics::bufferqueue::V1_0 {
struct IGraphicBufferProducer;
} // namespace graphics::bufferqueue::V1_0

namespace media::omx::V1_0 {
struct IOmx;
struct IOmxNode;
struct IOmxObserver;
struct IOmxBufferSource;
struct IGraphicBufferSource;
} // namespace media::omx::V1_0

} // namespace hardware

namespace hidl::base::V1_0 {
struct DebugInfo;

struct IBase : virtual public RefBase {
    virtual bool isRemote() const { return false; }
    virtual hardware::Return<void> interfaceChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_string>&)> _hidl_cb) = 0;
    virtual hardware::Return<void> debug(
        const hardware::hidl_handle& fd,
        const hardware::hidl_vec<hardware::hidl_string>& options) = 0;
    virtual hardware::Return<void> interfaceDescriptor(
        std::function<void(const hardware::hidl_string&)> _hidl_cb) = 0;
    virtual hardware::Return<void> getHashChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_array<uint8_t, 32>>&)> _hidl_cb) = 0;
    virtual hardware::Return<void> setHALInstrumentation() = 0;
    virtual hardware::Return<bool> linkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient, uint64_t cookie) = 0;
    virtual hardware::Return<void> ping() = 0;
    virtual hardware::Return<void> getDebugInfo(
        std::function<void(const DebugInfo&)> _hidl_cb) = 0;
    virtual hardware::Return<void> notifySyspropsChanged() = 0;
    virtual hardware::Return<bool> unlinkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient) = 0;
};
} // namespace hidl::base::V1_0

namespace hardware::graphics::bufferqueue::V1_0 {
struct IGraphicBufferProducer : public hidl::base::V1_0::IBase {};
} // namespace hardware::graphics::bufferqueue::V1_0

namespace hardware::media::omx::V1_0 {

enum class Status : int32_t {
    OK = 0,
    NO_ERROR = 0,
    NAME_NOT_FOUND = -2,
    NO_MEMORY = -12,
    BAD_VALUE = -22,
    INVALID_OPERATION = -38,
    FAILED_TRANSACTION = -2147483646,
    UNKNOWN_ERROR = -2147483647 - 1,
};

static_assert(offsetof(hardware::Return<Status>, mCheckedStatus) == 0x20,
              "Return<Status>::mCheckedStatus offset");
static_assert(offsetof(hardware::Return<Status>, mVal) == 0x24,
              "Return<Status>::mVal offset");

struct IOmxNode : public hidl::base::V1_0::IBase {};

struct ColorAspects {
    uint32_t range;
    uint32_t primaries;
    uint32_t transfer;
    uint32_t matrixCoeffs;
};

struct CodecBuffer {
    enum class Type : int32_t {
        INVALID = 0,
        PRESET = 1,
        SHARED_MEM = 2,
        ANW_BUFFER = 3,
        NATIVE_HANDLE = 4,
    };
    struct AnwBufferAttributes {
        uint32_t width;
        uint32_t height;
        uint32_t stride;
        int32_t format;
        uint32_t usage;
        uint32_t generationNumber;
        uint64_t layerCount;
        uint64_t id;
    };
    static_assert(sizeof(AnwBufferAttributes) == 0x28, "AnwBufferAttributes size");
    Type type;
    uint32_t _pad0;
    union {
        struct { uint32_t rangeOffset; uint32_t rangeLength; } preset;
        AnwBufferAttributes anwBuffer;
    } attr;
    hidl_handle nativeHandle;
    hidl_memory sharedMemory;
};
static_assert(offsetof(CodecBuffer, attr) == 0x08, "CodecBuffer::attr offset");
static_assert(offsetof(CodecBuffer, nativeHandle) == 0x30, "CodecBuffer::nativeHandle offset");
static_assert(offsetof(CodecBuffer, sharedMemory) == 0x40, "CodecBuffer::sharedMemory offset");
static_assert(sizeof(CodecBuffer) == 0x68, "CodecBuffer size");

struct Message {
    enum class Type : uint32_t {
        EVENT = 0,
        EMPTY_BUFFER_DONE = 1,
        FILL_BUFFER_DONE = 2,
        FRAME_RENDERED = 3,
    };
    Type type;
    uint32_t _pad0;
    hidl_handle fence;
    union {
        struct { uint32_t event, data1, data2, data3, data4; } eventData;
        struct { uint32_t buffer; } bufferData;
        struct { uint32_t buffer, rangeOffset, rangeLength, flags; uint64_t timestampUs; } extendedBufferData;
        struct { uint64_t timestampUs; int64_t systemTimeNs; } renderData;
    } data;
};
static_assert(offsetof(Message, fence) == 0x08, "Message::fence offset");
static_assert(offsetof(Message, data) == 0x18, "Message::data offset");
static_assert(sizeof(Message) == 0x30, "Message size");

struct IOmxBufferSource : public hidl::base::V1_0::IBase {
    static const char* descriptor;
    hardware::Return<void> interfaceChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_string>&)> _hidl_cb) override;
    hardware::Return<void> debug(
        const hardware::hidl_handle& fd,
        const hardware::hidl_vec<hardware::hidl_string>& options) override;
    hardware::Return<void> interfaceDescriptor(
        std::function<void(const hardware::hidl_string&)> _hidl_cb) override;
    hardware::Return<void> getHashChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_array<uint8_t, 32>>&)> _hidl_cb) override;
    hardware::Return<void> setHALInstrumentation() override;
    hardware::Return<bool> linkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient, uint64_t cookie) override;
    hardware::Return<void> ping() override;
    hardware::Return<void> getDebugInfo(
        std::function<void(const hidl::base::V1_0::DebugInfo&)> _hidl_cb) override;
    hardware::Return<void> notifySyspropsChanged() override;
    hardware::Return<bool> unlinkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient) override;
    virtual ~IOmxBufferSource() = default;

    virtual hardware::Return<void> onOmxExecuting() = 0;
    virtual hardware::Return<void> onOmxIdle() = 0;
    virtual hardware::Return<void> onOmxLoaded() = 0;
    virtual hardware::Return<void> onInputBufferAdded(uint32_t buffer) = 0;
    virtual hardware::Return<void> onInputBufferEmptied(
        uint32_t buffer, const hardware::hidl_handle& fence) = 0;
};

struct IGraphicBufferSource : public hidl::base::V1_0::IBase {
    static const char* descriptor;
    using getStopTimeOffsetUs_cb = std::function<void(Status, int64_t)>;
    hardware::Return<void> interfaceChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_string>&)> _hidl_cb) override;
    hardware::Return<void> debug(
        const hardware::hidl_handle& fd,
        const hardware::hidl_vec<hardware::hidl_string>& options) override;
    hardware::Return<void> interfaceDescriptor(
        std::function<void(const hardware::hidl_string&)> _hidl_cb) override;
    hardware::Return<void> getHashChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_array<uint8_t, 32>>&)> _hidl_cb) override;
    hardware::Return<void> setHALInstrumentation() override;
    hardware::Return<bool> linkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient, uint64_t cookie) override;
    hardware::Return<void> ping() override;
    hardware::Return<void> getDebugInfo(
        std::function<void(const hidl::base::V1_0::DebugInfo&)> _hidl_cb) override;
    hardware::Return<void> notifySyspropsChanged() override;
    hardware::Return<bool> unlinkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient) override;
    virtual ~IGraphicBufferSource() = default;

    virtual hardware::Return<Status> configure(
        const sp<IOmxNode>& omxNode,
        graphics::common::V1_0::Dataspace dataspace) = 0;
    virtual hardware::Return<Status> setSuspend(bool suspend, int64_t timeUs) = 0;
    virtual hardware::Return<Status> setRepeatPreviousFrameDelayUs(int64_t repeatAfterUs) = 0;
    virtual hardware::Return<Status> setMaxFps(float maxFps) = 0;
    virtual hardware::Return<Status> setTimeLapseConfig(double fps, double captureFps) = 0;
    virtual hardware::Return<Status> setStartTimeUs(int64_t startTimeUs) = 0;
    virtual hardware::Return<Status> setStopTimeUs(int64_t stopTimeUs) = 0;
    virtual hardware::Return<void> getStopTimeOffsetUs(getStopTimeOffsetUs_cb _hidl_cb) = 0;
    virtual hardware::Return<Status> setColorAspects(const ColorAspects& aspects) = 0;
    virtual hardware::Return<Status> setTimeOffsetUs(int64_t timeOffsetUs) = 0;
    virtual hardware::Return<Status> signalEndOfInputStream() = 0;
};

struct IOmx : public hidl::base::V1_0::IBase {
    static const char* descriptor;
    struct ComponentInfo;
    using listNodes_cb = std::function<void(Status, const hardware::hidl_vec<ComponentInfo>&)>;
    using allocateNode_cb = std::function<void(Status, const sp<IOmxNode>&)>;
    using createInputSurface_cb = std::function<void(
        Status,
        const sp<graphics::bufferqueue::V1_0::IGraphicBufferProducer>&,
        const sp<IGraphicBufferSource>&)>;

    hardware::Return<void> interfaceChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_string>&)> _hidl_cb) override;
    hardware::Return<void> debug(
        const hardware::hidl_handle& fd,
        const hardware::hidl_vec<hardware::hidl_string>& options) override;
    hardware::Return<void> interfaceDescriptor(
        std::function<void(const hardware::hidl_string&)> _hidl_cb) override;
    hardware::Return<void> getHashChain(
        std::function<void(const hardware::hidl_vec<hardware::hidl_array<uint8_t, 32>>&)> _hidl_cb) override;
    hardware::Return<void> setHALInstrumentation() override;
    hardware::Return<bool> linkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient, uint64_t cookie) override;
    hardware::Return<void> ping() override;
    hardware::Return<void> getDebugInfo(
        std::function<void(const hidl::base::V1_0::DebugInfo&)> _hidl_cb) override;
    hardware::Return<void> notifySyspropsChanged() override;
    hardware::Return<bool> unlinkToDeath(
        const sp<hardware::hidl_death_recipient>& recipient) override;
    virtual ~IOmx() = default;

    virtual hardware::Return<void> listNodes(listNodes_cb _hidl_cb) = 0;
    virtual hardware::Return<void> allocateNode(
        const hardware::hidl_string& name,
        const sp<IOmxObserver>& observer,
        allocateNode_cb _hidl_cb) = 0;
    virtual hardware::Return<void> createInputSurface(createInputSurface_cb _hidl_cb) = 0;

    status_t registerAsService(const std::string& serviceName = "default");
};

// Minimal interface to invoke BpHwOmxNode vtable slots verified directly in
// android.hardware.media.omx@1.0.so:
//   getParameter    = vptr + 0x78
//   setInputSurface = vptr + 0xb8
//   emptyBuffer     = vptr + 0xe0
//   dispatchMessage = vptr + 0xf0
static inline hardware::Return<void> omxNodeGetParameter(
    IOmxNode* node, uint32_t index,
    const hardware::hidl_vec<uint8_t>& params,
    std::function<void(Status, const hardware::hidl_vec<uint8_t>&)> cb) {
    using Fn = hardware::Return<void> (*)(
        IOmxNode*, uint32_t, const hardware::hidl_vec<uint8_t>&,
        std::function<void(Status, const hardware::hidl_vec<uint8_t>&)>);
    auto* vtbl = *reinterpret_cast<void* const**>(node);
    return reinterpret_cast<Fn>(vtbl[0x78 / 8])(node, index, params, std::move(cb));
}

static inline hardware::Return<Status> omxNodeSetInputSurface(
    IOmxNode* node, const sp<IOmxBufferSource>& surface) {
    using Fn = hardware::Return<Status> (*)(IOmxNode*, const sp<IOmxBufferSource>&);
    auto* vtbl = *reinterpret_cast<void* const**>(node);
    return reinterpret_cast<Fn>(vtbl[0xb8 / 8])(node, surface);
}

static inline hardware::Return<Status> omxNodeEmptyBuffer(
    IOmxNode* node, uint32_t bufferId, const CodecBuffer& buf,
    uint32_t flags, uint64_t timestampUs, const hardware::hidl_handle& fence) {
    using Fn = hardware::Return<Status> (*)(
        IOmxNode*, uint32_t, const CodecBuffer&, uint32_t, uint64_t,
        const hardware::hidl_handle&);
    auto* vtbl = *reinterpret_cast<void* const**>(node);
    return reinterpret_cast<Fn>(vtbl[0xe0 / 8])(node, bufferId, buf, flags, timestampUs, fence);
}

static inline hardware::Return<Status> omxNodeDispatchMessage(
    IOmxNode* node, const Message& msg) {
    using Fn = hardware::Return<Status> (*)(IOmxNode*, const Message&);
    auto* vtbl = *reinterpret_cast<void* const**>(node);
    return reinterpret_cast<Fn>(vtbl[0xf0 / 8])(node, msg);
}

} // namespace hardware::media::omx::V1_0

// Exact ABI of ComponentWrapper in libstagefright_bufferqueue_helper_novndk.so
struct ComponentWrapper : public RefBase {
    virtual status_t submitBuffer(
        int32_t bufferId, const sp<GraphicBuffer>& buffer,
        int64_t timestamp, int fenceFd) = 0;
    virtual status_t submitEos(int32_t bufferId) = 0;
    virtual void dispatchDataSpaceChanged(
        int32_t dataSpace, int32_t aspects, int32_t pixelFormat) = 0;
};

// Exact ABI of GraphicBufferSource in libstagefright_bufferqueue_helper_novndk.so
// sizeof(GraphicBufferSource) == 0x1b8 (440 bytes), mInitCheck at +0x40.
struct GraphicBufferSource : public RefBase {
    GraphicBufferSource();
    ~GraphicBufferSource() override;
    status_t configure(
        const sp<ComponentWrapper>& component, int32_t dataSpace,
        int32_t bufferCount, uint32_t frameWidth, uint32_t frameHeight,
        uint64_t consumerUsage);
    status_t start();
    status_t stop();
    status_t release();
    status_t setSuspend(bool suspend, int64_t timeUs);
    status_t setRepeatPreviousFrameDelayUs(int64_t repeatAfterUs);
    status_t setMaxFps(float maxFps);
    status_t setTimeLapseConfig(double fps, double captureFps);
    status_t setStartTimeUs(int64_t startTimeUs);
    status_t setStopTimeUs(int64_t stopTimeUs);
    status_t getStopTimeOffsetUs(int64_t* stopTimeOffsetUs);
    status_t setColorAspects(int32_t aspects);
    status_t setTimeOffsetUs(int64_t timeOffsetUs);
    status_t signalEndOfInputStream();
    status_t onInputBufferAdded(int32_t bufferId);
    status_t onInputBufferEmptied(int32_t bufferId, int fenceFd);
    sp<hardware::graphics::bufferqueue::V1_0::IGraphicBufferProducer>
        getHGraphicBufferProducer_V1_0() const;

    status_t initCheck() const {
        return *reinterpret_cast<const int32_t*>(
            reinterpret_cast<const uint8_t*>(this) + 0x40);
    }
    RefBase* asRefBase() { return reinterpret_cast<RefBase*>(this); }
};

} // namespace android

namespace {

using namespace android::hardware;
using namespace android::hardware::media::omx::V1_0;
using android::hardware::media::omx::V1_0::Status;
using android::ComponentWrapper;
using android::GraphicBuffer;
using android::GraphicBufferSource;
using android::hardware::graphics::bufferqueue::V1_0::IGraphicBufferProducer;
using android::hardware::graphics::common::V1_0::Dataspace;

constexpr uint32_t kOMX_IndexParamPortDefinition = 0x02000001u;
constexpr uint32_t kOMX_IndexParamConsumerUsageBits = 0x6f800004u;
constexpr uint32_t kOMX_IndexParamConsumerUsageBits64 = 0x6f800005u;
constexpr uint32_t kOMX_BUFFERFLAG_EOS = 0x00000001u;
constexpr uint32_t kOMX_BUFFERFLAG_ENDOFFRAME = 0x00000010u;
constexpr uint32_t kOMX_EventDataSpaceChanged = 0x7f000001u; // OMX_EventVendorStartUnused + 1

// Matches OMX_PARAM_PORTDEFINITIONTYPE (96 bytes on LP64 with OMX_ANDROID_COMPILE_AS_32BIT_ON_64BIT_PLATFORMS)
struct OmxPortDef {
    uint32_t nSize;
    uint32_t nVersion;
    uint32_t nPortIndex;
    uint32_t eDir;
    uint32_t nBufferCountActual;
    uint32_t nBufferCountMin;
    uint32_t nBufferSize;
    uint32_t bEnabled;
    uint32_t bPopulated;
    uint32_t eDomain;
    // format.video (starts at offset 0x28):
    uint32_t pMIMEType; // OMX_ANDROID_COMPILE_AS_32BIT_ON_64BIT_PLATFORMS: 32-bit slot
    uint32_t pNativeRender;
    uint32_t nFrameWidth;
    uint32_t nFrameHeight;
    int32_t  nStride;
    uint32_t nSliceHeight;
    uint32_t nBitrate;
    uint32_t xFramerate;
    uint32_t bFlagErrorConcealment;
    uint32_t eCompressionFormat;
    uint32_t eColorFormat;
    uint32_t pNativeWindow;
    uint32_t bBuffersContiguous;
    uint32_t nBufferAlignment;
};
static_assert(sizeof(OmxPortDef) == 0x60, "OMX_PARAM_PORTDEFINITIONTYPE must be 96 bytes");

static inline Status toOmxStatus(status_t err) {
    return static_cast<Status>(err);
}

static inline native_handle_t* makeFenceHandle(int fd) {
    if (fd < 0) {
        return native_handle_create(0, 0);
    }
    native_handle_t* nh = native_handle_create(1, 0);
    if (nh) nh->data[0] = fd;
    return nh;
}

static inline int readFenceFd(const hidl_handle& h) {
    if (h.mHandle && h.mHandle->numFds >= 1) {
        return h.mHandle->data[0];
    }
    return -1;
}

static inline uint32_t toCompactColorAspects(const ColorAspects& t) {
    return (t.range << 24) | (t.primaries << 16) | (t.matrixCoeffs << 8) | t.transfer;
}

// Wrap android::GraphicBuffer fields (verified in libstagefright_bufferqueue_helper_novndk.so
// conversion::wrapAs(AnwBuffer*, GraphicBuffer const&) at 0x40b14..0x40bb0)
static void fillCodecBuffer(CodecBuffer* cb, const sp<GraphicBuffer>& gb) {
    cb->type = CodecBuffer::Type::ANW_BUFFER;
    cb->_pad0 = 0;
    memset(&cb->attr, 0, sizeof(cb->attr));
    if (!gb.get()) {
        cb->attr.anwBuffer.format = 1;
        return;
    }
    const auto* base = reinterpret_cast<const uint8_t*>(gb.get());
    uint32_t width = *reinterpret_cast<const uint32_t*>(base + 0x48);
    uint32_t height = *reinterpret_cast<const uint32_t*>(base + 0x4c);
    uint32_t stride = *reinterpret_cast<const uint32_t*>(base + 0x50);
    int32_t format = *reinterpret_cast<const int32_t*>(base + 0x54);
    uint32_t layerCount = *reinterpret_cast<const uint32_t*>(base + 0x60);
    const native_handle_t* handle = *reinterpret_cast<const native_handle_t* const*>(base + 0x70);
    // Verified directly in libstagefright_bufferqueue_helper_novndk.so
    // conversion::wrapAs(AnwBuffer*, GraphicBuffer const&) at 0x40b14..0x40bac:
    //   usage (+0x78), id (+0xd8), generationNumber (+0xe4).
    uint64_t usage = *reinterpret_cast<const uint64_t*>(base + 0x78);
    uint64_t id = *reinterpret_cast<const uint64_t*>(base + 0xd8);
    uint32_t generationNumber = *reinterpret_cast<const uint32_t*>(base + 0xe4);
    cb->attr.anwBuffer.width = width;
    cb->attr.anwBuffer.height = height;
    cb->attr.anwBuffer.stride = stride;
    cb->attr.anwBuffer.format = format;
    cb->attr.anwBuffer.usage = static_cast<uint32_t>(usage & 0xffffffffu);
    cb->attr.anwBuffer.generationNumber = generationNumber;
    cb->attr.anwBuffer.layerCount = layerCount;
    cb->attr.anwBuffer.id = id;
    cb->nativeHandle = handle; // non-owning wrap
}

// Allocate & construct GraphicBufferSource with exact 0x1b8 zeroed storage.
static sp<GraphicBufferSource> createGraphicBufferSource() {
    void* mem = ::operator new(0x1b8);
    memset(mem, 0, 0x1b8);
    auto* gbs = new (mem) GraphicBufferSource();
    return sp<GraphicBufferSource>(gbs);
}

struct RemoteComponentWrapper : public ComponentWrapper {
    sp<IOmxNode> mOmxNode;
    explicit RemoteComponentWrapper(const sp<IOmxNode>& node) : mOmxNode(node) {}

    status_t submitBuffer(int32_t bufferId, const sp<GraphicBuffer>& buffer,
                          int64_t timestamp, int fenceFd) override {
        CodecBuffer cb;
        fillCodecBuffer(&cb, buffer);
        native_handle_t* nh = makeFenceHandle(fenceFd);
        hidl_handle fence(nh);
        auto ret = omxNodeEmptyBuffer(
            mOmxNode.get(),
            static_cast<uint32_t>(bufferId),
            cb,
            kOMX_BUFFERFLAG_ENDOFFRAME,
            static_cast<uint64_t>(timestamp),
            fence);
        bool ok = ret.isOk();
        int32_t val = ok ? static_cast<int32_t>(static_cast<Status>(ret)) : -32;
        if (!ok || val != 0) {
            ALOGE("submitBuffer FAIL: ok=%d exc=%d err=%d msg=%s val=%d id=%d %ux%u s=%u fmt=%d usage=0x%x gen=%u layers=%llu id64=%llu nh=%p fds=%d fence=%d",
                  ok, ret.mStatus.mException, ret.mStatus.mErrorCode,
                  ret.mStatus.mMessage.c_str(), val, bufferId,
                  cb.attr.anwBuffer.width, cb.attr.anwBuffer.height,
                  cb.attr.anwBuffer.stride, cb.attr.anwBuffer.format,
                  cb.attr.anwBuffer.usage, cb.attr.anwBuffer.generationNumber,
                  static_cast<unsigned long long>(cb.attr.anwBuffer.layerCount),
                  static_cast<unsigned long long>(cb.attr.anwBuffer.id),
                  cb.nativeHandle.mHandle,
                  cb.nativeHandle.mHandle ? cb.nativeHandle.mHandle->numFds : -1,
                  fenceFd);
        } else {
            static bool loggedFirstOk = false;
            if (!loggedFirstOk) {
                loggedFirstOk = true;
                ALOGI("submitBuffer FIRST OK: id=%d %ux%u s=%u fmt=%d usage=0x%x gen=%u layers=%llu id64=%llu ts=%lld fence=%d",
                      bufferId, cb.attr.anwBuffer.width, cb.attr.anwBuffer.height,
                      cb.attr.anwBuffer.stride, cb.attr.anwBuffer.format,
                      cb.attr.anwBuffer.usage, cb.attr.anwBuffer.generationNumber,
                      static_cast<unsigned long long>(cb.attr.anwBuffer.layerCount),
                      static_cast<unsigned long long>(cb.attr.anwBuffer.id),
                      static_cast<long long>(timestamp), fenceFd);
            }
        }
        status_t err = static_cast<status_t>(val);
        if (nh) {
            native_handle_close(nh);
            native_handle_delete(nh);
        }
        return err;
    }

    status_t submitEos(int32_t bufferId) override {
        CodecBuffer cb;
        cb.type = CodecBuffer::Type::PRESET;
        cb._pad0 = 0;
        memset(&cb.attr, 0, sizeof(cb.attr));
        native_handle_t* nh = native_handle_create(0, 0);
        hidl_handle fence(nh);
        auto ret = omxNodeEmptyBuffer(
            mOmxNode.get(),
            static_cast<uint32_t>(bufferId),
            cb,
            kOMX_BUFFERFLAG_ENDOFFRAME | kOMX_BUFFERFLAG_EOS,
            0,
            fence);
        bool ok = ret.isOk();
        int32_t val = ok ? static_cast<int32_t>(static_cast<Status>(ret)) : -32;
        if (!ok || val != 0) {
            ALOGE("submitEos FAIL: ok=%d exc=%d err=%d msg=%s val=%d id=%d",
                  ok, ret.mStatus.mException, ret.mStatus.mErrorCode,
                  ret.mStatus.mMessage.c_str(), val, bufferId);
        }
        status_t err = static_cast<status_t>(val);
        if (nh) native_handle_delete(nh);
        return err;
    }

    void dispatchDataSpaceChanged(int32_t dataSpace, int32_t aspects, int32_t pixelFormat) override {
        Message msg;
        msg.type = Message::Type::EVENT;
        msg._pad0 = 0;
        memset(&msg.data, 0, sizeof(msg.data));
        native_handle_t* nh = native_handle_create(0, 0);
        msg.fence = nh;
        msg.data.eventData.event = kOMX_EventDataSpaceChanged;
        msg.data.eventData.data1 = static_cast<uint32_t>(dataSpace);
        msg.data.eventData.data2 = static_cast<uint32_t>(aspects);
        msg.data.eventData.data3 = static_cast<uint32_t>(pixelFormat);
        auto ret = omxNodeDispatchMessage(mOmxNode.get(), msg);
        if (!ret.isOk()) {
            ALOGE("dispatchDataSpaceChanged failed");
        }
        if (nh) native_handle_delete(nh);
    }
};

struct TWOmxBufferSourceImpl : public IOmxBufferSource {
    sp<GraphicBufferSource> mSource;
    explicit TWOmxBufferSourceImpl(const sp<GraphicBufferSource>& src) : mSource(src) {}

    Return<void> onOmxExecuting() override {
        ALOGI("onOmxExecuting");
        mSource->start();
        return Void();
    }
    Return<void> onOmxIdle() override {
        ALOGI("onOmxIdle");
        mSource->stop();
        return Void();
    }
    Return<void> onOmxLoaded() override {
        ALOGI("onOmxLoaded");
        mSource->release();
        return Void();
    }
    Return<void> onInputBufferAdded(uint32_t bufferId) override {
        if (bufferId == 0) {
            ALOGI("onInputBufferAdded(0) (subsequent ids suppressed)");
        }
        mSource->onInputBufferAdded(static_cast<int32_t>(bufferId));
        return Void();
    }
    Return<void> onInputBufferEmptied(uint32_t bufferId, const hidl_handle& fence) override {
        int fd = readFenceFd(fence);
        mSource->onInputBufferEmptied(static_cast<int32_t>(bufferId), fd >= 0 ? dup(fd) : -1);
        return Void();
    }
};

struct TWGraphicBufferSourceImpl : public IGraphicBufferSource {
    sp<GraphicBufferSource> mBase;
    sp<IOmxBufferSource> mOmxBufferSource;

    explicit TWGraphicBufferSourceImpl(const sp<GraphicBufferSource>& base)
        : mBase(base), mOmxBufferSource(new TWOmxBufferSourceImpl(base)) {}

    Return<Status> configure(const sp<IOmxNode>& omxNode, Dataspace dataspace) override {
        if (!omxNode.get()) {
            return Status::BAD_VALUE;
        }
        auto err = omxNodeSetInputSurface(omxNode.get(), mOmxBufferSource);
        if (!err.isOk()) {
            ALOGE("setInputSurface transport error");
            return Status::FAILED_TRANSACTION;
        }
        Status st = static_cast<Status>(err);
        if (st != Status::OK) {
            ALOGE("setInputSurface returned %d", static_cast<int>(st));
            return st;
        }

        // Query 64-bit then 32-bit consumer usage bits
        uint64_t consumerUsage = 0;
        status_t fnStatus = -1;
        uint8_t* dst = reinterpret_cast<uint8_t*>(&consumerUsage);
        auto cb = [&fnStatus, &dst](Status s, const hidl_vec<uint8_t>& out) {
            fnStatus = static_cast<status_t>(s);
            if (out.data() && out.size() > 0) {
                memcpy(dst, out.data(), out.size());
            }
        };

        hidl_vec<uint8_t> inVec;
        inVec.setToExternal(reinterpret_cast<uint8_t*>(&consumerUsage), sizeof(consumerUsage));
        auto tr = omxNodeGetParameter(omxNode.get(), kOMX_IndexParamConsumerUsageBits64, inVec, cb);
        if (!tr.isOk()) return Status::FAILED_TRANSACTION;
        if (fnStatus != 0) {
            uint32_t usage32 = 0;
            dst = reinterpret_cast<uint8_t*>(&usage32);
            inVec.setToExternal(reinterpret_cast<uint8_t*>(&usage32), sizeof(usage32));
            tr = omxNodeGetParameter(omxNode.get(), kOMX_IndexParamConsumerUsageBits, inVec, cb);
            if (!tr.isOk()) return Status::FAILED_TRANSACTION;
            consumerUsage = (fnStatus == 0) ? usage32 : 0;
        }

        OmxPortDef def;
        memset(&def, 0, sizeof(def));
        def.nSize = sizeof(def);
        def.nVersion = 0x00000101u; // OMX 1.1
        def.nPortIndex = 0;         // input port
        dst = reinterpret_cast<uint8_t*>(&def);
        inVec.setToExternal(reinterpret_cast<uint8_t*>(&def), sizeof(def));
        tr = omxNodeGetParameter(omxNode.get(), kOMX_IndexParamPortDefinition, inVec, cb);
        if (!tr.isOk()) return Status::FAILED_TRANSACTION;
        if (fnStatus != 0) {
            ALOGE("getParameter(PortDefinition) failed: %d", fnStatus);
            return toOmxStatus(fnStatus);
        }

        ALOGI("configure: %ux%u buffers=%u usage=0x%llx dataspace=%d",
              def.nFrameWidth, def.nFrameHeight, def.nBufferCountActual,
              static_cast<unsigned long long>(consumerUsage),
              static_cast<int>(dataspace));

        status_t res = mBase->configure(
            new RemoteComponentWrapper(omxNode),
            static_cast<int32_t>(dataspace),
            static_cast<int32_t>(def.nBufferCountActual),
            def.nFrameWidth,
            def.nFrameHeight,
            consumerUsage);
        return toOmxStatus(res);
    }

    Return<Status> setSuspend(bool suspend, int64_t timeUs) override {
        return toOmxStatus(mBase->setSuspend(suspend, timeUs));
    }
    Return<Status> setRepeatPreviousFrameDelayUs(int64_t repeatAfterUs) override {
        return toOmxStatus(mBase->setRepeatPreviousFrameDelayUs(repeatAfterUs));
    }
    Return<Status> setMaxFps(float maxFps) override {
        return toOmxStatus(mBase->setMaxFps(maxFps));
    }
    Return<Status> setTimeLapseConfig(double fps, double captureFps) override {
        return toOmxStatus(mBase->setTimeLapseConfig(fps, captureFps));
    }
    Return<Status> setStartTimeUs(int64_t startTimeUs) override {
        return toOmxStatus(mBase->setStartTimeUs(startTimeUs));
    }
    Return<Status> setStopTimeUs(int64_t stopTimeUs) override {
        return toOmxStatus(mBase->setStopTimeUs(stopTimeUs));
    }
    Return<void> getStopTimeOffsetUs(getStopTimeOffsetUs_cb _hidl_cb) override {
        int64_t offset = 0;
        status_t st = mBase->getStopTimeOffsetUs(&offset);
        _hidl_cb(toOmxStatus(st), offset);
        return Void();
    }
    Return<Status> setColorAspects(const ColorAspects& aspects) override {
        return toOmxStatus(mBase->setColorAspects(static_cast<int32_t>(toCompactColorAspects(aspects))));
    }
    Return<Status> setTimeOffsetUs(int64_t timeOffsetUs) override {
        return toOmxStatus(mBase->setTimeOffsetUs(timeOffsetUs));
    }
    Return<Status> signalEndOfInputStream() override {
        return toOmxStatus(mBase->signalEndOfInputStream());
    }
};

struct OmxInputSurfaceService : public IOmx {
    Return<void> listNodes(listNodes_cb _hidl_cb) override {
        hidl_vec<ComponentInfo> empty;
        _hidl_cb(Status::OK, empty);
        return Void();
    }

    Return<void> allocateNode(const hidl_string&, const sp<IOmxObserver>&,
                              allocateNode_cb _hidl_cb) override {
        sp<IOmxNode> nullNode;
        _hidl_cb(Status::NAME_NOT_FOUND, nullNode);
        return Void();
    }

    Return<void> createInputSurface(createInputSurface_cb _hidl_cb) override {
        sp<GraphicBufferSource> gbs = createGraphicBufferSource();
        status_t err = gbs->initCheck();
        if (err != 0) {
            ALOGE("GraphicBufferSource initCheck failed: %d", err);
            sp<IGraphicBufferProducer> nullP;
            sp<IGraphicBufferSource> nullS;
            _hidl_cb(toOmxStatus(err), nullP, nullS);
            return Void();
        }
        sp<IGraphicBufferProducer> producer = gbs->getHGraphicBufferProducer_V1_0();
        sp<IGraphicBufferSource> source = new TWGraphicBufferSourceImpl(gbs);
        ALOGI("createInputSurface OK (producer=%p source=%p)", producer.get(), source.get());
        _hidl_cb(Status::OK, producer, source);
        return Void();
    }
};

} // namespace

int main() {
    ALOGI("Starting minimal android.hardware.media.omx@1.0-service (InputSurface provider)...");
    android::hardware::configureRpcThreadpool(4, true);

    sp<IOmx> service = new OmxInputSurfaceService();
    status_t st = service->registerAsService("default");
    if (st != 0) {
        ALOGE("IOmx::registerAsService(default) failed: %d", st);
        return 1;
    }

    ALOGI("Registered android.hardware.media.omx@1.0::IOmx/default successfully!");
    android::hardware::joinRpcThreadpool();
    return 0;
}
