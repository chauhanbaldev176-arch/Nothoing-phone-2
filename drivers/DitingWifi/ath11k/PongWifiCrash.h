/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the host last told the radio's firmware, and what the firmware's dump says about its own death.
 * Pure code: DitingAth11k.c feeds it, tests/test_pong_wifi.py runs it. No addresses, names or keys are kept. */
#ifndef PONG_WIFI_CRASH_H
#define PONG_WIFI_CRASH_H

struct wifi_command { char kind; unsigned id, bytes, words, word[3]; unsigned long long ms; };   /* kind: w WMI, h HTT, e WMI event */
struct wifi_commands { struct wifi_command last[12]; unsigned count; };

static void wifi_command_add(struct wifi_commands *r, char kind, unsigned id, unsigned bytes, const unsigned *word, unsigned words,
                             unsigned long long ms)
{
    struct wifi_command *c = &r->last[r->count++ % 12];
    c->kind = kind; c->id = id; c->bytes = bytes; c->ms = ms; c->words = words;
    for (unsigned i = 0; i < words; i++) c->word[i] = word[i];
}

/* Oldest first: "w5008/28 v0 1f=64 -12;" is WMI command 0x5008, 28 bytes, vdev 0, parameter 0x1f = 0x64, 12 ms before `now`. */
static void wifi_commands_text(const struct wifi_commands *r, unsigned long long now, char *out, int n)
{
    int at = 0;
    if (n > 0) out[0] = 0;
    for (unsigned i = r->count > 12 ? r->count - 12 : 0; i < r->count && at < n; i++) {
        const struct wifi_command *c = &r->last[i % 12];
        at += snprintf(out + at, n - at, "%s%c%x/%u", at ? " " : "", c->kind, c->id, c->bytes);
        if (c->words > 0 && at < n) at += snprintf(out + at, n - at, " v%x", c->word[0]);
        if (c->words > 2 && at < n) at += snprintf(out + at, n - at, " %x=%x", c->word[1], c->word[2]);
        if (at < n) at += snprintf(out + at, n - at, " -%llu;", now - c->ms);
    }
}

static int wifi_crash_word(char c)
{ return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

/* The first messages the firmware formatted when it stopped: "Asserted in ...", or "file.c:123...". Its code holds the formats
 * themselves (with %) and the C library's own xdata.c lines: those are not messages. Appends to out, returns how many are in it. */
static int wifi_crash_text(const char *mem, unsigned long n, char *out, int cap, int found)
{
    static const char *const starts[] = { "Asserted in", "PHY M3 Assert" };
    for (unsigned long i = 0; i + 16 < n && found < 3; i++) {
        unsigned long from = n;
        const char c = mem[i];
        if (c == 'A' || c == 'P') {
            for (int k = 0; k < 2; k++) if (!strncmp(mem + i, starts[k], strlen(starts[k]))) from = i;
        } else if (c == '.' && (mem[i + 1] == 'c' || mem[i + 1] == 'h') && mem[i + 2] == ':' && mem[i + 3] >= '0' && mem[i + 3] <= '9') {
            for (from = i; from > 0 && i - from < 40 && wifi_crash_word(mem[from - 1]); from--) { }
            if (from == i || !strncmp(mem + from, "xdata.", 6)) from = n;
        }
        if (from == n) continue;
        unsigned long end = from; int format = 0;
        while (end < n && end - from < 90 && mem[end] >= ' ' && mem[end] < 0x7f) format |= mem[end++] == '%';
        i = end;
        if (format) continue;
        int at = (int)strlen(out);
        snprintf(out + at, cap - at, "%s%.*s", at ? " | " : "", (int)(end - from), mem + from);
        found++;
    }
    return found;
}
#endif
