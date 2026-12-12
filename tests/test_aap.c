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

    /* Ear detection (0x06 0x00) and battery-rejoin resync + unknown opcode log. */
    {
        aap_state e;
        static const unsigned char ear_both[8] = {
            0x04, 0x00, 0x04, 0x00, 0x06, 0x00, AAP_EAR_IN_EAR, AAP_EAR_IN_EAR
        };
        static const unsigned char ear_case[8] = {
            0x04, 0x00, 0x04, 0x00, 0x06, 0x00, AAP_EAR_IN_EAR, AAP_EAR_IN_CASE
        };
        static const unsigned char ear_disc[8] = {
            0x04, 0x00, 0x04, 0x00, 0x06, 0x00, AAP_EAR_IN_EAR, AAP_EAR_DISCONNECTED
        };
        static const unsigned char unk_pkt[8] = {
            0x04, 0x00, 0x04, 0x00, 0x09, 0x00, 0x01, 0x02
        };
        static const unsigned char bat_both[17] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x02,
            AAP_COMP_LEFT,  0x01, 80, AAP_STAT_DISCHARGING, 0x01,
            AAP_COMP_RIGHT, 0x01, 82, AAP_STAT_DISCHARGING, 0x01
        };
        static const unsigned char bat_case_only[12] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
            AAP_COMP_CASE, 0x01, 90, AAP_STAT_DISCHARGING, 0x01
        };
        static const unsigned char bat_one_chg[12] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
            AAP_COMP_RIGHT, 0x01, 82, AAP_STAT_CHARGING, 0x01
        };
        static const unsigned char bat_r_back[12] = {
            0x04, 0x00, 0x04, 0x00, 0x04, 0x00, 0x01,
            AAP_COMP_RIGHT, 0x01, 83, AAP_STAT_DISCHARGING, 0x01
        };

        logbuf[0] = 0;
        aap_init(&e, cap, NULL, lg);
        aap_input(&e, ear_both, (int)sizeof ear_both);
        CHECK(!aap_take_resync(&e) && e.ear_pri == AAP_EAR_IN_EAR && e.ear_sec == AAP_EAR_IN_EAR,
              "ear: initial both-in-ear does not trigger resync");

        aap_input(&e, ear_case, (int)sizeof ear_case);
        CHECK(!aap_take_resync(&e) && e.ear_sec == AAP_EAR_IN_CASE,
              "ear: one bud in case arms resync without firing yet");

        aap_input(&e, ear_both, (int)sizeof ear_both);
        CHECK(aap_take_resync(&e) == 1 && aap_take_resync(&e) == 0,
              "ear: returning both in-ear from in-case schedules resync once");

        aap_input(&e, ear_disc, (int)sizeof ear_disc);
        CHECK(!aap_take_resync(&e) && e.ear_sec == AAP_EAR_DISCONNECTED,
              "ear: disconnected secondary bud arms resync");
        aap_input(&e, ear_both, (int)sizeof ear_both);
        CHECK(aap_take_resync(&e) == 1 && aap_take_resync(&e) == 0,
              "ear: returning from disconnected schedules resync once");

        /* Battery fallback: L+R discharging -> case delta (ignored) -> R charging -> R discharging. */
        aap_input(&e, bat_both, (int)sizeof bat_both);
        aap_input(&e, bat_case_only, (int)sizeof bat_case_only);
        CHECK(!aap_take_resync(&e),
              "battery resync: case-only update while both active does not trigger resync");
        aap_input(&e, bat_one_chg, (int)sizeof bat_one_chg);
        CHECK(!aap_take_resync(&e) && e.bud_away == 1,
              "battery resync: one bud charging arms resync");
        aap_input(&e, bat_r_back, (int)sizeof bat_r_back);
        CHECK(aap_take_resync(&e) == 1 && aap_take_resync(&e) == 0,
              "battery resync: both discharging again triggers resync once");

        /* Unknown opcode is hex-logged for field diagnostics. */
        aap_input(&e, unk_pkt, (int)sizeof unk_pkt);
        CHECK(strstr(logbuf, "aap: rx (8 B): 04 00 04 00 09 00 01 02") != NULL,
              "unknown opcode: logged as hex bytes");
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
