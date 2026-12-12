#include "TouchNodeBackend.h"

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <utility>

#ifdef __ANDROID__
#include <android/log.h>
#define TOUCH_TAG "OplusTouchService"
#define LOG_E(...) __android_log_print(ANDROID_LOG_ERROR, TOUCH_TAG, __VA_ARGS__)
#define LOG_W(...) __android_log_print(ANDROID_LOG_WARN, TOUCH_TAG, __VA_ARGS__)
#else
#define LOG_E(...)                                    \
    do {                                              \
        std::fprintf(stderr, "E/OplusTouchService: "); \
        std::fprintf(stderr, __VA_ARGS__);            \
        std::fputc('\n', stderr);                     \
    } while (0)
#define LOG_W(...)                                    \
    do {                                              \
        std::fprintf(stderr, "W/OplusTouchService: "); \
        std::fprintf(stderr, __VA_ARGS__);            \
        std::fputc('\n', stderr);                     \
    } while (0)
#endif

namespace oplus_touch {
namespace {

constexpr int kCommandTimeoutMs = 2000;
constexpr int kPollIntervalMs = 10;

std::string trim(std::string value) {
    while (!value.empty() &&
           (value.back() == '\n' || value.back() == '\r' || value.back() == ' ' ||
            value.back() == '\t')) {
        value.pop_back();
    }
    size_t first = 0;
    while (first < value.size() && (value[first] == ' ' || value[first] == '\t')) {
        ++first;
    }
    if (first > 0) value.erase(0, first);
    return value;
}

bool parseSwitch(const std::string& info, bool* enabled) {
    const std::string value = trim(info);
    if (value == "0") {
        *enabled = false;
        return true;
    }
    if (value == "1") {
        *enabled = true;
        return true;
    }
    return false;
}

bool writeAll(int fd, const std::string& data) {
    const char* cursor = data.data();
    size_t remaining = data.size();
    while (remaining > 0) {
        const ssize_t written = ::write(fd, cursor, remaining);
        if (written < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (written == 0) return false;
        cursor += written;
        remaining -= static_cast<size_t>(written);
    }
    return true;
}

}  // namespace

TouchNodeBackend::TouchNodeBackend()
    : TouchNodeBackend("/sys/class/sec/tsp/cmd",
                       "/sys/class/sec/tsp/cmd_status",
                       "/sys/class/sec/tsp/cmd_result") {}

TouchNodeBackend::TouchNodeBackend(std::string cmdPath, std::string statusPath,
                                   std::string resultPath, std::string inputEnabledPath,
                                   std::string dpmsPath)
    : mCmdPath(std::move(cmdPath)),
      mStatusPath(std::move(statusPath)),
      mResultPath(std::move(resultPath)),
      mInputEnabledPath(std::move(inputEnabledPath)),
      mDpmsPath(std::move(dpmsPath)) {}

TouchNodeBackend::~TouchNodeBackend() {
    stopDisplayStateMonitor();
}

bool TouchNodeBackend::isFodNode(int32_t nodeFlag) {
    switch (nodeFlag) {
        case kNodeFpEnable:
        case kNodeFingerprintPrevent:
        case kNodeFingerprintActive:
        case kNodeFpEnroll:
        case kNodeFpUnlockStatus:
        case kNodeFpGripEnable:
            return true;
        default:
            return false;
    }
}

bool TouchNodeBackend::commandNodePresent() const {
    return ::access(mCmdPath.c_str(), F_OK) == 0;
}

bool TouchNodeBackend::writeCommand(const std::string& command) {
    const int fd = ::open(mCmdPath.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        LOG_E("open %s failed: %s", mCmdPath.c_str(), std::strerror(errno));
        return false;
    }
    const bool ok = writeAll(fd, command);
    const int savedErrno = errno;
    ::close(fd);
    if (!ok) {
        LOG_E("write '%s' to %s failed: %s", command.c_str(), mCmdPath.c_str(),
              std::strerror(savedErrno));
    }
    return ok;
}

std::string TouchNodeBackend::readSysfs(const std::string& path) const {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    char buffer[256];
    std::string value;
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n < 0) {
            if (errno == EINTR) continue;
            value.clear();
            break;
        }
        if (n == 0) break;
        value.append(buffer, static_cast<size_t>(n));
        if (value.size() >= 4096) break;
    }
    ::close(fd);
    return trim(std::move(value));
}

bool TouchNodeBackend::writeSysfs(const std::string& path, const std::string& data) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        LOG_E("open %s failed: %s", path.c_str(), std::strerror(errno));
        return false;
    }
    const bool ok = writeAll(fd, data);
    const int savedErrno = errno;
    ::close(fd);
    if (!ok) {
        LOG_E("write '%s' to %s failed: %s", data.c_str(), path.c_str(),
              std::strerror(savedErrno));
    }
    return ok;
}

std::string TouchNodeBackend::readDisplayStateProp() const {
#if defined(__ANDROID__)
    char value[PROP_VALUE_MAX] = {};
    const int len = __system_property_get("debug.tracing.screen_state", value);
    return len > 0 ? std::string(value, static_cast<size_t>(len)) : std::string();
#else
    return {};  // host tests override this seam
#endif
}

bool TouchNodeBackend::isScreenOnLocked() const {
    // The DRM panel state is the primary signal: "Off" means the panel is
    // dark (steady AOD included) and "On" means it is lit.  Do NOT gate on
    // debug.tracing.screen_state here: after a double-tap wake ColorOS
    // lights the panel but stays in Display.STATE_DOZE (2) until the first
    // touch input promotes it to interactive.  Requiring state "1" would
    // deadlock — the touch device stays closed, so the promoting touch can
    // never arrive (verified live: dpms On + state 2 for ~10 s after an AOT
    // wake, enabled stuck at 0).  The reopen debounce in
    // refreshDisplayStateLocked() is what keeps an AOD tap brightening from
    // reopening the device between the two taps of a double-tap.
    const std::string dpms = readSysfs(mDpmsPath);
    if (dpms == "Off" || dpms == "off") return false;
    if (!dpms.empty()) return true;

    // DPMS unreadable: fall back to SurfaceFlinger Display.STATE_* from
    // debug.tracing.screen_state (0 off, 1 on, 2 doze, 3 doze_suspend,
    // 4 vr, 5 on_suspend); only 1 counts as interactive.
    const std::string state = readDisplayStateProp();
    if (!state.empty()) {
        return state == "1";
    }
    // Neither source: never risk disabling a panel we cannot observe.
    return true;
}

void TouchNodeBackend::enterLowPowerIfNeededLocked() {
    if (mScreenOn || !mDoubleTapEnabled || mInputClosed) return;
    if (!writeSysfs(mInputEnabledPath, "0")) return;
    mInputClosed = true;
    LOG_W("panel off: touch device closed so the STM controller enters AOT low-power mode");
}

void TouchNodeBackend::exitLowPowerIfNeededLocked() {
    if (!mInputClosed) return;
    if (!writeSysfs(mInputEnabledPath, "1")) return;
    mInputClosed = false;
    LOG_W("panel on: touch device reopened, leaving low-power mode");
}

void TouchNodeBackend::refreshDisplayStateLocked() {
    mScreenOn = isScreenOnLocked();
    if (mScreenOn) {
        // Require the panel to stay lit for about a second: an AOD tap
        // lights the panel up and must not reopen the touch device in the
        // middle of a double-tap.  (Not "interactive": after a wake the
        // panel sits in DOZE waiting for the first touch.)
        if (++mOnPolls >= kReopenPolls) {
            exitLowPowerIfNeededLocked();
        }
    } else {
        mOnPolls = 0;
        enterLowPowerIfNeededLocked();
    }
}

void TouchNodeBackend::pollDisplayState() {
    const std::lock_guard<std::mutex> lock(mMutex);
    refreshDisplayStateLocked();
}

void TouchNodeBackend::monitorLoop() {
    while (mMonitorRunning.load()) {
        pollDisplayState();
        sleepMs(250);
    }
}

void TouchNodeBackend::startDisplayStateMonitor() {
    if (mMonitorRunning.exchange(true)) return;
    mMonitorThread = std::thread(&TouchNodeBackend::monitorLoop, this);
}

void TouchNodeBackend::stopDisplayStateMonitor() {
    if (!mMonitorRunning.exchange(false)) return;
    if (mMonitorThread.joinable()) mMonitorThread.join();
}

void TouchNodeBackend::sleepMs(int milliseconds) const {
    ::usleep(static_cast<useconds_t>(milliseconds) * 1000u);
}

int32_t TouchNodeBackend::executeLocked(const std::string& command, std::string* result) {
    if (!writeCommand(command)) return -1;

    std::string status;
    int waited = 0;
    for (;;) {
        status = readSysfs(mStatusPath);
        if (!status.empty() && status != "WAITING" && status != "RUNNING") break;
        if (waited >= kCommandTimeoutMs) break;
        sleepMs(kPollIntervalMs);
        waited += kPollIntervalMs;
    }

    if (status.empty() || status == "WAITING" || status == "RUNNING") {
        LOG_E("command '%s' timed out (status '%s')", command.c_str(), status.c_str());
        return -1;
    }

    // Reading cmd_result also resets the driver's state machine back to
    // WAITING, so it must always be the last access for this command.
    const std::string value = readSysfs(mResultPath);
    if (result != nullptr) *result = value;

    if (status == "OK") return 0;

    LOG_E("command '%s' failed: status '%s' result '%s'", command.c_str(), status.c_str(),
          value.c_str());
    return -1;
}

bool TouchNodeBackend::applyFodRect() {
    const std::lock_guard<std::mutex> lock(mMutex);
    std::string result;
    if (executeLocked(kFodRectCommand, &result) != 0) {
        LOG_E("mandatory FOD rectangle was rejected; touch may misbehave");
        return false;
    }
    return true;
}

bool TouchNodeBackend::setDoubleTapEnabled(bool enabled) {
    const std::lock_guard<std::mutex> lock(mMutex);
    const std::string command = std::string("aot_enable,") + (enabled ? "1" : "0");
    return executeLocked(command, nullptr) == 0;
}

bool TouchNodeBackend::setFodEnabled(bool enabled) {
    const std::lock_guard<std::mutex> lock(mMutex);

    // The rectangle is a precondition for every FOD request, including a
    // disable: the panel must keep the exact geometry it was calibrated with.
    if (executeLocked(kFodRectCommand, nullptr) != 0) {
        LOG_E("refusing fod_enable without a pinned FOD rectangle");
        return false;
    }
    const std::string command = std::string("fod_enable,") + (enabled ? "1" : "0");
    return executeLocked(command, nullptr) == 0;
}

int32_t TouchNodeBackend::isSupported(int32_t deviceId, int32_t nodeFlag) const {
    // ColorOS hard-codes a second touch device (mExtraDId = 1) and probes it
    // before every write (ColorTouchNodeManagerService.writeNodeFile). The A52s
    // has a single panel, so a non-zero device is accepted as a successful
    // no-op: there is nothing to configure and no sysfs write occurs. Device 0
    // keeps the real capability set.
    if (deviceId != 0) return 1;
    if (nodeFlag != kNodeDoubleTapEnable && nodeFlag != kNodeFpEnable) return -1;
    return commandNodePresent() ? 1 : -1;
}

std::string TouchNodeBackend::readNode(int32_t deviceId, int32_t nodeFlag) const {
    (void)deviceId;
    (void)nodeFlag;
    // No Samsung command exposes a readable equivalent of the ColorOS nodes.
    // Returning fabricated state would be worse than returning "unavailable".
    return {};
}

int32_t TouchNodeBackend::writeNode(int32_t deviceId, int32_t nodeFlag,
                                    const std::string& info) {
    if (deviceId != 0) {
        // Second touch device hard-coded by ColorOS (see isSupported): no such
        // panel exists on the A52s, so the write is a successful no-op.
        return 0;
    }

    if (nodeFlag == kNodeDoubleTapEnable) {
        bool enabled = false;
        // ColorOS encodes "disabled" as the close type (0, or 2 when the LCD
        // TP feature is on), so accept 2 as off as well.
        if (!parseSwitch(info, &enabled)) {
            if (trim(info) == "2") {
                enabled = false;
            } else {
                LOG_E("node 1 expects '0', '1' or '2', got '%s'", info.c_str());
                return -1;
            }
        }
        if (!setDoubleTapEnabled(enabled)) return -1;
        const std::lock_guard<std::mutex> lock(mMutex);
        mDoubleTapEnabled = enabled;
        if (!enabled) {
            // Explicit disable always restores touch input.
            mOnPolls = 0;
            exitLowPowerIfNeededLocked();
        } else {
            // Enabling while the panel is already off closes the device at
            // once; reopening is debounced by the monitor thread.
            refreshDisplayStateLocked();
        }
        return 0;
    }

    if (nodeFlag == kNodeFpEnable) {
        bool enabled = false;
        if (!parseSwitch(info, &enabled)) {
            LOG_E("node 34 expects '0' or '1', got '%s'", info.c_str());
            return -1;
        }
        return setFodEnabled(enabled) ? 0 : -1;
    }

    if (isFodNode(nodeFlag)) {
        // Pin the required geometry even for FOD nodes the A52s cannot back.
        // The write itself still reports unsupported.
        (void)applyFodRect();
    }

    LOG_W("node %d is not backed by /sys/class/sec/tsp", nodeFlag);
    return -1;
}

}  // namespace oplus_touch
