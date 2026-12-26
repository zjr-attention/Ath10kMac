#!/usr/bin/env python3
"""Compile the production closeControl method against a small WorkLoop model."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ControlPortCloseTests(unittest.TestCase):
    def test_workloop_cleanup_precedes_reservation_release(self):
        source = (ROOT / "src/control/Ath10kUserClient.cpp").read_text(encoding="utf-8")
        start = source.index("void Ath10kPCIDevice::closeControl(")
        end = source.index("IOReturn Ath10kPCIDevice::controlAction(", start)
        method = source[start:end]

        stub = r"""
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
struct OSObject {};
struct IOUserClient {};
using Action = IOReturn (*)(OSObject *, void *, void *, void *, void *);
#define ATH10K_LOG_WARN(...) do { } while (0)

struct MockWorkLoop {
    IOReturn runAction(Action action, OSObject *owner, void *who, void *a, void *b, void *c = nullptr);
};

class Ath10kPCIDevice : public OSObject {
public:
    MockWorkLoop *_wmiWorkLoop = nullptr;
    IOUserClient *_controlPortOwner = nullptr;
    std::vector<std::string> events;
    static IOReturn controlAction(OSObject *, void *, void *, void *, void *);
    void releaseControlPort(IOUserClient *client) {
        events.emplace_back("release");
        if (_controlPortOwner == client)
            _controlPortOwner = nullptr;
    }
    void closeControl(IOUserClient *);
};

IOReturn MockWorkLoop::runAction(Action action, OSObject *owner, void *who, void *a, void *b, void *c) {
    static_cast<Ath10kPCIDevice *>(owner)->events.emplace_back("workloop");
    return action(owner, who, a, b, c);
}
IOReturn Ath10kPCIDevice::controlAction(OSObject *owner, void *who, void *, void *, void *) {
    auto *self = static_cast<Ath10kPCIDevice *>(owner);
    assert(self->_controlPortOwner == who); // reservation remains claimed during cleanup
    self->events.emplace_back("cleanup");
    return kIOReturnSuccess;
}
"""
        main = r"""
int main() {
    IOUserClient oldClient;
    Ath10kPCIDevice device;
    MockWorkLoop loop;
    device._wmiWorkLoop = &loop;
    device._controlPortOwner = &oldClient;

    device.closeControl(&oldClient);
    assert((device.events == std::vector<std::string>{"workloop", "cleanup", "release"}));
    assert(device._controlPortOwner == nullptr);

    device.events.clear();
    device._controlPortOwner = &oldClient;
    device._wmiWorkLoop = nullptr; // service teardown: no further client can be accepted
    device.closeControl(&oldClient);
    assert((device.events == std::vector<std::string>{"release"}));
    assert(device._controlPortOwner == nullptr);
}
"""
        with tempfile.TemporaryDirectory() as temp:
            cpp = Path(temp) / "control_port_close.cpp"
            cpp.write_text(stub + method + main, encoding="utf-8")
            binary = Path(temp) / "control_port_close"
            subprocess.run(
                shlex.split(os.environ.get("CXX", "c++"))
                + ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer", str(cpp), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
