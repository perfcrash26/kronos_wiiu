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
#else
void log_wiiu_open(void);		/* Cafe log; the times of the lines count from here */
void log_wiiu_net(int wait_ms);		/* waits up to wait_ms for the network, then starts the UDP log */
void log_wiiu_close(void);
void blog(const char *fmt, ...);
/* measurement lines (RESULT, STATS, LEDGER, CORES, GPU, GXR, samp, ...) also appended to a file on the card until
 * log_wiiu_sd_close (fsync there) */
void log_wiiu_sd_open(const char *path);
void log_wiiu_sd_close(void);
#endif
#endif
