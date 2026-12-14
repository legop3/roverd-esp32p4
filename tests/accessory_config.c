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
    cJSON_Delete(doc);
    return 0;
}
