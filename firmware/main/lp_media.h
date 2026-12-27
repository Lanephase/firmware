#ifndef LP_MEDIA_H
#define LP_MEDIA_H

#include <stdbool.h>
#include <stdint.h>

void lp_media_init(void);
bool lp_media_rtc_read(int64_t *unix_seconds);
bool lp_media_rtc_write(int64_t unix_seconds);

/* Mount writable FAT at /lpstore. A failed mount never formats the card. */
bool lp_media_sd_mount(void);
void lp_media_sd_unmount(void);

#endif
