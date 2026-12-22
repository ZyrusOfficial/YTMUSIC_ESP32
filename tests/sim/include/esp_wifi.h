// Fake esp_wifi: power-save hook is a no-op in the simulator.
#pragma once
#define WIFI_PS_MIN_MODEM 1
inline int esp_wifi_set_ps(int) { return 0; }
