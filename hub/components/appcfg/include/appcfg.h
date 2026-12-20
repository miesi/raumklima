// Device settings: defaults at build time, overrides in NVS, set on the console.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APPCFG_TZ_DEFAULT "CET-1CEST,M3.5.0,M10.5.0/3"
#define APPCFG_NTP_MAX 2
#define APPCFG_INTERVAL_MIN 10      // s, display and Carbon
#define APPCFG_INTERVAL_MAX 3600
#define APPCFG_INTERVAL_DEFAULT 60
#define APPCFG_CARBON_PORT 2003     // Graphite plaintext protocol
#define APPCFG_COLLECTD_PORT 25826  // collectd network protocol (UDP)
// carbon_proto: Graphite plaintext (TCP) or collectd network protocol (UDP), docs/plan.md
#define APPCFG_CARBON_GRAPHITE 0
#define APPCFG_CARBON_COLLECTD 1
// carbon_sec (collectd only): SecurityLevel None, Sign, Encrypt of the collectd network plugin
#define APPCFG_SEC_NONE 0
#define APPCFG_SEC_SIGN 1
#define APPCFG_SEC_ENCRYPT 2
#define APPCFG_CARBON_PREFIX "raumklima"
#define APPCFG_SYSLOG_PORT 514
#define APPCFG_KNX_INTERVAL_MIN 240 // s, KNX send interval (Thomas: low load on the 9600 bit/s TP line)
#define APPCFG_KNX_INTERVAL_MAX 3600
#define APPCFG_KNX_INTERVAL_DEFAULT 300
#define APPCFG_KNX_IA_DEFAULT 0xFFFA // 15.15.250; set the real one with "knx address"
// role: only the primary hub sends to Carbon and KNX and answers KNX reads
#define APPCFG_ROLE_PRIMARY 0
#define APPCFG_ROLE_SECONDARY 1

// syslog severities (RFC 5424) used as the level threshold
#define APPCFG_SEV_ERROR 3
#define APPCFG_SEV_WARNING 4
#define APPCFG_SEV_INFO 6
#define APPCFG_SEV_DEBUG 7

typedef struct {
    char hostname[33];          // DHCP option 12, max 32 chars, [a-z0-9-]
    char wifi_ssid[33];
    char wifi_psk[65];          // WPA2/WPA3 personal: 8..63 chars passphrase or 64 hex
    char tz[64];                // POSIX TZ string, display only; timestamps off-device are UTC
    char ntp[APPCFG_NTP_MAX][64]; // empty = DHCP option 42 with built-in fallback
    uint16_t display_s;         // display refresh interval
    uint16_t carbon_s;          // Carbon send interval
    char carbon_host[64];       // empty = Carbon off; name or address literal
    uint16_t carbon_port;
    char carbon_prefix[48];     // path: <prefix>.<hostname>.<instance>.<quantity>
    uint8_t carbon_proto;       // APPCFG_CARBON_*
    uint8_t carbon_sec;         // APPCFG_SEC_* (collectd)
    char carbon_user[32];       // collectd: user name of the AuthFile of the receiver
    char carbon_pass[65];       // collectd: password; never printed
    bool prefer_v4;             // Carbon and syslog: default IPv6 first, IPv4 second
    char syslog_host[64];       // empty = syslog off
    uint16_t syslog_port;
    bool syslog_tcp;            // false = UDP (RFC 5426), true = TCP (RFC 6587 octet counting)
    uint8_t syslog_level;       // APPCFG_SEV_*: send this severity and more severe ones
    uint8_t role;               // APPCFG_ROLE_*
    bool knx_on;                // KNXnet/IP routing: listen (all hubs), send (primary only)
    uint16_t knx_ia;            // individual address, source of the telegrams
    uint16_t knx_s;             // KNX send interval
} appcfg_t;

// Initialises NVS and loads settings. Call once, early.
esp_err_t appcfg_init(void);

// Thread-safe copy of the current (possibly unsaved) settings.
void appcfg_get(appcfg_t *out);

// Setters validate and change the running config; appcfg_save() makes them persistent.
esp_err_t appcfg_set_hostname(const char *name);
esp_err_t appcfg_set_wifi(const char *ssid, const char *psk);
esp_err_t appcfg_set_tz(const char *tz);
esp_err_t appcfg_set_ntp(const char *s1, const char *s2);   // both NULL = back to DHCP/fallback
// APPCFG_INTERVAL_MIN..MAX; 0 = keep the current value
esp_err_t appcfg_set_intervals(int display_s, int carbon_s);
// host NULL or "" = off; port 0 = default; prefix NULL = keep
esp_err_t appcfg_set_carbon(const char *host, int port, const char *prefix);
// APPCFG_CARBON_*; the port changes to the default of the protocol if it was the other default
esp_err_t appcfg_set_carbon_protocol(int proto);
// APPCFG_SEC_*; user NULL = keep (1..31 characters, [A-Za-z0-9_.-])
esp_err_t appcfg_set_carbon_security(int sec, const char *user);
// 1..64 printable characters
esp_err_t appcfg_set_carbon_password(const char *pw);
void appcfg_set_prefer_v4(bool v4);
esp_err_t appcfg_set_syslog(const char *host, int port, bool tcp);
esp_err_t appcfg_set_syslog_level(int severity);
esp_err_t appcfg_set_role(int role);
void appcfg_set_knx_on(bool on);
void appcfg_set_knx_ia(uint16_t ia);
esp_err_t appcfg_set_knx_interval(int s);   // APPCFG_KNX_INTERVAL_MIN..MAX

// Erases of the NVS pages since the last erase-flash, from the page headers (docs/plan.md "Wear
// counters of the hub"). *pages = pages of the partition. Returns false if it cannot read them.
bool appcfg_nvs_erases(uint32_t *erases, int *pages);

bool appcfg_dirty(void);
esp_err_t appcfg_save(void);

// Erases the whole NVS partition (settings, BSEC state). Caller reboots.
esp_err_t appcfg_factory_reset(void);

// True when WLAN credentials came from wlan.config at build time and NVS has none.
bool appcfg_wifi_from_build(void);

#ifdef __cplusplus
}
#endif
