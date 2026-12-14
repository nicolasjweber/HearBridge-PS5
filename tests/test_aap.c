/* AirPods Apple Accessory Protocol (AAP) battery reporting (host test). */
#include "aap.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, m) do { if (c) printf("ok   %s\n", m); else { printf("FAIL %s\n", m); fails++; } } while (0)

static unsigned char out[16][64];
static int outn[16], nout;
static char logbuf[1024];

static void cap(void *ud, const unsigned char *p, int n)
{
    (void)ud;
    if (nout < 16 && n <= 64) { memcpy(out[nout], p, (size_t)n); outn[nout++] = n; }
}

static void lg(const char *m)
{
    if (strlen(logbuf) + strlen(m) + 2 < sizeof logbuf) {
        strcat(logbuf, m);
        strcat(logbuf, "\n");
    }
}

int main(void)
{
    aap_state a;
    static const unsigned char exp_hs[16] = {
        0x00, 0x00, 0x04, 0x00, 0x01, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const unsigned char exp_feat[14] = {
        0x04, 0x00, 0x04, 0x00, 0x4D, 0x00, 0xFF, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const unsigned char exp_notif[10] = {
        0x04, 0x00, 0x04, 0x00, 0x0F, 0x00, 0xFF, 0xFF, 0xFF, 0xFF
    };

    /* Initial unknown state and handshake on open. */
    aap_init(&a, cap, NULL, lg);
    CHECK(a.battery == -1 && a.battery_chg == -1 &&
          a.left.pct == -1 && a.right.pct == -1 && a.kase.pct == -1 && a.single.pct == -1,
          "init: all battery fields start unknown");

    nout = 0;
    aap_on_open(&a, 1000);
    CHECK(a.open && !a.handshaked && !a.subscribed &&
          nout == 1 && outn[0] == 16 && !memcmp(out[0], exp_hs, 16),
          "open: sends 16-byte AAP handshake");

    /* Handshake ACK triggers feature flags + notification request once. */
    {
        static const unsigned char ack[8] = { 0x01, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00 };
        nout = 0;
        aap_input(&a, ack, (int)sizeof ack);
        CHECK(a.handshaked && a.subscribed && nout == 2 &&
              outn[0] == 14 && !memcmp(out[0], exp_feat, 14) &&
              outn[1] == 10 && !memcmp(out[1], exp_notif, 10),
              "ack: sends feature flags and notification subscription");
        nout = 0;
        aap_input(&a, ack, (int)sizeof ack);
        CHECK(nout == 0, "ack: repeated ACK does not re-subscribe");
    }

    /* Fallback tick after 600 ms without ACK still subscribes. */
    {
        aap_state b;
        aap_init(&b, cap, NULL, lg);
        nout = 0;
        aap_on_open(&b, 1000);
        nout = 0;
        aap_tick(&b, 1500);
        CHECK(!b.subscribed && nout == 0, "tick: waits before 600 ms");
        aap_tick(&b, 1600);
        CHECK(b.subscribed && nout == 2 &&
              outn[0] == 14 && !memcmp(out[0], exp_feat, 14) &&
              outn[1] == 10 && !memcmp(out[1], exp_notif, 10),
              "tick: subscribes after 600 ms if no ACK arrived");
    }

    /* Full 3-component packet: L=85% discharging, R=72% discharging, Case=60% charging. */
    {
        static const unsigned char pkt[22] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03,
            AAP_COMP_LEFT,  0x01, 85, AAP_STAT_DISCHARGING, 0x01,
            AAP_COMP_RIGHT, 0x01, 72, AAP_STAT_DISCHARGING, 0x01,
            AAP_COMP_CASE,  0x01, 60, AAP_STAT_CHARGING,    0x01
        };
        aap_input(&a, pkt, (int)sizeof pkt);
        CHECK(a.left.pct == 85 && a.left.chg == 0 &&
              a.right.pct == 72 && a.right.chg == 0 &&
              a.kase.pct == 60 && a.kase.chg == 1 &&
              a.battery == 72 && a.battery_chg == 0,
              "battery: 3-component L/R/Case decoded with min-bud summary");
    }

    /* Disconnected case (0%, status 0x04) clears case to -1 without touching buds. */
    {
        static const unsigned char pkt[12] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
            AAP_COMP_CASE, 0x01, 0, AAP_STAT_DISCONNECTED, 0x01
        };
        aap_input(&a, pkt, (int)sizeof pkt);
        CHECK(a.kase.pct == -1 && a.kase.chg == -1 &&
              a.left.pct == 85 && a.right.pct == 72 && a.battery == 72,
              "battery: disconnected case clears case only (no fake 0%)");
    }

    /* Partial 1-component delta updates Right without wiping Left. */
    {
        static const unsigned char pkt[12] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
            AAP_COMP_RIGHT, 0x01, 70, AAP_STAT_CHARGING, 0x01
        };
        aap_input(&a, pkt, (int)sizeof pkt);
        CHECK(a.left.pct == 85 && a.right.pct == 70 && a.right.chg == 1 &&
              a.battery == 70 && a.battery_chg == 0,
              "battery: partial delta preserves Left and updates Right");
    }

    /* Sentinel 0xFF and unknown-zero clear target cell rather than reporting invalid %. */
    {
        static const unsigned char pkt[17] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x02,
            AAP_COMP_LEFT,  0x01, 0xFF, AAP_STAT_UNKNOWN, 0x01,
            AAP_COMP_RIGHT, 0x01, 0x00, AAP_STAT_UNKNOWN, 0x01
        };
        aap_input(&a, pkt, (int)sizeof pkt);
        CHECK(a.left.pct == -1 && a.right.pct == -1 && a.battery == -1,
              "battery: sentinel 0xFF and unknown-0 clear stale percentages");
    }

    /* AirPods Max single component. */
    {
        aap_state m;
        static const unsigned char pkt[12] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
            AAP_COMP_SINGLE, 0x01, 92, AAP_STAT_DISCHARGING, 0x01
        };
        aap_init(&m, cap, NULL, lg);
        aap_input(&m, pkt, (int)sizeof pkt);
        CHECK(m.single.pct == 92 && m.single.chg == 0 &&
              m.battery == 92 && m.battery_chg == 0 &&
              m.left.pct == -1 && m.right.pct == -1 && m.kase.pct == -1,
              "battery: single-unit AirPods Max decoded");
    }

    /* Truncated packet and unknown opcode do not read past len or corrupt state. */
    {
        aap_state t;
        static const unsigned char trunc[14] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x03,
            AAP_COMP_LEFT, 0x01, 55, AAP_STAT_DISCHARGING, 0x01,
            AAP_COMP_RIGHT, 0x01
        };
        static const unsigned char other[8] = {
            0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x01, 0x02
        };
        aap_init(&t, cap, NULL, lg);
        aap_input(&t, trunc, (int)sizeof trunc);
        CHECK(t.left.pct == 55 && t.right.pct == -1 && t.battery == 55,
              "safety: truncated entry stops at packet length cleanly");
        aap_input(&t, other, (int)sizeof other);
        CHECK(t.left.pct == 55 && t.battery == 55 && t.battery_seq == 1,
              "safety: non-battery AAP opcode ignored without altering state");
    }

    /* Name hint helper. */
    CHECK(aap_name_hint("AirPods Pro") && aap_name_hint("Nicolas's airpods") &&
          aap_name_hint("Beats Fit Pro") && aap_name_hint("Powerbeats Pro"),
          "hint: matches AirPods / Beats / Powerbeats case-insensitively");
    CHECK(!aap_name_hint("WH-1000XM5") && !aap_name_hint("Xbox Wireless Headset") &&
          !aap_name_hint("") && !aap_name_hint(NULL),
          "hint: rejects non-Apple headsets and NULL/empty");

    printf(fails ? "FAILED (%d)\n" : "all passed (0 failed)\n", fails);
    return fails != 0;
}
