// OplusTouchService - Samsung sec/tsp backend for the Oplus touch-node HAL.
//
// Interface: vendor.oplus.hardware.touch.IOplusTouch/default (version 2, hash
// ef41c5fab372bb5ad6a417f606845c87cf0e9b17).
//
// The donor OnePlus implementation owns /proc/touchpanel/<node>.  The A52s
// exposes a single STM command interface instead, so this service maps only the
// node flags that have a real Samsung equivalent:
//
//   node 1  (double_tap_enable) -> aot_enable,<0|1>
//   node 34 (fp_enable)         -> set_fod_rect,... + fod_enable,<0|1>
//
// All other flags are reported unsupported (-1) and read as an empty string,
// mirroring the donor's "no node path" behaviour.  No gesture data or touch
// coordinates are synthesized here.

#include <android/binder_ibinder.h>
#include <android/binder_interface_utils.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/log.h>

#include <aidl/vendor/oplus/hardware/touch/BnOplusTouch.h>
#include <aidl/vendor/oplus/hardware/touch/IOplusTouchEventCallback.h>
#include <aidl/vendor/oplus/hardware/touch/OplusTouchInfo.h>
#include <aidl/vendor/oplus/hardware/touch/OplusTouchStatus.h>

#include <unistd.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "TouchNodeBackend.h"

using ::aidl::vendor::oplus::hardware::touch::IOplusTouchEventCallback;
using ::aidl::vendor::oplus::hardware::touch::OplusTouchInfo;
using ::aidl::vendor::oplus::hardware::touch::OplusTouchStatus;

namespace {

constexpr const char* kTag = "OplusTouchService";
constexpr const char* kInstance = "vendor.oplus.hardware.touch.IOplusTouch/default";

constexpr int32_t kResultFailed = -1;

// The touch controller may probe slightly after this daemon starts.  Retrying
// the same command is safe; the payload itself is never modified.
constexpr int kFodRectAttempts = 20;
constexpr useconds_t kFodRectRetryDelayUs = 150000;

}  // namespace

class OplusTouchService : public ::aidl::vendor::oplus::hardware::touch::BnOplusTouch {
public:
    OplusTouchService() = default;

    // Keeps the STM controller in AOT low-power mode while the panel is off
    // (ColorOS never closes the touch input device the way Samsung does).
    void startDisplayStateMonitor() { mBackend.startDisplayStateMonitor(); }

    // Emits the mandatory FOD rectangle on daemon startup.
    void pinStartupFodRect() {
        for (int attempt = 0; attempt < kFodRectAttempts; ++attempt) {
            if (mBackend.applyFodRect()) {
                __android_log_print(ANDROID_LOG_INFO, kTag,
                                    "pinned FOD rectangle %s", oplus_touch::kFodRectCommand);
                return;
            }
            usleep(kFodRectRetryDelayUs);
        }
        __android_log_print(ANDROID_LOG_ERROR, kTag,
                            "could not pin mandatory FOD rectangle after %d attempts",
                            kFodRectAttempts);
    }

    ::ndk::ScopedAStatus initialize(OplusTouchStatus* _aidl_return) override {
        *_aidl_return = OplusTouchStatus::OK;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus isTouchNodeSupport(int32_t in_deviceId, int32_t in_nodeFlag,
                                           int32_t* _aidl_return) override {
        *_aidl_return = mBackend.isSupported(in_deviceId, in_nodeFlag);
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus touchReadNodeFile(int32_t in_deviceId, int32_t in_nodeFlag,
                                           std::string* _aidl_return) override {
        *_aidl_return = mBackend.readNode(in_deviceId, in_nodeFlag);
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus touchWriteNodeFile(int32_t in_deviceId, int32_t in_nodeFlag,
                                            const std::string& in_info,
                                            int32_t* _aidl_return) override {
        *_aidl_return = mBackend.writeNode(in_deviceId, in_nodeFlag, in_info);
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus touchWriteBtInfo(int32_t in_deviceId, int32_t in_nodeFlag,
                                          const std::string& in_info,
                                          int32_t* _aidl_return) override {
        (void)in_deviceId;
        (void)in_nodeFlag;
        (void)in_info;
        // No Bluetooth touch node exists on this platform.
        *_aidl_return = kResultFailed;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus touchWriteNodeFileOneWay(int32_t in_deviceId, int32_t in_nodeFlag,
                                                   const std::string& in_info) override {
        (void)mBackend.writeNode(in_deviceId, in_nodeFlag, in_info);
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus touchNotifyClient(int32_t in_clientFlag, const OplusTouchInfo& in_info,
                                           OplusTouchStatus* _aidl_return) override {
        dispatchCallback(in_clientFlag, in_info);
        *_aidl_return = OplusTouchStatus::OK;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus registerEventCallback(
            const std::shared_ptr<IOplusTouchEventCallback>& in_callback,
            OplusTouchStatus* _aidl_return) override {
        if (in_callback == nullptr) {
            *_aidl_return = OplusTouchStatus::FAILED;
            return ::ndk::ScopedAStatus::ok();
        }
        {
            const std::lock_guard<std::mutex> lock(mCallbacksMutex);
            for (const auto& callback : mCallbacks) {
                if (callback == in_callback) {
                    *_aidl_return = OplusTouchStatus::OK;
                    return ::ndk::ScopedAStatus::ok();
                }
            }
            mCallbacks.push_back(in_callback);
        }
        *_aidl_return = OplusTouchStatus::OK;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus unregisterEventCallback(
            const std::shared_ptr<IOplusTouchEventCallback>& in_callback,
            OplusTouchStatus* _aidl_return) override {
        {
            const std::lock_guard<std::mutex> lock(mCallbacksMutex);
            for (auto it = mCallbacks.begin(); it != mCallbacks.end(); ++it) {
                if (*it == in_callback) {
                    mCallbacks.erase(it);
                    break;
                }
            }
        }
        *_aidl_return = OplusTouchStatus::OK;
        return ::ndk::ScopedAStatus::ok();
    }

private:
    void dispatchCallback(int32_t clientFlag, const OplusTouchInfo& info) {
        std::vector<std::shared_ptr<IOplusTouchEventCallback>> snapshot;
        {
            const std::lock_guard<std::mutex> lock(mCallbacksMutex);
            snapshot = mCallbacks;
        }
        for (const auto& callback : snapshot) {
            (void)callback->touchSendCommand(clientFlag, info);
        }
    }

    oplus_touch::TouchNodeBackend mBackend;
    std::mutex mCallbacksMutex;
    std::vector<std::shared_ptr<IOplusTouchEventCallback>> mCallbacks;
};

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    ABinderProcess_setThreadPoolMaxThreadCount(4);

    std::shared_ptr<OplusTouchService> service = ndk::SharedRefBase::make<OplusTouchService>();

    const std::string instance = kInstance;

    // BnOplusTouch::createBinder() marks the binder VINTF-stable when built with
    // -DBINDER_STABILITY_SUPPORT.  Marking again is harmless and keeps the
    // requirement explicit at the registration site.
    AIBinder_markVintfStability(service->asBinder().get());

    const binder_status_t status =
            AServiceManager_addService(service->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        __android_log_print(ANDROID_LOG_FATAL, kTag, "addService(%s) failed: %d",
                            instance.c_str(), static_cast<int>(status));
        return 1;
    }

    __android_log_print(ANDROID_LOG_INFO, kTag, "registered %s", instance.c_str());

    service->pinStartupFodRect();
    service->startDisplayStateMonitor();

    ABinderProcess_joinThreadPool();
    return 0;
}
