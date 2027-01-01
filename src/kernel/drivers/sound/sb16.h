/*
 * sb16.h - the registers of the Sound Blaster 16, and of the DMA controller for it.
 */
#ifndef DRIVERS_SOUND_SB16_H
#define DRIVERS_SOUND_SB16_H

#define SB16_BASE           0x220
#define SB16_IRQ            5
#define SB16_IRQ_VECTOR     VECTOR_IRQ_PARALLEL

#define SB16_MIXER_INDEX    (SB16_BASE + 0x4)
#define SB16_MIXER_DATA     (SB16_BASE + 0x5)
#define SB16_DSP_RESET      (SB16_BASE + 0x6)
#define SB16_DSP_READ       (SB16_BASE + 0xA)
#define SB16_DSP_WRITE      (SB16_BASE + 0xC)
#define SB16_DSP_WSTAT      (SB16_BASE + 0xC)   /* when it is read */
#define DSP_BUSY            0x80
#define SB16_DSP_RSTAT      (SB16_BASE + 0xE)   /* reading it acknowledges an interrupt */
#define DSP_HAS_DATA        0x80

#define DSP_READY           0xAA    /* what it answers to a reset */

/* Commands. */
#define DSP_SET_RATE        0x41    /* then the high and the low byte */
#define DSP_PLAY_RING8      0xC6    /* then the mode, and the period - 1 */
#define DSP_MODE_U8_MONO    0x00
#define DSP_HALT_DMA8       0xD0
#define DSP_SPEAKER_ON      0xD1
#define DSP_SPEAKER_OFF     0xD3
#define DSP_READ_VERSION    0xE1

/* Registers of the mixer. */
#define MIXER_MASTER_LEFT   0x30
#define MIXER_MASTER_RIGHT  0x31
#define MIXER_PCM_LEFT      0x32
#define MIXER_PCM_RIGHT     0x33
#define MIXER_VOL_FULL      0xF8

/* The 8237 DMA controller, channel 1. */
#define DMA1_BASE_ADDR      0x02
#define DMA1_BASE_COUNT     0x03
#define DMA_MASK_REG        0x0A
#define DMA1_MASK_CH1_SET   0x05
#define DMA1_MASK_CH1_CLR   0x01
#define DMA_MODE_REG        0x0B
#define DMA1_MODE_PLAY_RING 0x59    /* memory to device, upwards, over and over */
#define DMA_CLEAR_FLIPFLOP  0x0C
#define DMA1_PAGE           0x83

#endif /* DRIVERS_SOUND_SB16_H */
