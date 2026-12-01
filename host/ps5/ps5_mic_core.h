/* Portable PS5 microphone ring buffer, 16->48 kHz resampler, and RMS meter.
 * Header-only so both host/ps5/hos_sdl_ps5.c and host unit tests can share it. */
#ifndef HOS_PS5_MIC_CORE_H
#define HOS_PS5_MIC_CORE_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PS5_MIC_RING_CAP 16384 /* samples at 48 kHz mono (~341 ms) */

typedef struct ps5_mic_ring {
   int16_t buf[PS5_MIC_RING_CAP];
   size_t head;  /* read index */
   size_t count; /* stored samples */
} ps5_mic_ring_t;

static inline void
ps5_mic_ring_init(ps5_mic_ring_t *r)
{
   memset(r, 0, sizeof(*r));
}

static inline void
ps5_mic_ring_clear(ps5_mic_ring_t *r)
{
   r->head = 0;
   r->count = 0;
}

static inline int
ps5_mic_frames_to_bytes(size_t frames, int channels)
{
   if (channels <= 0)
      channels = 1;
   return (int)(frames * (size_t)channels * sizeof(int16_t));
}

static inline size_t
ps5_mic_bytes_to_frames(int bytes, int channels)
{
   if (bytes <= 0 || channels <= 0)
      return 0;
   return (size_t)bytes / ((size_t)channels * sizeof(int16_t));
}

static inline int
ps5_mic_ring_available_bytes(const ps5_mic_ring_t *r)
{
   return (int)(r->count * sizeof(int16_t));
}

static inline void
ps5_mic_ring_push(ps5_mic_ring_t *r, const int16_t *samples, size_t count)
{
   if (!samples || count == 0)
      return;
   if (count >= PS5_MIC_RING_CAP) {
      samples += count - PS5_MIC_RING_CAP;
      count = PS5_MIC_RING_CAP;
      r->head = 0;
      r->count = 0;
   }
   if (r->count + count > PS5_MIC_RING_CAP) {
      const size_t drop = (r->count + count) - PS5_MIC_RING_CAP;
      r->head = (r->head + drop) % PS5_MIC_RING_CAP;
      r->count -= drop;
   }
   const size_t tail = (r->head + r->count) % PS5_MIC_RING_CAP;
   const size_t first = (PS5_MIC_RING_CAP - tail < count) ? (PS5_MIC_RING_CAP - tail) : count;
   memcpy(&r->buf[tail], samples, first * sizeof(int16_t));
   if (count > first)
      memcpy(&r->buf[0], samples + first, (count - first) * sizeof(int16_t));
   r->count += count;
}

static inline int
ps5_mic_ring_pop_bytes(ps5_mic_ring_t *r, void *dst, int bytes)
{
   if (!dst || bytes < (int)sizeof(int16_t) || r->count == 0)
      return 0;
   size_t want_samples = (size_t)bytes / sizeof(int16_t);
   if (want_samples > r->count)
      want_samples = r->count;
   if (want_samples == 0)
      return 0;
   int16_t *out = (int16_t *)dst;
   const size_t first = (PS5_MIC_RING_CAP - r->head < want_samples) ? (PS5_MIC_RING_CAP - r->head) : want_samples;
   memcpy(out, &r->buf[r->head], first * sizeof(int16_t));
   if (want_samples > first)
      memcpy(out + first, &r->buf[0], (want_samples - first) * sizeof(int16_t));
   r->head = (r->head + want_samples) % PS5_MIC_RING_CAP;
   r->count -= want_samples;
   return (int)(want_samples * sizeof(int16_t));
}

typedef struct ps5_mic_resampler {
   int16_t prev_sample;
   int have_prev;
   double phase;
} ps5_mic_resampler_t;

static inline void
ps5_mic_resampler_init(ps5_mic_resampler_t *rs)
{
   rs->prev_sample = 0;
   rs->have_prev = 0;
   rs->phase = 0.0;
}

/* Resample mono int16_t samples from src_rate to dst_rate, preserving phase
 * and continuity across blocks. Returns number of output samples written. */
static inline size_t
ps5_mic_resample(ps5_mic_resampler_t *rs,
                 const int16_t *in,
                 size_t in_frames,
                 unsigned src_rate,
                 unsigned dst_rate,
                 int16_t *out,
                 size_t out_cap)
{
   if (!in || !out || in_frames == 0 || out_cap == 0)
      return 0;
   if (src_rate == 0 || dst_rate == 0 || src_rate == dst_rate) {
      const size_t n = in_frames < out_cap ? in_frames : out_cap;
      memcpy(out, in, n * sizeof(int16_t));
      rs->prev_sample = in[n - 1];
      rs->have_prev = 1;
      return n;
   }
   if (src_rate == 16000 && dst_rate == 48000) {
      size_t written = 0;
      int16_t prev = rs->have_prev ? rs->prev_sample : in[0];
      for (size_t i = 0; i < in_frames && written + 3 <= out_cap; i++) {
         const int32_t cur = in[i];
         const int32_t p = prev;
         out[written++] = (int16_t)p;
         out[written++] = (int16_t)((2 * p + cur) / 3);
         out[written++] = (int16_t)((p + 2 * cur) / 3);
         prev = (int16_t)cur;
      }
      rs->prev_sample = prev;
      rs->have_prev = 1;
      return written;
   }
   const double step = (double)src_rate / (double)dst_rate;
   size_t written = 0;
   if (!rs->have_prev) {
      rs->prev_sample = in[0];
      rs->have_prev = 1;
   }
   double pos = rs->phase;
   while (written < out_cap) {
      if (pos < 0.0) {
         pos = 0.0;
      }
      const size_t idx = (size_t)pos;
      if (idx >= in_frames)
         break;
      const double frac = pos - (double)idx;
      const int32_t s0 = (idx == 0) ? rs->prev_sample : in[idx - 1];
      const int32_t s1 = in[idx];
      const double v = (double)s0 + ((double)(s1 - s0)) * frac;
      int32_t iv = (int32_t)llround(v);
      if (iv < -32768)
         iv = -32768;
      else if (iv > 32767)
         iv = 32767;
      out[written++] = (int16_t)iv;
      pos += step;
   }
   rs->phase = pos - (double)in_frames;
   if (rs->phase < 0.0)
      rs->phase = 0.0;
   rs->prev_sample = in[in_frames - 1];
   return written;
}

/* Compute perceptual RMS level in [0.0f, 1.0f] from mono PCM16 samples. */
static inline float
ps5_mic_rms_level(const int16_t *samples, size_t count)
{
   if (!samples || count == 0)
      return 0.0f;
   double sum_sq = 0.0;
   for (size_t i = 0; i < count; i++) {
      const double s = (double)samples[i] / 32768.0;
      sum_sq += s * s;
   }
   const double rms = sqrt(sum_sq / (double)count);
   if (rms <= 1e-6)
      return 0.0f;
   const double db = 20.0 * log10(rms);
   /* Map [-50 dB, -8 dB] -> [0.0, 1.0] so quiet rooms show 0 bars and speech fills the meter. */
   const float norm = (float)((db - (-50.0)) / ((-8.0) - (-50.0)));
   if (norm < 0.0f)
      return 0.0f;
   if (norm > 1.0f)
      return 1.0f;
   return norm;
}

static inline float
ps5_mic_smooth_level(float current, float target)
{
   if (target < 0.0f)
      target = 0.0f;
   else if (target > 1.0f)
      target = 1.0f;
   const float alpha = (target > current) ? 0.55f : 0.18f;
   float next = current + (target - current) * alpha;
   if (next < 0.005f && target == 0.0f)
      next = 0.0f;
   return next;
}

#ifdef __cplusplus
}
#endif

#endif
