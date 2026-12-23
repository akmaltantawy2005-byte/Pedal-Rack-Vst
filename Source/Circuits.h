// Drive pedals modelled from component values (analyses by ElectroSmash). 0 dBFS = 1 V.
#pragma once
#include <cmath>
#include <algorithm>
struct Drive {
    float fs = 176400.f, x1[6]{}, y[8]{}, v[2]{};
    void reset(float rate) { fs = rate; *this = Drive{rate}; }
    Drive() = default;
    Drive(float r) : fs(r) {}
    float a(float f) const { return std::exp(-6.2831853f * f / fs); }
    float hp(int n, float x, float f) { y[n] = a(f) * (y[n] + x - x1[n]); x1[n] = x; return y[n]; }
    float lp(int n, float x, float f) { y[n] += (1 - a(f)) * (x - y[n]); return y[n]; }
    static float rail(float x) { return std::clamp(x, -3.8f, 3.8f); }
    // C dv/dt + v/R + 2 Is sinh(v/nVt) = i  (antiparallel diodes), backward Euler + Newton
    float node(int n, float i, float R, float C, float Is = 2.52e-9f, float nVt = .0453f) {
        const float k = C * fs, vp = v[n]; float u = vp;
        for (int it = 0; it < 30; ++it) {
            const float e = std::exp(u / nVt), f = k * (u - vp) + u / R + Is * (e - 1 / e) - i;
            const float d = std::clamp(f / (k + 1 / R + Is / nVt * (e + 1 / e)), -.1f, .1f);
            u -= d; if (std::abs(d) < 1e-5f) break;
        }
        return v[n] = u;
    }
    float screamer(float x, float g, float t) {   // TS808
        float o = rail(x + node(0, hp(0, x, 720) / 4700.f, 51e3f + 500e3f * g * g, 51e-12f));
        o = lp(6, o, 723);                        // 1k / 220n
        return o + 3.f * t * t * hp(1, o, 3200);  // active tone (approximated)
    }
    float governor(float x, float g, float t) {   // Marshall Guv'nor
        x = hp(0, x, 16);
        float o = rail(lp(6, x + hp(1, x, 723) * g * g * 45.45f, 13200));
        o = rail(-68.f * hp(2, o, 16));
        o = node(0, o / 1000.f, 1000.f, 1e-12f, 7.5e-19f, .0517f); // red LEDs
        o = lp(7, o, 1500.f + 13800.f * t);
        return o - .35f * (lp(3, o, 3000) - lp(4, o, 1000));       // mid scoop
    }
    float muff(float x, float g, float t) {       // Big Muff V3
        x = lp(6, hp(0, x, 4) * 7.f, 1200) * (.01f + .99f * g);
        x = node(0, hp(1, x, 55) / 27e3f, 470e3f, 270e-12f);
        x = node(1, hp(2, -x, 94) / 27e3f, 470e3f, 270e-12f);
        const float low = lp(3, x, 408), high = hp(4, x, 1809);
        return 4.5f * ((1 - t) * low + t * high);
    }
    float ds1(float x, float g, float t) {        // Boss DS-1
        x = hp(0, x, 33) * 56.f;                  // transistor booster, asymmetric
        x = x > 0 ? 3.2f * std::tanh(x / 3.2f) : 4.2f * std::tanh(x / 4.2f);
        x = hp(1, x, 23);
        x = rail(x + hp(2, x, 72) * g * 21.3f);
        x = node(0, x / 2200.f, 2200.f, 1e-8f);   // R14, C10, D4/D5 to ground
        const float low = lp(3, x, 234), high = hp(4, x, 1063);
        return (1 - t) * low + t * high;
    }
};
