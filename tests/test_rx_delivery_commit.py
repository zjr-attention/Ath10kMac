import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()


def body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


class RXDeliveryCommitTests(unittest.TestCase):
    def test_network_delivery_occurs_after_refill_and_ring_commit(self):
        service = body(SOURCE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        finish = service.index("finishNetworkRX()")
        for marker in (
            'return "htt-refill-allocation"',
            'return "htt-refill-buffer-sync"',
            'return "htt-refill-ring-sync"',
            'return "htt-refill-index-sync"',
            "s.readIndex =",
            "s.statusRead =",
            "s.pendingMPDUs -= metadataConsumed",
            "--s.pendingMPDUs",
        ):
            self.assertLess(service.index(marker), finish, marker)

    def test_pending_underflow_is_rejected_before_refill_side_effects(self):
        service = body(SOURCE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        guard = min(service.index('return "htt-paddr-pending-underflow"'), service.index('return "htt-rx-pending-underflow"'))
        self.assertLess(guard, service.index("buffer.allocate("))
        self.assertLess(guard, service.index("_httRxRing.syncForDevice()"))

    def test_delivery_is_not_committed_on_refill_failure(self):
        service = body(SOURCE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        finish = service.index("finishNetworkRX()")
        for failure in (
            'return "htt-refill-allocation"',
            'return "htt-refill-address"',
            'return "htt-refill-buffer-sync"',
            'return "htt-refill-ring-sync"',
            'return "htt-refill-index-sync"',
        ):
            self.assertLess(service.index(failure), finish, failure)


if __name__ == "__main__":
    unittest.main()
