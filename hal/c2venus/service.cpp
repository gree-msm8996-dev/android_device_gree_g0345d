#define LOG_TAG "android.hardware.media.c2-service.venus"

#include "C2VenusDec.h"

#include <C2Component.h>
#include <C2PlatformSupport.h>
#include <android/binder_interface_utils.h>
#include <log/log.h>

// Vendor/platform libbinder_ndk entry points (not exposed in public NDK headers).
extern "C" {
void ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder *binder, const char *instance);
}

#include <signal.h>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <list>
#include <mutex>
#include <vector>

static_assert(sizeof(ndk::SharedRefBase) <= 0x50, "SharedRefBase exceeds BnComponentStore layout");

namespace android {
std::shared_ptr<C2ComponentStore> CreateVenusComponentStore();
}

// Forward-call libcodec2_aidl.so's ComponentStore constructor/destructor without needing
// generated AIDL headers. Verified via llvm-objdump on device libcodec2_aidl.so:
//   ComponentStore inherits BnComponentStore (0x50 bytes, starting with ndk::SharedRefBase).
extern "C" void _ZN4aidl7android8hardware5media2c25utils14ComponentStoreC1ERKNSt3__110shared_ptrI16C2ComponentStoreEE(
        void *self, const std::shared_ptr<C2ComponentStore> &store);
extern "C" void _ZN4aidl7android8hardware5media2c25utils14ComponentStoreD1Ev(void *self);

// ---- Self-test listener ----
struct TestListener : public C2Component::Listener {
    std::mutex mu;
    std::condition_variable cv;
    int gotFrames = 0;
    bool gotEos = false;
    bool ok = false;

    void onWorkDone_nb(std::weak_ptr<C2Component>,
                       std::list<std::unique_ptr<C2Work>> workItems) override {
        for (auto &w : workItems) {
            if (w->worklets.empty()) continue;
            auto &out = w->worklets.front()->output;
            if (!out.buffers.empty() && out.buffers[0]) {
                auto gb = out.buffers[0]->data().graphicBlocks();
                if (!gb.empty()) {
                    C2GraphicView v = gb.front().map().get();
                    if (v.error() == C2_OK) {
                        const auto &lay = v.layout();
                        const uint8_t *y = v.data()[C2PlanarLayout::PLANE_Y];
                        const uint8_t *u = v.data()[C2PlanarLayout::PLANE_U];
                        const uint8_t *vpl = v.data()[C2PlanarLayout::PLANE_V];
                        uint8_t yl = y[64 * lay.planes[0].rowInc + 32];
                        uint8_t ul = u[32 * lay.planes[1].rowInc + 16 * lay.planes[1].colInc];
                        uint8_t vl = vpl[32 * lay.planes[2].rowInc + 16 * lay.planes[2].colInc];
                        uint8_t yr = y[64 * lay.planes[0].rowInc + 96];
                        uint8_t ur = u[32 * lay.planes[1].rowInc + 48 * lay.planes[1].colInc];
                        uint8_t vr = vpl[32 * lay.planes[2].rowInc + 48 * lay.planes[2].colInc];
                        printf("SELF-TEST FRAME %d (%ux%u): LEFT=(%u,%u,%u) RIGHT=(%u,%u,%u)\n",
                               gotFrames, v.width(), v.height(), yl, ul, vl, yr, ur, vr);
                        if (abs((int)yl - 81) <= 2 && abs((int)ul - 90) <= 2 && abs((int)vl - 240) <= 2 &&
                            abs((int)yr - 145) <= 2 && abs((int)ur - 54) <= 2 && abs((int)vr - 34) <= 2) {
                            ok = true;
                        }
                        std::lock_guard<std::mutex> lk(mu);
                        gotFrames++;
                        cv.notify_all();
                    }
                }
            }
            if (out.flags & C2FrameData::FLAG_END_OF_STREAM) {
                std::lock_guard<std::mutex> lk(mu);
                gotEos = true;
                cv.notify_all();
            }
        }
    }
    void onTripped_nb(std::weak_ptr<C2Component>,
                      std::vector<std::shared_ptr<C2SettingResult>>) override {}
    void onError_nb(std::weak_ptr<C2Component>, uint32_t err) override {
        printf("SELF-TEST ERROR: %u\n", err);
    }
};

static int runSelfTest(const char *path) {
    printf("=== c2venus --self-test %s ===\n", path);
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        printf("ERROR: cannot open %s\n", path);
        return 1;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(ifs)), {});
    printf("Loaded %zu bytes\n", data.size());

    auto store = android::CreateVenusComponentStore();
    auto traits = store->listComponents();
    printf("Registered %zu Venus Codec2 components:\n", traits.size());
    for (const auto &t : traits) {
        printf("  %s (%s) rank=%u\n", t->name.c_str(), t->mediaType.c_str(), t->rank);
    }

    std::shared_ptr<C2Component> comp;
    if (store->createComponent("c2.v4l2.avc.decoder", &comp) != C2_OK || !comp) {
        printf("ERROR: createComponent failed\n");
        return 2;
    }
    auto listener = std::make_shared<TestListener>();
    if (comp->setListener_vb(listener, C2_MAY_BLOCK) != C2_OK) {
        printf("ERROR: setListener failed\n");
        return 3;
    }
    if (comp->start() != C2_OK) {
        printf("ERROR: start failed\n");
        return 4;
    }

    std::shared_ptr<C2BlockPool> linPool;
    if (android::CreateCodec2BlockPool(C2BlockPool::BASIC_LINEAR, comp, &linPool) != C2_OK || !linPool) {
        printf("ERROR: CreateCodec2BlockPool(BASIC_LINEAR) failed\n");
        return 5;
    }

    // Split on SPS (00 00 00 01 67)
    std::vector<size_t> starts;
    for (size_t i = 0; i + 5 <= data.size(); i++) {
        if (data[i] == 0 && data[i+1] == 0 && data[i+2] == 0 && data[i+3] == 1 && (data[i+4] & 0x1f) == 7) {
            starts.push_back(i);
        }
    }
    printf("Split into %zu access units\n", starts.size());

    uint64_t idx = 0;
    for (size_t a = 0; a < starts.size(); a++) {
        size_t s = starts[a];
        size_t e = (a + 1 < starts.size()) ? starts[a + 1] : data.size();
        std::shared_ptr<C2LinearBlock> blk;
        if (linPool->fetchLinearBlock(e - s, {C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE}, &blk) != C2_OK) {
            printf("ERROR: fetchLinearBlock failed\n");
            return 5;
        }
        auto wv = blk->map().get();
        memcpy(wv.data(), data.data() + s, e - s);
        auto buf = C2Buffer::CreateLinearBuffer(blk->share(0, e - s, C2Fence()));

        auto w = std::make_unique<C2Work>();
        w->input.ordinal.frameIndex = ++idx;
        w->input.ordinal.timestamp = idx * 33333;
        w->input.flags = (a + 1 == starts.size()) ? C2FrameData::FLAG_END_OF_STREAM
                                                  : static_cast<C2FrameData::flags_t>(0);
        w->input.buffers.push_back(buf);
        w->worklets.emplace_back(new C2Worklet);
        std::list<std::unique_ptr<C2Work>> items;
        items.push_back(std::move(w));
        comp->queue_nb(&items);
    }

    {
        std::unique_lock<std::mutex> lk(listener->mu);
        listener->cv.wait_for(lk, std::chrono::seconds(5), [&]() {
            return listener->gotFrames > 0 && listener->gotEos;
        });
    }

    comp->stop();
    comp->release();
    printf("SELF-TEST RESULT: %s (frames=%d eos=%d)\n",
           listener->ok ? "PASS" : "FAIL", listener->gotFrames, listener->gotEos);
    return listener->ok ? 0 : 6;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        const char *path = (argc >= 3) ? argv[2] : "/data/local/tmp/test_128x128.h264";
        return runSelfTest(path);
    }

    ALOGI("android.hardware.media.c2-service.venus starting...");
    signal(SIGPIPE, SIG_IGN);
    ABinderProcess_setThreadPoolMaxThreadCount(8);
    ABinderProcess_startThreadPool();

    auto venusStore = android::CreateVenusComponentStore();
    android::SetPreferredCodec2ComponentStore(venusStore);

    // Construct aidl::android::hardware::media::c2::utils::ComponentStore in an over-sized
    // aligned buffer via libcodec2_aidl.so's exported ctor (zero generated AIDL header needed).
    void *rawStore = nullptr;
    if (posix_memalign(&rawStore, 16, 0x1000) != 0 || !rawStore) {
        ALOGE("Failed to allocate ComponentStore");
        return 1;
    }
    memset(rawStore, 0, 0x1000);
    _ZN4aidl7android8hardware5media2c25utils14ComponentStoreC1ERKNSt3__110shared_ptrI16C2ComponentStoreEE(
            rawStore, venusStore);

    auto *base = reinterpret_cast<ndk::SharedRefBase *>(rawStore);
    std::shared_ptr<ndk::SharedRefBase> keepAlive = base->ref();
    ndk::SpAIBinder binder = reinterpret_cast<ndk::ICInterface *>(rawStore)->asBinder();

    const char *instance = "android.hardware.media.c2.IComponentStore/default";
    binder_status_t status = AServiceManager_addService(binder.get(), instance);
    if (status != STATUS_OK) {
        ALOGE("AServiceManager_addService(%s) failed: %d", instance, status);
        return 2;
    }
    ALOGI("Registered %s successfully!", instance);

    ABinderProcess_joinThreadPool();
    return 0;
}
