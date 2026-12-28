#include <aidl/android/hardware/vibrator/BnVibrator.h>
#include <aidl/android/hardware/vibrator/IVibratorCallback.h>
#include <android/binder_interface_utils.h>
#include <android/log.h>

extern "C" {
void ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_startThreadPool(void);
void ABinderProcess_joinThreadPool(void);
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define LOG_TAG "VibratorG0345D"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace aidl::android::hardware::vibrator {

using ndk::ScopedAStatus;

namespace {

constexpr const char* kSysfsDuration = "/sys/class/leds/vibrator/duration";
constexpr const char* kSysfsActivate = "/sys/class/leds/vibrator/activate";

bool writeSysfsInt(const char* path, int val) {
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        ALOGW("Failed to open %s", path);
        return false;
    }
    ofs << val << "\n";
    ofs.flush();
    return ofs.good();
}

}  // namespace

class VibratorG0345D : public BnVibrator {
public:
    VibratorG0345D() {
        worker_ = std::thread([this]() { callbackLoop(); });
    }

    ~VibratorG0345D() override {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stopWorker_ = true;
            gen_++;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    ScopedAStatus getCapabilities(int32_t* _aidl_return) override {
        *_aidl_return = IVibrator::CAP_ON_CALLBACK |
                        IVibrator::CAP_PERFORM_CALLBACK;
        return ScopedAStatus::ok();
    }

    ScopedAStatus off() override {
        {
            std::lock_guard<std::mutex> lk(mu_);
            gen_++;
            pending_.clear();
        }
        cv_.notify_all();
        writeSysfsInt(kSysfsActivate, 0);
        return ScopedAStatus::ok();
    }

    ScopedAStatus on(int32_t timeoutMs,
                     const std::shared_ptr<IVibratorCallback>& callback) override {
        if (timeoutMs <= 0) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        writeSysfsInt(kSysfsDuration, timeoutMs);
        if (!writeSysfsInt(kSysfsActivate, 1)) {
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        if (callback) {
            scheduleComplete(timeoutMs, callback);
        } else {
            std::lock_guard<std::mutex> lk(mu_);
            gen_++;
            pending_.clear();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus perform(Effect effect, EffectStrength /*strength*/,
                          const std::shared_ptr<IVibratorCallback>& callback,
                          int32_t* _aidl_return) override {
        int32_t ms = 0;
        bool doubleClick = false;
        switch (effect) {
            case Effect::CLICK:        ms = 25; break;
            case Effect::DOUBLE_CLICK: ms = 120; doubleClick = true; break;
            case Effect::TICK:         ms = 15; break;
            case Effect::THUD:         ms = 35; break;
            case Effect::POP:          ms = 20; break;
            case Effect::HEAVY_CLICK:  ms = 40; break;
            case Effect::TEXTURE_TICK: ms = 12; break;
            default:
                return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }

        *_aidl_return = ms;

        if (!doubleClick) {
            writeSysfsInt(kSysfsDuration, ms);
            writeSysfsInt(kSysfsActivate, 1);
            if (callback) scheduleComplete(ms, callback);
        } else {
            scheduleDoubleClick(callback);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getSupportedEffects(std::vector<Effect>* _aidl_return) override {
        *_aidl_return = {
            Effect::CLICK,
            Effect::DOUBLE_CLICK,
            Effect::TICK,
            Effect::THUD,
            Effect::POP,
            Effect::HEAVY_CLICK,
            Effect::TEXTURE_TICK,
        };
        return ScopedAStatus::ok();
    }

    ScopedAStatus setAmplitude(float /*amplitude*/) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus setExternalControl(bool) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getCompositionDelayMax(int32_t* _aidl_return) override {
        *_aidl_return = 0;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getCompositionSizeMax(int32_t* _aidl_return) override {
        *_aidl_return = 0;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getSupportedPrimitives(std::vector<CompositePrimitive>* _aidl_return) override {
        _aidl_return->clear();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPrimitiveDuration(CompositePrimitive, int32_t* _aidl_return) override {
        *_aidl_return = 0;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus compose(const std::vector<CompositeEffect>&,
                          const std::shared_ptr<IVibratorCallback>&) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getSupportedAlwaysOnEffects(std::vector<Effect>* _aidl_return) override {
        _aidl_return->clear();
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus alwaysOnEnable(int32_t, Effect, EffectStrength) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus alwaysOnDisable(int32_t) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getResonantFrequency(float* _aidl_return) override {
        *_aidl_return = 0.0f;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getQFactor(float* _aidl_return) override {
        *_aidl_return = 0.0f;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getFrequencyResolution(float* _aidl_return) override {
        *_aidl_return = 0.0f;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getFrequencyMinimum(float* _aidl_return) override {
        *_aidl_return = 0.0f;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getBandwidthAmplitudeMap(std::vector<float>* _aidl_return) override {
        _aidl_return->clear();
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getPwlePrimitiveDurationMax(int32_t* _aidl_return) override {
        *_aidl_return = 0;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getPwleCompositionSizeMax(int32_t* _aidl_return) override {
        *_aidl_return = 0;
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus getSupportedBraking(std::vector<Braking>* _aidl_return) override {
        _aidl_return->clear();
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    ScopedAStatus composePwle(const std::vector<PrimitivePwle>&,
                              const std::shared_ptr<IVibratorCallback>&) override {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

private:
    struct Task {
        uint64_t gen;
        int32_t delayMs;
        bool isDoubleClick;
        std::shared_ptr<IVibratorCallback> cb;
    };

    void scheduleComplete(int32_t ms, const std::shared_ptr<IVibratorCallback>& cb) {
        std::lock_guard<std::mutex> lk(mu_);
        gen_++;
        pending_.clear();
        pending_.push_back({gen_, ms, false, cb});
        cv_.notify_all();
    }

    void scheduleDoubleClick(const std::shared_ptr<IVibratorCallback>& cb) {
        std::lock_guard<std::mutex> lk(mu_);
        gen_++;
        pending_.clear();
        pending_.push_back({gen_, 120, true, cb});
        cv_.notify_all();
    }

    void callbackLoop() {
        std::unique_lock<std::mutex> lk(mu_);
        while (!stopWorker_) {
            cv_.wait(lk, [this]() { return stopWorker_ || !pending_.empty(); });
            if (stopWorker_) break;
            Task t = pending_.back();
            pending_.clear();

            if (t.isDoubleClick) {
                lk.unlock();
                writeSysfsInt(kSysfsDuration, 30);
                writeSysfsInt(kSysfsActivate, 1);
                lk.lock();
                if (cv_.wait_for(lk, std::chrono::milliseconds(90),
                                 [this, &t]() { return stopWorker_ || gen_ != t.gen; })) {
                    continue;
                }
                lk.unlock();
                writeSysfsInt(kSysfsDuration, 30);
                writeSysfsInt(kSysfsActivate, 1);
                lk.lock();
                if (cv_.wait_for(lk, std::chrono::milliseconds(30),
                                 [this, &t]() { return stopWorker_ || gen_ != t.gen; })) {
                    continue;
                }
            } else {
                if (cv_.wait_for(lk, std::chrono::milliseconds(t.delayMs),
                                 [this, &t]() { return stopWorker_ || gen_ != t.gen; })) {
                    continue;
                }
            }

            auto cb = t.cb;
            lk.unlock();
            if (cb) cb->onComplete();
            lk.lock();
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<Task> pending_;
    uint64_t gen_ = 0;
    bool stopWorker_ = false;
    std::thread worker_;
};

}  // namespace aidl::android::hardware::vibrator

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    auto vib = ndk::SharedRefBase::make<aidl::android::hardware::vibrator::VibratorG0345D>();
    const std::string instance = std::string(aidl::android::hardware::vibrator::IVibrator::descriptor) + "/default";
    binder_status_t status = AServiceManager_addService(vib->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        ALOGE("Failed to register %s: %d", instance.c_str(), status);
        return 1;
    }
    ALOGI("Registered %s", instance.c_str());
    ABinderProcess_joinThreadPool();
    return 0;
}
