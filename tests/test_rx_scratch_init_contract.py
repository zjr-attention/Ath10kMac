import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEVICE = (ROOT / "src/kext/Ath10kPCIDevice.cpp").read_text()


def method_body(source: str, signature: str) -> str:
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
    raise AssertionError(f"unterminated method: {signature}")


class RXScratchInitializationContractTests(unittest.TestCase):
    def test_hot_path_does_not_clear_entire_scratch_or_data_pointer_arrays(self):
        service = method_body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        self.assertNotIn("bzero(&_rxServiceScratch, sizeof(_rxServiceScratch))", service)
        self.assertNotIn("bzero(_rxServiceData, sizeof(_rxServiceData))", service)

    def test_per_batch_state_is_reset_before_processing(self):
        service = method_body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        loop = service.index("while (logical < kServiceBuffers && !last)")
        reset_fields = (
            "firstDescriptorBytes", "firstDescriptorValid", "rxDirect", "rxAssembly",
            "rxChainDrops", "decodeFailures", "lastAttention", "lastDecap",
            "lastDescriptorLength", "lastIndicatedLength", "lastPeer", "lastStatus",
            "decodeFailureValid",
        )
        for field in reset_fields:
            assignment = service.index(f"_rxServiceScratch.{field} =")
            self.assertLess(assignment, loop, field)

    def test_scratch_elements_are_written_before_batch_counts_advance(self):
        service = method_body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        writes = (
            "statuses[logical] =", "peers[logical] =", "peerGenerations[logical] =",
            "lengths[logical] =", "chainCounts[logical] =", "ids[count] =",
            "_rxServiceData[count] =",
        )
        for write in writes:
            self.assertIn(write, service)
        self.assertLess(service.index("ids[count] ="), service.index("++count;"))
        self.assertLess(service.index("_rxServiceData[count] ="), service.index("++count;"))
        self.assertLess(service.index("chainCounts[logical] ="), service.index("++logical;"))

    def test_descriptor_contents_are_consumed_only_when_valid(self):
        service = method_body(DEVICE, "const char *Ath10kPCIDevice::serviceHTTRxOne(")
        self.assertIn("_rxServiceScratch.firstDescriptorValid = false", service)
        consume = service.index("if (_rxServiceScratch.firstDescriptorValid)")
        self.assertLess(service.index("_rxServiceScratch.firstDescriptorValid = true"), consume)
        self.assertIn("bcopy(assembled, _rxServiceScratch.firstDescriptor", service)


if __name__ == "__main__":
    unittest.main()
