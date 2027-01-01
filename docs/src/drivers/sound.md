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
| `hda` | Intel High Definition Audio, which PCs have had since 2004 | Loaded when there is such a device |
| `sb16` | Creative Sound Blaster 16 | For old hardware, so it has to be asked for with `modules=sb16`. `AUDIO_CARD=sb16 ./run.sh` adds the card and does that |

Both are [modules](../kernel/module-system.md). With several cards, the first one that was found plays.

A driver describes its card in a `struct audio_device` (`audio.h`) and calls `audio_register()`. It has two operations:

- `start(dev, ring, rate)` plays a ring of memory over and over, from its start.
- `stop(dev)` ends that.

While it plays, it calls `audio_period_done()` from its interrupt handler each time that another `period` bytes are played.

Everything else is the same for all cards: the format, a rate that the card does not have, and silence when the program is late. Playing starts when two periods are full.

## Intel High Definition Audio

`hda/controller.c` is for the PCI device. It sends commands to the codecs and plays a list of buffers.

`hda/codec.c` is for the codec, the chip with the converters and the jacks. Every model is a different graph of nodes. The driver starts at each output that the maker of the machine has connected (line out, speaker, headphones), and follows the connections until it finds a converter. All outputs play the same.

Missing:

- Recording, and a volume: amplifiers are set to 0 dB.
- Noticing that headphones are plugged in. The speakers go on playing.
- Sound over HDMI and DisplayPort.
- Settings that only the maker of a codec documents. Some laptops need them for their speakers.
- Laptops whose controller is a signal processor (PCI class 040100 or 040380 with a firmware) instead.

## Testing

`tests/hda_codec.py` runs `codec.c` on the host against graphs that are harder than that of QEMU. With a file of Linux, as in `python3 tests/hda_codec.py /proc/asound/card*/codec*`, it says which ways it would take in a real codec.

`make sound-smoke` plays on both cards, and on the first one with each kind of interrupt. It removes and loads the driver, plays tones, and measures the frequency and the length of what QEMU records.

## Related Documents

- [pci.md](pci.md)
- [build/run-script.md](../build/run-script.md)
