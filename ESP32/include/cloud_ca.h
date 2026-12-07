#pragma once
// Generated locally by scripts/prepare_cloud_ca.py. Empty = fail closed.
#if __has_include("cloud_ca_local.h")
#include "cloud_ca_local.h"
#else
static const char MQTT_ROOT_CA[] = "";
static const char DISCORD_ROOT_CA[] = "";
#endif
