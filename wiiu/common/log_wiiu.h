/* SPDX-License-Identifier: GPL-2.0-or-later (Wii U port of Kronos, from the Yabause Wii U port; see yabause/COPYING) */
/* Log of the Wii U frontends: lines "[kronos +s.ms] ..." to the Cafe log and, once the network is up, over UDP
 * (port 4405; the "[kronos" tag tells it apart from other apps logging there).
 * The player's release build (KR_RELEASE=1) logs nothing: these are empty and log_wiiu.c is not linked. */
#ifndef LOG_WIIU_H
#define LOG_WIIU_H
#if KR_RELEASE
static inline void log_wiiu_open(void) {}
static inline void log_wiiu_net(int wait_ms) { (void)wait_ms; }
static inline void log_wiiu_close(void) {}
static inline void blog(const char *fmt, ...) { (void)fmt; }
static inline void log_wiiu_sd_open(const char *path) { (void)path; }
static inline void log_wiiu_sd_close(void) {}
static inline void log_wiiu_heartbeat_start(int period_s, int stall_s, void (*status)(char *buf, unsigned size, unsigned *progress)) { (void)period_s; (void)stall_s; (void)status; }
static inline void log_wiiu_heartbeat_stop(void) {}
#else
void log_wiiu_open(void);		/* Cafe log; the times of the lines count from here */
void log_wiiu_net(int wait_ms);		/* waits up to wait_ms for the network, then starts the UDP log */
void log_wiiu_close(void);
void blog(const char *fmt, ...);
/* measurement lines (RESULT, STATS, LEDGER, CORES, GPU, GXR, samp, ...) also appended to a file on the card until
 * log_wiiu_sd_close (fsync there) */
void log_wiiu_sd_open(const char *path);
void log_wiiu_sd_close(void);
/* a heartbeat thread (core 2): every period_s seconds an "HB <status>" line (UDP, Cafe log, card) and the card log
 * flushed to the card (fflush + fsync: a power-off then loses at most one period); a "WATCHDOG" line when status()'s
 * progress count has not moved for stall_s seconds. status() runs on that thread: it only reads. */
void log_wiiu_heartbeat_start(int period_s, int stall_s, void (*status)(char *buf, unsigned size, unsigned *progress));
void log_wiiu_heartbeat_stop(void);
#endif
#endif
