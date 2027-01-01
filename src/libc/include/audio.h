#ifndef AUDIO_H
#define AUDIO_H

#include <sys/types.h>

/*
 * audio.h — userspace PCM audio API.
 *
 * audio_write() adds mono 8-bit unsigned samples to what the sound card will play. They
 * are at the rate that audio_set_format() has set, or 22050 Hz.
 *
 * Returns how many were taken, which is fewer than `count` when the buffer is full, or -1.
 * errno is ENODEV if there is no sound card.
 */
ssize_t audio_write(const void *buf, size_t count);

/* Stop playback and silence the output. */
int audio_stop(void);

/* Set the playback sample rate in Hz. Takes effect on the next write. */
int audio_set_format(unsigned int rate_hz);

#endif
