#pragma once
#include "cJSON.h"
#include "esp_netif.h"

void host_stats_init(esp_netif_t *station);
cJSON *host_stats_sample(void);
void host_stats_reset_interval(void);
