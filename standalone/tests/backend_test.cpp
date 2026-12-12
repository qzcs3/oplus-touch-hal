// Host-side tests for the Samsung sec/tsp touch node backend.
//
// These tests never touch the device: every sysfs access is replaced by an
// in-memory mock.  They pin the exact AIDL-visible semantics (1/-1 support,
// empty reads, >= 0 writes) and the mandatory FOD rectangle byte sequence.

#include "TouchNodeBackend.h"

#include <cstdio>
#include <deque>
#include <utility>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("PASS  %s\n", what);
    } else {
        std::printf("FAIL  %s\n", what);
        ++g_failures;
    }
}

class MockBackend : public oplus_touch::TouchNodeBackend {
public:
    MockBackend() : oplus_touch::TouchNodeBackend("/mock/cmd", "/mock/status", "/mock/result") {}

    bool present = true;
    std::vector<std::string> commands;
    std::deque<std::string> statuses;
    std::deque<std::string> results;

protected:
    bool commandNodePresent() const override { return present; }

    bool writeCommand(const std::string& command) override {
        commands.push_back(command);
        return true;
    }

    std::string readSysfs(const std::string& path) const override {
        if (path == "/mock/status") {
            const size_t index = commands.size() - 1;
            return index < statuses.size() ? statuses[index] : "OK";
        }
        if (path == "/mock/result") {
            const size_t index = commands.size() - 1;
            return index < results.size() ? results[index] : "OK";
        }
        return {};
    }

    void sleepMs(int) const override {}
};

void testSupportMatrix() {
    MockBackend backend;
    check(backend.isSupported(0, 1) == 1, "node 1 is supported on device 0");
    check(backend.isSupported(0, 34) == 1, "node 34 is supported on device 0");
    check(backend.isSupported(0, 21) == -1, "node 21 is unsupported");
    check(backend.isSupported(0, 2) == -1, "node 2 is unsupported");
    check(backend.isSupported(0, 39) == -1, "legacy 0x27 is not a support flag");
    check(backend.isSupported(0, 167) == -1, "donor gesture_support has no A52s node");
    check(backend.isSupported(1, 1) == 1, "device 1 (extra display) is accepted as a no-op");
    check(backend.isSupported(1, 21) == 1, "extra display accepts any node");

    backend.present = false;
    check(backend.isSupported(0, 1) == -1, "missing command node reports unsupported");
}

void testReadsAreEmpty() {
    MockBackend backend;
    check(backend.readNode(0, 1).empty(), "node 1 read is empty");
    check(backend.readNode(0, 2).empty(), "node 2 read is empty");
    check(backend.readNode(0, 34).empty(), "node 34 read is empty");
}

void testDoubleTapMapping() {
    MockBackend backend;
    check(backend.writeNode(0, 1, "1") == 0, "node 1 enable succeeds");
    check(backend.commands.size() == 1 && backend.commands.back() == "aot_enable,1",
          "node 1 enable maps to aot_enable,1");

    check(backend.writeNode(0, 1, "0") == 0, "node 1 disable succeeds");
    check(backend.commands.size() == 2 && backend.commands.back() == "aot_enable,0",
          "node 1 disable maps to aot_enable,0");

    // ColorOS writes the close type (2) when disabling the gesture.
    check(backend.writeNode(0, 1, "2") == 0, "node 1 accepts close type 2 as disable");
    check(backend.commands.size() == 3 && backend.commands.back() == "aot_enable,0",
          "close type 2 maps to aot_enable,0");

    check(backend.writeNode(0, 1, "true") == -1, "node 1 rejects non-numeric value");
    check(backend.commands.size() == 3, "non-numeric value produces no write");
}

class ScreenMockBackend : public oplus_touch::TouchNodeBackend {
public:
    ScreenMockBackend()
        : oplus_touch::TouchNodeBackend("/mock/cmd", "/mock/status", "/mock/result",
                                        "/mock/enabled", "/mock/dpms") {}

    std::string dpms = "On";
    std::string displayState = "1";
    std::vector<std::string> commands;
    std::vector<std::pair<std::string, std::string>> fileWrites;

    void poll() { pollDisplayState(); }

protected:
    bool commandNodePresent() const override { return true; }

    bool writeCommand(const std::string& command) override {
        commands.push_back(command);
        return true;
    }

    std::string readSysfs(const std::string& path) const override {
        if (path == "/mock/status" || path == "/mock/result") return "OK";
        if (path == "/mock/dpms") return dpms;
        return {};
    }

    std::string readDisplayStateProp() const override { return displayState; }

    bool writeSysfs(const std::string& path, const std::string& data) override {
        fileWrites.emplace_back(path, data);
        return true;
    }

    void sleepMs(int) const override {}
};

void testScreenOffLowPower() {
    ScreenMockBackend off;
    off.dpms = "Off";
    check(off.writeNode(0, 1, "1") == 0, "AOT enable succeeds while panel is off");
    check(off.fileWrites.size() == 1 && off.fileWrites[0].first == "/mock/enabled" &&
                  off.fileWrites[0].second == "0",
          "panel off + AOT on closes the touch device (low-power entry)");

    // Panel returns: reopening is debounced so a short AOD pulse cannot
    // reopen the device between two taps.
    off.dpms = "On";
    off.poll();
    off.poll();
    off.poll();
    check(off.fileWrites.size() == 1, "brief panel-on pulse does not reopen");
    off.poll();
    check(off.fileWrites.size() == 2 && off.fileWrites[1].second == "1",
          "sustained panel on reopens the touch device");

    ScreenMockBackend disabled;
    disabled.dpms = "Off";
    check(disabled.writeNode(0, 1, "0") == 0, "AOT disable succeeds while panel is off");
    check(disabled.fileWrites.empty(), "panel off without AOT leaves the device open");

    ScreenMockBackend noDpms;
    noDpms.dpms.clear();
    check(noDpms.writeNode(0, 1, "1") == 0, "missing DPMS node is tolerated");
    check(noDpms.fileWrites.empty(), "missing DPMS node never closes the device");
}

void testAodWakeReopen() {
    // Regression test for the v20 deadlock: after a double-tap wake the
    // panel is lit (dpms On) but Display.STATE stays DOZE until the first
    // touch promotes it.  Reopening must therefore be driven by the lit
    // panel staying on, not by screen_state reaching "1".
    ScreenMockBackend aod;
    aod.dpms = "Off";  // steady AOD: panel dark, controller in low-power
    check(aod.writeNode(0, 1, "1") == 0, "AOT enable succeeds during AOD");
    check(aod.fileWrites.size() == 1 && aod.fileWrites[0].second == "0",
          "steady AOD (dpms Off) enters low-power mode");

    // Tap 1 brightens the panel and tap 2 fires the gesture, all within the
    // debounce window: the device must stay closed between the taps.
    aod.dpms = "On";
    aod.displayState = "2";  // Display.STATE_DOZE until first touch
    aod.poll();
    aod.poll();
    check(aod.fileWrites.size() == 1, "brightening does not reopen between taps");

    // The woken-but-dozing panel stays lit; after kReopenPolls polls the
    // device reopens even though screen_state never reached "1".
    aod.poll();
    check(aod.fileWrites.size() == 1, "still debouncing on the third lit poll");
    aod.poll();
    check(aod.fileWrites.size() == 2 && aod.fileWrites[1].second == "1",
          "sustained lit panel in DOZE reopens the touch device");

    // A brief brightening that goes dark again never reopens (single tap).
    ScreenMockBackend pulse;
    pulse.dpms = "Off";
    check(pulse.writeNode(0, 1, "1") == 0, "AOT enable succeeds for pulse case");
    pulse.dpms = "On";
    pulse.poll();
    pulse.poll();
    pulse.dpms = "Off";
    pulse.poll();
    check(pulse.fileWrites.size() == 1, "brief brightening never reopens the device");

    // Fallback only: with no DPMS node, screen_state decides (1 = on).
    ScreenMockBackend fallback;
    fallback.dpms.clear();
    fallback.displayState = "2";  // Display.STATE_DOZE
    check(fallback.writeNode(0, 1, "1") == 0, "AOT enable succeeds without DPMS");
    check(fallback.fileWrites.size() == 1 && fallback.fileWrites[0].second == "0",
          "no DPMS + DOZE enters low-power mode");
}

void testFodPinning() {
    MockBackend backend;
    check(backend.writeNode(0, 34, "1") == 0, "node 34 enable succeeds");
    check(backend.commands.size() == 2, "node 34 sends rect then fod_enable");
    check(backend.commands[0] == "set_fod_rect,421,2018,659,2256",
          "FOD rectangle is byte-exact");
    check(backend.commands[1] == "fod_enable,1", "node 34 enable maps to fod_enable,1");

    check(backend.writeNode(0, 34, "0") == 0, "node 34 disable succeeds");
    check(backend.commands.size() == 4, "node 34 disable pins rect again");
    check(backend.commands[2] == "set_fod_rect,421,2018,659,2256",
          "disable keeps the mandatory rectangle");
    check(backend.commands[3] == "fod_enable,0", "node 34 disable maps to fod_enable,0");
}

void testUnsupportedNodes() {
    MockBackend backend;
    check(backend.writeNode(0, 2, "1") == -1, "node 2 write reports unsupported");
    check(backend.writeNode(0, 21, "10000") == -1, "node 21 write reports unsupported");
    check(backend.writeNode(0, 39, "1") == -1, "node 39 write reports unsupported");
    check(backend.commands.empty(), "unsupported nodes never write the command node");

    // Fingerprint nodes that the panel cannot back still pin the rectangle,
    // but must report failure to the framework.
    check(backend.writeNode(0, 189, "1") == -1, "node 189 write reports unsupported");
    check(backend.commands.size() == 1 &&
                  backend.commands[0] == "set_fod_rect,421,2018,659,2256",
          "unsupported FOD node still pins the rectangle");

    check(backend.writeNode(1, 1, "1") == 0, "device 1 write is a successful no-op");
}

void testFailureStatuses() {
    MockBackend backend;
    backend.statuses.push_back("NOT_APPLICABLE");
    check(backend.writeNode(0, 1, "1") == -1, "NOT_APPLICABLE becomes -1");

    MockBackend failing;
    failing.statuses.push_back("FAIL");
    check(failing.applyFodRect() == false, "FAIL status is not success");

    MockBackend timeout;
    timeout.statuses.push_back("RUNNING");
    check(timeout.applyFodRect() == false, "RUNNING timeout is not success");
}

void testStartupRectangle() {
    MockBackend backend;
    check(backend.applyFodRect(), "startup rectangle succeeds");
    check(backend.commands.size() == 1, "startup rectangle sends one command");
    check(backend.commands[0] == "set_fod_rect,421,2018,659,2256",
          "startup command is exactly the required rectangle");
}

}  // namespace

int main() {
    testSupportMatrix();
    testReadsAreEmpty();
    testDoubleTapMapping();
    testScreenOffLowPower();
    testAodWakeReopen();
    testFodPinning();
    testUnsupportedNodes();
    testFailureStatuses();
    testStartupRectangle();

    if (g_failures == 0) {
        std::printf("ALL TESTS PASSED\n");
        return 0;
    }
    std::printf("%d TEST(S) FAILED\n", g_failures);
    return 1;
}
