#include "accessories.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    accessory_config cfg = ACCESSORY_DEFAULTS;
    chassis_config base = CHASSIS_DEFAULTS;
    base.mode = BASE_SERVO;
    assert(!accessory_set(&cfg, "headlight.enabled", "on"));
    assert(!accessory_set(&cfg, "headlight.pin", "20"));
    assert(accessory_validate(&cfg, &base));
    assert(!accessory_set(&cfg, "headlight.pin", "2"));
    assert(!accessory_set(&cfg, "outputs", "[{\"name\":\"Work light\",\"type\":\"pwm\",\"pin\":5}]"));
    assert(!accessory_validate(&cfg, &base));
    assert(accessory_set(&cfg, "outputs", "[{\"name\":\"bad\",\"pin\":5,\"type\":\"other\"}]"));
    assert(cfg.count == 1 && !strcmp(cfg.outputs[0].name,"Work light"));
    assert(!accessory_set(&cfg, "laser.pin", "5"));
    assert(!accessory_set(&cfg, "laser.enabled", "on"));
    assert(accessory_validate(&cfg, &base));
    assert(!accessory_set(&cfg, "laser.enabled", "off"));
    assert(!accessory_validate(&cfg, &base));
    assert(!accessory_set(&cfg, "outputs", "[{\"name\":\"Arm\",\"type\":\"servo\",\"pin\":23}]"));
    assert(!accessory_validate(&cfg, &base));
    cJSON *doc=accessory_document(&cfg);
    accessory_config copy=ACCESSORY_DEFAULTS;
    assert(!accessory_parse(&copy,doc) && copy.outputs[0].enabled && copy.headlight.enabled);
    assert(copy.outputs[0].type == OUTPUT_SERVO && copy.outputs[0].pin == 23);
    assert(!chassis_set(&base, "standalone.inputs.voltageMonitor", "on"));
    assert(!accessory_set(&cfg, "outputs", "[{\"name\":\"Conflict\",\"type\":\"toggle\",\"pin\":49}]"));
    assert(accessory_validate(&cfg, &base));
    assert(!chassis_set(&base, "standalone.inputs.voltageMonitor", "off"));
    assert(!accessory_validate(&cfg, &base));
    assert(!chassis_set(&base, "standalone.driver", "drv8833"));
    assert(wheel_pwm_channels(&base) == 4);
    cJSON *config = chassis_document(&base, false);
    cJSON *standalone = cJSON_GetObjectItem(config, "standalone");
    cJSON *drv = cJSON_GetObjectItem(standalone, "drv8833");
    cJSON_SetNumberValue(cJSON_GetObjectItem(drv, "ain1"), 20);
    assert(!chassis_parse(&base, config));
    assert(base.driver == DRIVE_DRV8833 && base.in1 == 20);
    const char *owners[55] = {0};
    assert(!chassis_pins(&base, owners) && owners[20] && !owners[21]);
    cfg.tilt.enabled = true;
    cfg.count = 4;
    int pins[] = {5, 21, 22, 23};
    for (int i = 0; i < cfg.count; i++)
        cfg.outputs[i] = (custom_output){.enabled=true, .type=OUTPUT_SERVO, .pin=pins[i]};
    assert(accessory_validate(&cfg, &base));
    cfg.count--;
    assert(!accessory_validate(&cfg, &base));
    cJSON_Delete(config);
    cJSON_Delete(doc);
    return 0;
}
