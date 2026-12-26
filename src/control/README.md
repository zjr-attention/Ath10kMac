# Control channel

`Ath10kUserClient.cpp` lives here as the user-client/control boundary. Its protocol
contract remains in `src/shared/Ath10kControl.hpp`; authorization and WorkLoop routing
semantics are intentionally unchanged in this step.
