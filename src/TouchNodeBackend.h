// TouchNodeBackend - Samsung sec/tsp command backend for the Oplus touch HAL.
//
// The ColorOS IOplusTouch HAL normally drives /proc/touchpanel/<node> on the
// donor OnePlus Ace 6.  The Galaxy A52s (a52sxq, SM7325) has no such interface:
// its STM touch controller is driven through the single Samsung command node
// /sys/class/sec/tsp/cmd plus the read-only cmd_status/cmd_result files.
//
// This backend exposes only the operations that have both donor metadata and a
// real Samsung driver command:
//
//   node 1   double_tap_enable        -> aot_enable,<0|1>
//   node 34  fp_enable                -> set_fod_rect,... then fod_enable,<0|1>
//
// Every other ColorOS node flag is reported unsupported (-1 / empty string),
// matching the donor's "no path -> -1" behaviour.  No value is invented and no
// gesture data is synthesized.
//
// The mandatory FOD rectangle is emitted once on daemon startup and pinned
// before every fingerprint-related request.  The A52s panel only works with
// exactly 421,2018,659,2256; changing it breaks touch input.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace oplus_touch {

// Node flags from com.oplus.touchnode.OplusTouchNodeManager and the donor
// service node table.
constexpr int32_t kNodeDoubleTapEnable = 1;      // double_tap_enable
constexpr int32_t kNodeDoubleTapIndep = 21;      // double_tap_enable_indep
constexpr int32_t kNodeFpEnable = 34;            // fp_enable
constexpr int32_t kNodeFingerprintPrevent = 160; // fingerprint_prevent
constexpr int32_t kNodeFingerprintActive = 189;  // fingerprint_active
constexpr int32_t kNodeFpEnroll = 198;           // fp_enroll
constexpr int32_t kNodeFpUnlockStatus = 199;     // fp_unlock_status
constexpr int32_t kNodeFpGripEnable = 679;       // fp_grip_enable

// Exact rectangle required by the A52s panel.  Do not parameterise this.
constexpr const char* kFodRectCommand = "set_fod_rect,421,2018,659,2256";

class TouchNodeBackend {
public:
    TouchNodeBackend();
    TouchNodeBackend(std::string cmdPath, std::string statusPath, std::string resultPath,
                     std::string inputEnabledPath = "/sys/class/sec/tsp/input/enabled",
                     std::string dpmsPath = "/sys/class/drm/card0-DSI-1/dpms");
    virtual ~TouchNodeBackend();

    // Screen-off gesture support.
    //
    // The Samsung driver only enters its low-power AOT (double-tap) mode from
    // stm_ts_input_close(), i.e. when userspace disables/closes the touch
    // input device.  Samsung's framework does that on screen off; ColorOS
    // does not, so the controller stays in normal mode and never reports the
    // double-tap gesture.  This monitor mirrors the Samsung behaviour: it
    // closes the input device while the display is not interactive
    // (OFF/DOZE/DOZE_SUSPEND — steady AOD included, panel lit or not) and
    // AOT is enabled, and reopens it after the display has stayed in
    // Display.STATE_ON for kReopenPolls polls.  debug.tracing.screen_state
    // is the STATE_* int (1=OFF, 2=ON, 3=DOZE, 4=DOZE_SUSPEND); the
    // kReopenPolls delay sits between the two taps of a double-tap so the
    // gesture still fires, and a post-wake display is already ON, so
    // reopening never waits for a promoting touch.
    void startDisplayStateMonitor();
    void stopDisplayStateMonitor();

    // Writes the mandatory FOD rectangle.  Called from main() at startup and
    // before every fingerprint-related node operation.
    bool applyFodRect();

    // aot_enable,<0|1>
    bool setDoubleTapEnabled(bool enabled);

    // set_fod_rect + fod_enable,<0|1>
    bool setFodEnabled(bool enabled);

    // Donor semantics: 1 when the node is backed, -1 when it is not.
    int32_t isSupported(int32_t deviceId, int32_t nodeFlag) const;

    // Donor semantics: empty string when the node is not backed.
    std::string readNode(int32_t deviceId, int32_t nodeFlag) const;

    // Donor semantics: >= 0 on success, -1 on an unsupported node or failure.
    int32_t writeNode(int32_t deviceId, int32_t nodeFlag, const std::string& info);

    static bool isFodNode(int32_t nodeFlag);

protected:
    // Overridable seams used by the host tests.  Production uses sysfs only.
    virtual bool writeCommand(const std::string& command);
    virtual std::string readSysfs(const std::string& path) const;
    // Android Display.STATE_* from debug.tracing.screen_state (0 unknown,
    // 1 off, 2 on, 3 doze, 4 doze_suspend, 5 vr, 6 on_suspend).  Empty when
    // unavailable.
    virtual std::string readDisplayStateProp() const;
    virtual bool writeSysfs(const std::string& path, const std::string& data);
    virtual bool commandNodePresent() const;
    virtual void sleepMs(int milliseconds) const;
    // Re-evaluates the panel state and enters/leaves low-power mode under the
    // backend lock.  The monitor thread calls this every 250 ms; the host
    // tests drive it directly.
    void pollDisplayState();

private:
    // Caller must hold mMutex.
    int32_t executeLocked(const std::string& command, std::string* result);
    bool isScreenOnLocked() const;
    void refreshDisplayStateLocked();
    void enterLowPowerIfNeededLocked();
    void exitLowPowerIfNeededLocked();
    void monitorLoop();

    std::string mCmdPath;
    std::string mStatusPath;
    std::string mResultPath;
    std::string mInputEnabledPath;
    std::string mDpmsPath;
    mutable std::mutex mMutex;

    // Screen-off gesture bookkeeping.  Guarded by mMutex.
    bool mScreenOn = true;
    bool mDoubleTapEnabled = false;
    bool mInputClosed = false;
    // Consecutive interactive (STATE_ON) polls required before the touch
    // device is reopened; keeps an AOD tap brightening from reopening the
    // device between the two taps of a double-tap.
    int mOnPolls = 0;
    static constexpr int kReopenPolls = 4;

    std::atomic<bool> mMonitorRunning{false};
    std::thread mMonitorThread;
};

}  // namespace oplus_touch
