#pragma once
#include <complex>
#include <cmath>

class ComplexOscillator
{
public:
    void prepare (double sampleRate) {
        fs = sampleRate;
        twoPiOverFs = twoPi / fs;
        reset();
    }
    void reset() { phase = 0.0; }

    void setFrequency (double hz) { inc = twoPiOverFs * hz; this->hz = hz; }   // phase untouched

    std::complex<float> next()
    {
        const auto out = std::complex<float> { (float) std::cos (phase),
                                               (float) std::sin (phase) };
        phase += inc;
        if (phase >= twoPi) phase -= twoPi;
        else if (phase < 0.0) phase += twoPi;
        return out;
    }
    
    double getFreq() {
        return hz;
    }

private:
    static constexpr double twoPi = 6.283185307179586;
    double twoPiOverFs;
    double hz;
    double fs = 44100.0, phase = 0.0, inc = 0.0;
};

struct Downshifter
{
    ComplexOscillator osc;

    void prepare (double fs, double hz)
    {
        osc.prepare (fs);
        osc.setFrequency (hz);
    }

    std::complex<float> processSample (float x)
    {
        return x * std::conj (osc.next());   // e^(−jφ)
    }
};

struct Upshifter
{
    ComplexOscillator osc;

    void prepare (double fs, double hz)
    {
        osc.prepare (fs);
        osc.setFrequency (hz);
    }

    std::complex<float> processSample (float x)
    {
        return x * osc.next();   // e^(−jφ)
    }
};
