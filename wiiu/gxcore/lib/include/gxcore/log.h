/* gxcore log: one sink for every module's lines (device, programs, stream, owner thread). Any thread. */
#ifndef GXCORE_LOG_H
#define GXCORE_LOG_H
#ifdef __cplusplus
extern "C" {
#endif

/* fn gets one line without '\n'. NULL = default (stderr; Wii U: OSReport). Set it before other gxc calls. */
void gxc_set_log(void (*fn)(const char *line));
void gxc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
#endif
