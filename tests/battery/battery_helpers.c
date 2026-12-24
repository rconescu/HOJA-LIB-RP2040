#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>

#include "drivers/bluetooth/esp32_battery.h"

int main(void)
{
    const uint8_t valid[] = {HLINK_CTRL_HELLO_RSP, HLINK_PROTOCOL_VERSION, 0xB0, 0x05};
    const uint8_t old[] = {HLINK_CTRL_HELLO_RSP, HLINK_PROTOCOL_VERSION, 0xA0, 0x2C};
    assert(esp32_battery_bridge_version(valid, sizeof(valid)) == 0xB005);
    assert(esp32_battery_bridge_version(old, sizeof(old)) == 0);
    assert(esp32_battery_bridge_version(NULL, sizeof(valid)) == 0);
    assert(esp32_battery_bridge_version(valid, 3) == 0);

    assert(esp32_battery_percent(3200) == 0);
    assert(esp32_battery_percent(3450) == 5);
    assert(esp32_battery_percent(4150) == 100);
    for (uint16_t mv = 3000; mv < 4400; ++mv)
        assert(esp32_battery_percent(mv) <= esp32_battery_percent(mv + 1));

    esp32_battery_display_s display = {0};
    assert(!esp32_battery_display_add(NULL, 3790));
    assert(!esp32_battery_display_add(&display, 0));
    assert(!display.initialized);
    assert(esp32_battery_display_add(&display, 3790));
    assert(display.percent == 50);
    assert(esp32_battery_display_add(&display, 4150));
    assert(esp32_battery_display_add(&display, 3800));
    assert(display.percent == 50);
    assert(esp32_battery_display_add(&display, 3670));
    assert(esp32_battery_display_add(&display, 3670));
    assert(display.percent == 20);
    return 0;
}
