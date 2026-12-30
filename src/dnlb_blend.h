#ifndef DNLB_BLEND_H
#define DNLB_BLEND_H

#include <math.h>
#include <stdint.h>

/* Halfway values are done in signed 64-bit arithmetic so odd sums and 32-bit
 * boundaries do not wrap or lose the sign of the result. */
static inline uint32_t dnlb_halfword(uint32_t previous, uint32_t current)
{
    const int64_t p = (int32_t)previous;
    const int64_t c = (int32_t)current;
    return (uint32_t)(p + (c - p) / 2);
}

static inline uint16_t dnlb_halfmatrix(uint16_t previous, uint16_t current)
{
    return (uint16_t)(previous + (int32_t)((int16_t)current - (int16_t)previous) / 2);
}

/* Angles are 16-bit units of 4096 per turn. d is signed modulo 4096. The result stays inside one turn when both
 * inputs do; an angle that the game lets run past a turn keeps its form. */
static inline uint16_t dnlb_halfangle(uint16_t previous, uint16_t current)
{
    int32_t d = ((int32_t)current - (int32_t)previous) & 4095;
    if (d > 2048) d -= 4096;
    const uint16_t half = (uint16_t)(previous + d / 2);
    return previous < 4096u && current < 4096u ? half & 4095u : half;
}

/* The same for any part of the way, in 1024ths: 0 is the previous value, 1024 the current one. */
static inline uint32_t dnlb_partword(uint32_t previous, uint32_t current, int32_t part)
{
    const int64_t p = (int32_t)previous;
    const int64_t c = (int32_t)current;
    return (uint32_t)(p + (c - p) * part / 1024);
}

static inline uint16_t dnlb_partmatrix(uint16_t previous, uint16_t current, int32_t part)
{
    return (uint16_t)(previous + ((int16_t)current - (int16_t)previous) * part / 1024);
}

static inline uint16_t dnlb_partangle(uint16_t previous, uint16_t current, int32_t part)
{
    int32_t d = ((int32_t)current - (int32_t)previous) & 4095;
    if (d > 2048) d -= 4096;
    const uint16_t value = (uint16_t)(previous + d * part / 1024);
    return previous < 4096u && current < 4096u ? value & 4095u : value;
}

/* A rotation as four numbers, 4096 = 1. q and -q are the same rotation, so the shorter way is taken. */
static inline void dnlb_partrotation(const int32_t previous[4], const int32_t current[4],
                                     int32_t part, int32_t result[4])
{
    double dot = 0.0, length = 0.0, mixed[4];
    for (int i = 0; i < 4; ++i) dot += (double)previous[i] * current[i];
    const double sign = dot < 0.0 ? -1.0 : 1.0;
    const double f = part / 1024.0;
    for (int i = 0; i < 4; ++i) {
        mixed[i] = previous[i] * (1.0 - f) + sign * current[i] * f;
        length += mixed[i] * mixed[i];
    }
    length = sqrt(length);
    for (int i = 0; i < 4; ++i) {
        result[i] = length < 1.0 ? current[i] : (int32_t)lrint(mixed[i] * 4096.0 / length);
    }
}

static inline int dnlb_far_axis(uint32_t previous, uint32_t current, uint32_t limit)
{
    const int64_t d = (int64_t)(int32_t)current - (int32_t)previous;
    return d > (int64_t)limit || d < -(int64_t)limit;
}

#endif
