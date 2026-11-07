/*
 * secrets.example.h - copy to include/secrets.h (git-ignored, never commit
 * it) and fill in your values. config.h includes secrets.h when it exists.
 */
#pragma once

/* The network the bin joins. */
#define SMARTBIN_WIFI_STA_SSID "your-network-name"
#define SMARTBIN_WIFI_STA_PASSWORD "your-network-password"

/* Password of the bin's own access point (the fallback): 8-63 characters.
 * Leave this line out for an OPEN access point that anyone nearby can join. */
#define SMARTBIN_WIFI_AP_PASSWORD "change-me-please"
