// Sinusoïdale — FFT complexa radix-2 (usada em convolução, analisador e tabelas de onda)
#pragma once
#include <cmath>
#include <utility>
#include <vector>

namespace sn {

struct Cpx {
    float re = 0, im = 0;
};

struct Fft {
    int n = 0;
    std::vector<Cpx> tw;
    std::vector<int> rev;
    void init(int size) {
        if (size == n) return;
        n = size;
        int lg = 0;
        while ((1 << lg) < n) ++lg;
        rev.assign(n, 0);
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < lg; ++b) if (i & (1 << b)) r |= 1 << (lg - 1 - b);
            rev[i] = r;
        }
        tw.resize(n / 2);
        for (int k = 0; k < n / 2; ++k) {
            double a = -2.0 * 3.14159265358979323846 * k / n;
            tw[k] = {(float)std::cos(a), (float)std::sin(a)};
        }
    }
    void transform(Cpx* x, bool inverse) const {
        for (int i = 0; i < n; ++i) if (i < rev[i]) std::swap(x[i], x[rev[i]]);
        for (int len = 2; len <= n; len <<= 1) {
            int half = len >> 1, step = n / len;
            for (int i = 0; i < n; i += len) {
                for (int j = 0; j < half; ++j) {
                    Cpx w = tw[j * step];
                    if (inverse) w.im = -w.im;
                    Cpx& a = x[i + j];
                    Cpx& b = x[i + j + half];
                    float vr = b.re * w.re - b.im * w.im, vi = b.re * w.im + b.im * w.re;
                    b.re = a.re - vr; b.im = a.im - vi;
                    a.re += vr; a.im += vi;
                }
            }
        }
        if (inverse) {
            float s = 1.f / n;
            for (int i = 0; i < n; ++i) { x[i].re *= s; x[i].im *= s; }
        }
    }
    void forward(Cpx* x) const { transform(x, false); }
    void inverse(Cpx* x) const { transform(x, true); }
};

// acumula a += x * h nos bins 0..n/2 (espectros de sinais reais)
inline void cmacHalf(Cpx* a, const Cpx* x, const Cpx* h, int bins) {
    for (int k = 0; k < bins; ++k) {
        a[k].re += x[k].re * h[k].re - x[k].im * h[k].im;
        a[k].im += x[k].re * h[k].im + x[k].im * h[k].re;
    }
}
// reconstrói a metade superior conjugada de um espectro de sinal real
inline void mirrorHalf(Cpx* a, int n) {
    for (int k = n / 2 + 1; k < n; ++k) { a[k].re = a[n - k].re; a[k].im = -a[n - k].im; }
}

}  // namespace sn
