# Security (staged)

Reserved for RSN/EAPOL/key-management boundaries shared by the Ethernet-presented
station path and a future Airport adapter. Existing security and supplicant code stays
in `src/shared/` and the legacy kernel headers until key-install and controlled-port
ownership are documented. Never trust a user-space MIC-success flag as kernel
authorization.
