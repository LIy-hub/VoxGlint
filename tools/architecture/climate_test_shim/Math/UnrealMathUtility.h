// Standalone test-only arithmetic shim, not linked into any production target.
// Used by both literal baseline and new header; real UE FMath is tested separately.
#pragma once
#include <cmath>

struct FMath
{
    static float Max(float a, float b) { return a >= b ? a : b; }
    static float Abs(float a) { return std::fabs(a); }
    static float Clamp(float a, float lo, float hi) { return a < lo ? lo : a > hi ? hi : a; }
    static float Lerp(float a, float b, float alpha) { return a + alpha * (b - a); }
    static float FInterpTo(float current, float target, float dt, float speed)
    {
        if (speed <= 0.f) return target;
        const float distance = target - current;
        if (distance * distance < 1.e-8f) return target;
        return current + distance * Clamp(dt * speed, 0.f, 1.f);
    }
};
