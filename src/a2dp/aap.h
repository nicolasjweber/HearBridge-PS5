/* aap.h - Apple Accessory Protocol (L2CAP PSM 0x1001) battery reporting.
 *
 * AirPods and Beats headsets open or accept an L2CAP channel on PSM 0x1001.
 * After a 16-byte handshake and notification subscription, they push binary
 * battery packets (opcode 0x04 0x00) with per-component levels (Left, Right,
 * Case, or single-unit for AirPods Max). Pure: frames go out through the
 * send callback. */
#ifndef HEARBRIDGE_AAP_H
#define HEARBRIDGE_AAP_H

#define AAP_COMP_SINGLE 0x01
#define AAP_COMP_RIGHT  0x02
#define AAP_COMP_LEFT   0x04
#define AAP_COMP_CASE   0x08

#define AAP_STAT_UNKNOWN      0x00
#define AAP_STAT_CHARGING     0x01
#define AAP_STAT_DISCHARGING  0x02
#define AAP_STAT_DISCONNECTED 0x04

#define AAP_EAR_IN_EAR       0x00
#define AAP_EAR_OUT          0x01
#define AAP_EAR_IN_CASE      0x02
#define AAP_EAR_DISCONNECTED 0x03

typedef void (*aap_send_fn)(void *ud, const unsigned char *p, int n);
typedef void (*aap_log_fn)(const char *msg);

typedef struct {
    int pct;   /* 0..100, -1 unknown */
    int chg;   /* 1 charging, 0 discharging, -1 unknown */
} aap_cell;

typedef struct {
    aap_send_fn send;
    void *ud;
    aap_log_fn log;
    int open;
    int handshaked;
    int subscribed;
    long t_open;
    aap_cell left, right, kase, single;
    int battery;     /* summary 0..100, -1 unknown */
    int battery_chg; /* summary 1/0/-1 */
    int battery_seq;
    int ear_pri, ear_sec;   /* AAP_EAR_* or -1 unknown */
    int ear_away;           /* 1 = saw a bud out / in-case / disconnected */
    int bud_seen_both;      /* 1 = saw both L and R present and discharging */
    int bud_away;           /* 1 = saw L or R disconnected or charging */
    int resync_pending;     /* 1 = both buds returned; consume via aap_take_resync() */
    int unk_logged;         /* cap on unknown-opcode debug lines per link */
} aap_state;

void aap_init(aap_state *a, aap_send_fn send, void *ud, aap_log_fn log);
void aap_on_open(aap_state *a, long now_ms);
void aap_input(aap_state *a, const unsigned char *d, int len);
void aap_tick(aap_state *a, long now_ms);
int  aap_take_resync(aap_state *a);
int  aap_name_hint(const char *name);

#endif
