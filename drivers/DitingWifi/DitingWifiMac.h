/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Station address rules, shared by DitingWifiPlatform.cpp, DitingAth11k.c and the host test. */
#ifndef DITING_WIFI_MAC_H
#define DITING_WIFI_MAC_H

static inline int pong_wifi_mac_hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Unicast and not zero. 00:03:7f is Atheros's own block: what the firmware reports when no address was provisioned. */
static inline int pong_wifi_mac_real(const unsigned char m[6]) {
    if ((m[0] & 1) || !(m[0] | m[1] | m[2] | m[3] | m[4] | m[5])) return 0;
    return !(m[0] == 0x00 && m[1] == 0x03 && m[2] == 0x7f);
}

/* "aabbccddeeff" or "aa:bb:cc:dd:ee:ff"; 0 on success. */
static inline int pong_wifi_mac_parse(const char *s, unsigned char out[6]) {
    unsigned char m[6];
    for (int i = 0; i < 6; ++i) {
        if (i && *s == ':') ++s;
        const int hi = pong_wifi_mac_hex(s[0]), lo = hi < 0 ? -1 : pong_wifi_mac_hex(s[1]);
        if (lo < 0) return -1;
        m[i] = (unsigned char)(hi << 4 | lo);
        s += 2;
    }
    if (*s || (m[0] & 1) || !(m[0] | m[1] | m[2] | m[3] | m[4] | m[5])) return -1;
    for (int i = 0; i < 6; ++i) out[i] = m[i];
    return 0;
}

/* 02: plus the last 10 hex digits of the UUID in /chosen root-matching; 0 on success. */
static inline int pong_wifi_mac_from_root_matching(const char *text, unsigned long n, unsigned char out[6]) {
    static const char marker[] = "<key>UUID</key><string>";
    const unsigned long size = sizeof marker - 1;
    for (unsigned long i = 0; text && i + size + 36 <= n; ++i) {
        unsigned long k = 0;
        while (k < size && text[i + k] == marker[k]) ++k;
        if (k != size) continue;
        const char *uuid = text + i + size;
        for (int j = 0; j < 36; ++j)
            if ((j == 8 || j == 13 || j == 18 || j == 23) ? uuid[j] != '-' : pong_wifi_mac_hex(uuid[j]) < 0) return -1;
        out[0] = 0x02;
        for (int j = 0; j < 5; ++j)
            out[j + 1] = (unsigned char)(pong_wifi_mac_hex(uuid[26 + 2 * j]) << 4 | pong_wifi_mac_hex(uuid[27 + 2 * j]));
        return 0;
    }
    return -1;
}
#endif
