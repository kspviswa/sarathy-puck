#pragma once

#include <stdbool.h>

#include "nvs_config.h"

void wifi_netif_init_once(void);

/** Start SoftAP + captive-style HTTP portal (192.168.4.1). Blocks until saved, then reboots. */
void wifi_provision_run_portal(void);

/** Connect STA using credentials from NVS. Returns false after retries exhausted. */
bool wifi_sta_connect(const satellites_config_t *cfg, int timeout_sec);