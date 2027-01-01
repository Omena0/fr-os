# Sound

One program at a time writes sound, as 8-bit unsigned mono samples. `src/kernel/drivers/sound/audio.c` turns them into what the sound card wants, and keeps the card supplied.

| System call | |
|---|---|
| `audio_write(samples, count)` | Add samples. Returns how many were taken, which is fewer when the buffer is full. `ENODEV` without a sound card |
| `audio_stop()` | Stop at once, and forget what has not been played |
| `audio_set_format(rate)` | The rate of the samples, from 4000 to 48000 Hz. It counts from the next start |

`beep` plays a tone.

## Drivers

| Driver | Card | |
|---|---|---|
| `sb16` | Creative Sound Blaster 16 | A [module](../kernel/module-system.md), because it is old hardware. `run.sh` adds the card and asks for the module |

A driver describes its card in a `struct audio_device` (`audio.h`) and calls `audio_register()`. It has two operations:

- `start(dev, ring, rate)` plays a ring of memory over and over, from its start.
- `stop(dev)` ends that.

While it plays, it calls `audio_period_done()` from its interrupt handler each time that another `period` bytes are played.

Everything else is the same for all cards: the format, a rate that the card does not have, and silence when the program is late. Playing starts when two periods are full.

## Testing

`make sound-smoke` removes and loads the driver, plays tones, and measures the frequency and the length of what QEMU records.

## Related Documents

- [pci.md](pci.md)
- [build/run-script.md](../build/run-script.md)
