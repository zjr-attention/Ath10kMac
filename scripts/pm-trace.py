#!/usr/bin/env python3
"""Read only Ath10k PM diagnostics, decode B.3a/B.3a.1 history, no sudo required."""
import re
import struct
import subprocess
import sys

NAMES = (
    "BeforeSuperStart AfterSuperStart BeforePMInit AfterPMInit AfterJoin "
    "RegisterResult InitialRequestResult RuntimeSample PolicyMakerEnter PolicyMakerReturn "
    "PriorityRoot GeneralRoot ProviderInterest ProviderWill ProviderDid SetStateEnter "
    "SetStateReturn Stop GeneralRegistration ProviderDeregister PriorityCapability "
    "BeforeNetworkAttach AfterNetworkAttach AfterRegisterRequest AfterInitialRequest InitialOnSample "
    "PowerDispatchEnter PowerDispatchReturn"
).split()
SNAPSHOTS = {1, 2, 3, 4, 5, 8, 22, 23, 24, 25, 26}
# Match only a standalone registry property, not nested class-count dictionaries.
PROPERTY = re.compile(
    r'^\s*(?:\|\s*)*"(Ath10k(?:PM\w*|Power\w*|Recovery\w*|DMAQuarantine|WMIRuntimePrepared|WMIRuntimeActive|RuntimeArmingResult))"\s*=\s*(.*)$'
)
UNKNOWN_STATES = {"4294967295", "18446744073709551615", "-1"}
ROOT_MESSAGES = {
    0xE0034100: "kIOPMMessageClamshellStateChange",
    0xE0034150: "kIOPMMessageDriverAssertionsChanged",
    0xE0000340: "kIOMessageSystemCapabilityChange",
    0xE0000270: "kIOMessageCanSystemSleep",
    0xE0000280: "kIOMessageSystemWillSleep",
    0xE0000290: "kIOMessageSystemWillNotSleep",
    0xE0000320: "kIOMessageSystemWillPowerOn",
    0xE0000300: "kIOMessageSystemHasPoweredOn",
}
RECORD = struct.Struct("<Q6I")


def decode(data):
    if not data or len(data) % RECORD.size or len(data) > 32 * RECORD.size:
        raise ValueError("invalid history length")
    result = []
    for ms, seq, event, a, b, c, reserved in RECORD.iter_unpack(data):
        if reserved:
            raise ValueError("unsupported history record")
        name = NAMES[event - 1] if 1 <= event <= len(NAMES) else f"Unknown({event})"
        if event in SNAPSHOTS:
            state = lambda n: "unknown" if n == 0xFFFFFFFF else str(n)
            detail = f"property-self={bool(a&1)} property-provider={bool(a&2)} self-state={state(b)} provider-state={state(c)}"
        else:
            detail = f"a=0x{a:x} b=0x{b:x} c=0x{c:x}"
        if event == 9:
            detail += f" (policyMaker-is-self={bool(a)} nonnull={bool(b)})"
        if event == 10:
            detail += (
                " (policyMaker result=" + ("success" if a == 0 else "unsupported" if a == 0xE00002C7 else hex(a)) + ")"
            )
        if event in (11, 12) and a in ROOT_MESSAGES:
            detail += " (" + ROOT_MESSAGES[a] + ")"
        result.append(f"  #{seq:03d} uptime={ms}ms {name}: {detail}")
    return result


def main():
    for command in (["sysctl", "kern.boottime"], ["sw_vers"]):
        subprocess.run(command, check=True)
    # Do not print the complete registry, which may contain unrelated device details.
    text = subprocess.check_output(["ioreg", "-p", "IOService", "-l", "-w0"], text=True)
    matched = 0
    for line in text.splitlines():
        m = PROPERTY.match(line)
        if not m:
            continue
        key, value = m.groups()
        matched += 1
        if key in (
            "Ath10kPMEventHistory",
            "Ath10kPMPreviousEventHistory",
            "Ath10kPMStartupHistory",
            "Ath10kPMPreviousStartupHistory",
        ):
            print(key + ":")
            try:
                if not (value.startswith("<") and value.endswith(">")):
                    raise ValueError("expected ioreg hex data")
                print("\n".join(decode(bytes.fromhex(value[1:-1]))))
            except ValueError as e:
                print("  decode failed:", e, file=sys.stderr)
                print(value)
        else:
            if key in ("Ath10kPMCurrentState", "Ath10kPMProviderState") and value.strip() in UNKNOWN_STATES:
                value += " (unknown; not OFF)"
            print(f"{key} = {value}")
    if not matched:
        print("No Ath10k diagnostics found.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
