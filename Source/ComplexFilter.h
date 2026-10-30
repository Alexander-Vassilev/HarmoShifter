#pragma once
#include <juce_dsp/juce_dsp.h>
#include <complex>
#include "ComplexOscillator.h"

class ComplexLowpass
{
public:
    void prepare (double sampleRate, int maxBlockSize)
    {
        fs = sampleRate;
        const juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) maxBlockSize, 1 };
        for (auto* f : { &reA, &reB, &imA, &imB })
            f->prepare (spec);
    }

    void setCutoff (double hz)
    {
        hz = juce::jlimit (10.0, fs * 0.45, hz);          // makeLowPass asserts outside range

        // 4th-order Butterworth = two biquads at these Qs
        auto a = juce::dsp::IIR::Coefficients<float>::makeLowPass (fs, hz, 0.54119610f);
        auto b = juce::dsp::IIR::Coefficients<float>::makeLowPass (fs, hz, 1.30656296f);

        reA.coefficients = a;  imA.coefficients = a;      // ref-counted, safe to share
        reB.coefficients = b;  imB.coefficients = b;
    }

    void reset() { reA.reset(); reB.reset(); imA.reset(); imB.reset(); }

    std::complex<float> process (std::complex<float> z)
    {
        return { reB.processSample (reA.processSample (z.real())),
                 imB.processSample (imA.processSample (z.imag())) };
    }

private:
    double fs = 44100.0;
    juce::dsp::IIR::Filter<float> reA, reB, imA, imB;
};

struct HarmonicBand
{
    ComplexOscillator downShifter;
    ComplexOscillator upShifter;
    ComplexLowpass    lpf;

    void prepare (double fs, double shiftAmt, double bandFrequency, int maxBlockSize)
    {
        downShifter.prepare (fs);
        upShifter.prepare (fs);
        lpf.prepare (fs, maxBlockSize);
        
        downShifter.setFrequency(bandFrequency);
        upShifter.setFrequency(bandFrequency + shiftAmt);
        lpf.setCutoff(bandFrequency / 2.0);
    }

    float processSample (float x)
    {
        const auto d = downShifter.next();                    // ONCE per sample
        const auto z = lpf.process (x * std::conj (d));   // down, then isolate
        const auto u = upShifter.next();                    // ONCE per sample
        return 2.0f * (z * u).real();                     // up, then back to real
    }
};
