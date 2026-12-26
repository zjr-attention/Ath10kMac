IOReturn Ath10kPCIDevice::generalPowerObserver(void *target, void *, UInt32 message, IOService *, void *, vm_size_t size)
{
    auto *self = OSDynamicCast(Ath10kPCIDevice, static_cast<OSObject *>(target));
    if (!self)
        return kIOReturnBadArgument;
    self->pmTraceEvent(Ath10k::PMTraceEvent::GeneralRoot, message, static_cast<UInt32>(size));
    // Kernel notification returnValue starts at zero (XNU IOServicePM.cpp).
    // Do not mutate the message, send a second ACK, veto, or dispatch power work.
    return kIOReturnSuccess;
}
