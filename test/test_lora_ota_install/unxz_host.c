// The xz decoder for test_lora_ota_install, built as C like on the device (its sources are not valid C++).
#if __has_include("ota_common/manifest.h")
#define OTA_HOST_EMU 1
#define MESHTASTIC_LORA_OTA 1
#include "../../src/modules/LoraOta/OtaUnxz.c"
#endif
