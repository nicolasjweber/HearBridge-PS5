/* aap.c - Apple Accessory Protocol (L2CAP PSM 0x1001) battery reporting. */
#include "aap.h"

#include <stdio.h>
#include <string.h>

static const unsigned char k_handshake[16] = {
    0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static const unsigned char k_features[14] = {
    0x04, 0x00, 0x04, 0x00, 0x4D, 0x00, 0xFF, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static const unsigned char k_req_notif[10] = {
    0x04, 0x00, 0x04, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF
};

static void say(aap_state *a, const char *msg)
{
    if (a && a->log && msg) a->log(msg);
}

static void tx(aap_state *a, const unsigned char *p, int n)
{
    if (a && a->send && p && n > 0) a->send(a->ud, p, n);
}

static void send_subscribe(aap_state *a)
{
    if (!a || a->subscribed) return;
    tx(a, k_features, (int)sizeof k_features);
    tx(a, k_req_notif, (int)sizeof k_req_notif);
    a->subscribed = 1;
}

void aap_init(aap_state *a, aap_send_fn send, void *ud, aap_log_fn log)
{
    if (!a) return;
    memset(a, 0, sizeof *a);
    a->send = send;
    a->ud = ud;
    a->log = log;
    a->left.pct = a->left.chg = -1;
    a->right.pct = a->right.chg = -1;
    a->kase.pct = a->kase.chg = -1;
    a->single.pct = a->single.chg = -1;
    a->battery = -1;
    a->battery_chg = -1;
    a->ear_pri = a->ear_sec = -1;
}

void aap_on_open(aap_state *a, long now_ms)
{
    if (!a) return;
    a->open = 1;
    a->handshaked = 0;
    a->subscribed = 0;
    a->t_open = now_ms;
    tx(a, k_handshake, (int)sizeof k_handshake);
    say(a, "aap: channel open, sent handshake");
}

void aap_tick(aap_state *a, long now_ms)
{
    if (!a || !a->open || a->subscribed) return;
    if (now_ms - a->t_open >= 600) {
        send_subscribe(a);
        say(a, "aap: no handshake ack, requesting battery notifications anyway");
    }
}

static aap_cell *pick_cell(aap_state *a, unsigned comp)
{
    switch (comp) {
    case AAP_COMP_SINGLE: return &a->single;
    case AAP_COMP_RIGHT:  return &a->right;
    case AAP_COMP_LEFT:   return &a->left;
    case AAP_COMP_CASE:   return &a->kase;
    default:              return NULL;
    }
}

static void recompute_summary(aap_state *a)
{
    if (a->single.pct >= 0) {
        a->battery = a->single.pct;
        a->battery_chg = a->single.chg;
    } else if (a->left.pct >= 0 && a->right.pct >= 0) {
        a->battery = a->left.pct < a->right.pct ? a->left.pct : a->right.pct;
        a->battery_chg = (a->left.chg == 1 && a->right.chg == 1) ? 1 : 0;
    } else if (a->left.pct >= 0) {
        a->battery = a->left.pct;
        a->battery_chg = a->left.chg;
    } else if (a->right.pct >= 0) {
        a->battery = a->right.pct;
        a->battery_chg = a->right.chg;
    } else {
        a->battery = -1;
        a->battery_chg = -1;
    }
}

static void log_summary(aap_state *a)
{
    char m[96];
    if (!a->log) return;
    if (a->single.pct >= 0 && a->left.pct < 0 && a->right.pct < 0 && a->kase.pct < 0) {
        snprintf(m, sizeof m, "aap: battery %d%%", a->single.pct);
        say(a, m);
        return;
    }
    if (a->left.pct >= 0 || a->right.pct >= 0 || a->kase.pct >= 0) {
        char ls[16] = "-", rs[16] = "-", cs[16] = "-";
        if (a->left.pct >= 0) snprintf(ls, sizeof ls, "%d%%", a->left.pct);
        if (a->right.pct >= 0) snprintf(rs, sizeof rs, "%d%%", a->right.pct);
        if (a->kase.pct >= 0) snprintf(cs, sizeof cs, "%d%%", a->kase.pct);
        snprintf(m, sizeof m, "aap: battery L %s R %s Case %s", ls, rs, cs);
        say(a, m);
    }
}

static const char *ear_name(int v)
{
    switch (v) {
    case AAP_EAR_IN_EAR:       return "in-ear";
    case AAP_EAR_OUT:          return "out";
    case AAP_EAR_IN_CASE:      return "in-case";
    case AAP_EAR_DISCONNECTED: return "disconnected";
    default:                   return "other";
    }
}

static void log_unknown(aap_state *a, const unsigned char *d, int len)
{
    char m[96];
    int i, pos, cap;
    if (!a->log || a->unk_logged >= 64) return;
    a->unk_logged++;
    pos = snprintf(m, sizeof m, "aap: rx (%d B):", len);
    cap = len < 16 ? len : 16;
    for (i = 0; i < cap && pos > 0 && (size_t)pos + 4 < sizeof m; i++)
        pos += snprintf(m + pos, sizeof m - (size_t)pos, " %02x", d[i]);
    say(a, m);
}

void aap_input(aap_state *a, const unsigned char *d, int len)
{
    int i, count;
    aap_cell prev_l, prev_r, prev_k, prev_s;
    int prev_b, prev_bc, any = 0;

    if (!a || !d || len < 4) return;

    /* Handshake ACK: 01 00 04 00 ... */
    if (d[0] == 0x01 && d[1] == 0x00 && d[2] == 0x04 && d[3] == 0x00) {
        a->handshaked = 1;
        if (!a->subscribed) {
            send_subscribe(a);
            say(a, "aap: handshake ok, requested battery notifications");
        }
        return;
    }

    /* Ear detection: 04 00 04 00 06 00 <primary> <secondary> */
    if (len >= 8 && d[0] == 0x04 && d[1] == 0x00 && d[2] == 0x04 &&
        d[3] == 0x00 && d[4] == 0x06 && d[5] == 0x00) {
        int pri = d[6], sec = d[7];
        if (pri != a->ear_pri || sec != a->ear_sec) {
            char m[96];
            snprintf(m, sizeof m, "aap: ear primary=%s (%#x) secondary=%s (%#x)",
                     ear_name(pri), (unsigned)pri, ear_name(sec), (unsigned)sec);
            say(a, m);
            a->ear_pri = pri;
            a->ear_sec = sec;
        }
        if (pri != AAP_EAR_IN_EAR || sec != AAP_EAR_IN_EAR) {
            a->ear_away = 1;
        } else if (a->ear_away) {
            a->ear_away = 0;
            a->bud_away = 0;
            a->resync_pending = 1;
            say(a, "aap: both buds back in ear, scheduling stream resync");
        }
        return;
    }

    /* Battery notification: 04 00 04 00 04 00 <count> ... */
    if (len < 7 || d[0] != 0x04 || d[1] != 0x00 || d[2] != 0x04 ||
        d[3] != 0x00 || d[4] != 0x04 || d[5] != 0x00) {
        log_unknown(a, d, len);
        return;
    }

    prev_l = a->left;
    prev_r = a->right;
    prev_k = a->kase;
    prev_s = a->single;
    prev_b = a->battery;
    prev_bc = a->battery_chg;

    count = d[6];
    for (i = 0; i < count && 7 + (i + 1) * 5 <= len; i++) {
        const unsigned char *b = d + 7 + i * 5;
        unsigned comp = b[0];
        unsigned level = b[2];
        unsigned status = b[3];
        aap_cell *cell = pick_cell(a, comp);
        if (!cell) continue;
        any = 1;
        if (status == AAP_STAT_DISCONNECTED || level > 100 ||
            (status == AAP_STAT_UNKNOWN && level == 0)) {
            cell->pct = -1;
            cell->chg = -1;
        } else {
            cell->pct = (int)level;
            cell->chg = (status == AAP_STAT_CHARGING) ? 1 :
                        (status == AAP_STAT_DISCHARGING ? 0 : -1);
        }
    }
    if (!any) return;

    recompute_summary(a);
    a->battery_seq++;
    if (memcmp(&prev_l, &a->left, sizeof prev_l) ||
        memcmp(&prev_r, &a->right, sizeof prev_r) ||
        memcmp(&prev_k, &a->kase, sizeof prev_k) ||
        memcmp(&prev_s, &a->single, sizeof prev_s) ||
        prev_b != a->battery || prev_bc != a->battery_chg) {
        log_summary(a);
    }
    if (a->single.pct < 0) {
        int both_active = (a->left.pct >= 0 && a->left.chg == 0 &&
                           a->right.pct >= 0 && a->right.chg == 0);
        int one_away = ((a->left.pct >= 0 && a->left.chg == 0) &&
                        (a->right.pct < 0 || a->right.chg == 1)) ||
                       ((a->right.pct >= 0 && a->right.chg == 0) &&
                        (a->left.pct < 0 || a->left.chg == 1));
        if (both_active) {
            if (a->bud_away) {
                a->bud_away = 0;
                a->ear_away = 0;
                a->resync_pending = 1;
                say(a, "aap: both buds active again, scheduling stream resync");
            }
            a->bud_seen_both = 1;
        } else if (a->bud_seen_both && one_away) {
            a->bud_away = 1;
        }
    }
}

int aap_take_resync(aap_state *a)
{
    if (!a || !a->resync_pending) return 0;
    a->resync_pending = 0;
    return 1;
}

static int ci_contains(const char *hay, const char *needle)
{
    size_t i, nlen;
    if (!hay || !needle) return 0;
    nlen = strlen(needle);
    if (!nlen) return 1;
    for (; *hay; hay++) {
        for (i = 0; i < nlen; i++) {
            char a = hay[i], b = needle[i];
            if (!a) return 0;
            if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
            if (a != b) break;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

int aap_name_hint(const char *name)
{
    if (!name || !name[0]) return 0;
    return ci_contains(name, "airpods") ||
           ci_contains(name, "beats") ||
           ci_contains(name, "powerbeats");
}
