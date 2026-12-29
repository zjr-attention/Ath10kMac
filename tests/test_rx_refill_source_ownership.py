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


class RXRefillSourceOwnershipTests(unittest.TestCase):
    def test_allocated_but_uncommitted_replacement_does_not_own_completion_source(self):
        service = body(SOURCE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        allocated = service.index("if (_httRecycled[id].allocated()")
        committed_address = service.index("s.addresses[id] == static_cast<UInt32>(_httRecycled[id].dmaAddress())", allocated)
        pool_fallback = service.index("const UInt32 chunkIndex = Ath10k::httRxChunkOf(id)", committed_address)
        self.assertLess(allocated, committed_address)
        self.assertLess(committed_address, pool_fallback)
        self.assertIn("Allocation is not ownership transfer", service)

    def test_mapping_ownership_changes_only_at_commit(self):
        service = body(SOURCE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        address_publish = service.index("s.addresses[ids[n]] = static_cast<UInt32>(_httRecycled[ids[n]].dmaAddress())")
        pending_clear = service.index("s.addressPending[ids[n]] = false", address_publish)
        read_index_commit = service.index("s.readIndex =")
        self.assertLess(read_index_commit, address_publish)
        self.assertLess(address_publish, pending_clear)
        self.assertLess(service.index('return "htt-refill-allocation"'), address_publish)

    def test_diagnostics_follow_committed_mapping_not_allocation_state(self):
        sample = body(SOURCE, "const char *Ath10kPCIDevice::sampleHTTRxPool(")
        self.assertIn("_httRecycled[i].allocated() &&", sample)
        self.assertIn("_rxSetup.addresses[i] == static_cast<UInt32>(_httRecycled[i].dmaAddress())", sample)


if __name__ == "__main__":
    unittest.main()
