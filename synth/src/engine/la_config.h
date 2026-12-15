/* Compile-time engine configuration. Everything is a power of two on purpose. */
#ifndef LA_CONFIG_H
#define LA_CONFIG_H

#define LA_SAMPLE_RATE   32000u
#define LA_BLOCK_BITS    5u
#define LA_BLOCK         (1u << LA_BLOCK_BITS)   /* 32 frames = 1 ms control tick */
#define LA_PARTIALS      64u                     /* partial slots; MT-32 mode uses the first 32 */
#define LA_MT32_PARTIALS 32u                     /* the MT-32's polyphony (spec) */
#define LA_STR_RINGS     32u                     /* struck-string delay rings (GM hybrid), shared by the slots */
#define LA_CHANNELS      16u
#ifndef LA_QX_PLAYBACK
#define LA_QX_PLAYBACK   1u                      /* coded-sample playback (ADR-0007): the readers and the loop cache */
#endif
#ifndef LA_QX_READERS
#define LA_QX_READERS    32u                     /* coded-wave readers, shared by the slots (2.2 KB each) */
#endif
#ifndef LA_QX_LC_SLOTS
#define LA_QX_LC_SLOTS   7u                      /* loop cache: decoded loops shared by the voices on a wave */
#endif
#ifndef LA_QX_LC_LEN
#define LA_QX_LC_LEN     4096u                   /* ... words a slot (loops longer are decoded by each voice) */
#endif
#define LA_SYSEX_MAX     512u

/* Output ring buffer (M8): lock-free SPSC stereo ring decoupling 1 ms render
 * blocks from DMA/audio callbacks. 64 ms = 2048 stereo frames = 8 KB static RAM. */
#ifndef LA_OUT_MIN_MS
#define LA_OUT_MIN_MS      4u
#endif
#ifndef LA_OUT_LOW_MS
#define LA_OUT_LOW_MS      12u                   /* live MIDI playing */
#endif
#ifndef LA_OUT_PLAYBACK_MS
#define LA_OUT_PLAYBACK_MS 64u                   /* MIDI file / DOSBox playback (default) */
#endif
#ifndef LA_OUT_MAX_MS
#define LA_OUT_MAX_MS      64u                   /* backing ring capacity (8 KB at 32 kHz stereo) */
#endif
#define LA_OUT_CAP_FRAMES  (LA_OUT_MAX_MS * LA_BLOCK)

/* Output trim in Q8.24 octaves applied after master volume. Placeholder
 * headroom until the level law is calibrated against the reference (M6). */
#define LA_OUTPUT_TRIM_Q24 (-17723000)   /* -6.36 dB: note-matrix level bias against the reference with the ADR-0004 amplitude scale */

#if defined(__GNUC__) || defined(__clang__)
#define LA_INLINE static inline __attribute__((always_inline))
#else
#define LA_INLINE static inline
#endif

#endif
