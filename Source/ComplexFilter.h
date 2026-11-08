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

    /** Shares pre-made coefficients rather than designing them here. makeLowPass
        heap-allocates, so with many bands at one cutoff you design once and push
        the same two pointers into all of them. */
    void setCoefficients (juce::dsp::IIR::Coefficients<float>::Ptr a,
                          juce::dsp::IIR::Coefficients<float>::Ptr b)
    {
        reA.coefficients = a;  imA.coefficients = a;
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
    double shiftAmt;
    double bandFrequency;

    void prepare (double fs, double bandFrequency, double cutoffHz, int maxBlockSize)
    {
        //this->shiftAmt = shiftAmt;
        this->bandFrequency = bandFrequency;
        downShifter.prepare (fs);
        upShifter.prepare (fs);
        lpf.prepare (fs, maxBlockSize);
        
        downShifter.setFrequency(bandFrequency);
        upShifter.setFrequency(bandFrequency);
        lpf.setCutoff(cutoffHz);
    }
    
    /** Free to call every block: setFrequency only changes a phase increment, so
        the oscillators stay continuous and moving a centre cannot click. */
    void setCentre (double hz)
    {
        bandFrequency = hz;
        downShifter.setFrequency (hz);
        upShifter.setFrequency (hz);        // setDrift refines this when drift is on
    }

    void setCoefficients (juce::dsp::IIR::Coefficients<float>::Ptr a,
                          juce::dsp::IIR::Coefficients<float>::Ptr b)
    {
        lpf.setCoefficients (a, b);
    }

    void setDrift (float driftAmt)
    {
        //DBG("band freq: " << bandFrequency);
        //DBG("upshifter set freq: " << bandFrequency * driftAmt);
        upShifter.setFrequency(bandFrequency + driftAmt);
    }

    struct Out { float shifted, unshifted; };

    Out processSample (float x)
    {
        const auto d = downShifter.next();                    // ONCE per sample
        const auto z = lpf.process (x * std::conj (d));   // down, then isolate
        const auto u = upShifter.next();                    // ONCE per sample
        return { 2.0f * (z * u).real(),      // up with drift
                 2.0f * (z * d).real() };    // same band, no drift
    }
};

struct BiquadCoefficients {
    float a1;
    float a2;
    float b0;
    float b1;
    float b2;
};

struct BiquadState {
    float a1;
    float a2;
    float b1;
    float b2;
};

class Biquad {
public:
    Biquad() = default;
    
    Biquad(BiquadCoefficients coefs, int numChannels): coefs(coefs), numChannels(numChannels) {
        state.resize(numChannels);
        clearState();
    }
    
    void prepare(BiquadCoefficients coefs, int numChannels) {
        clearState();
        this->coefs = coefs;
        this->numChannels = numChannels;
        state.resize(numChannels);
    }
    
    void clearState() {
        coefs.a1 = 0;
        coefs.a2 = 0;
        coefs.b1 = 0;
        coefs.b2 = 0;
    }
    
    void process(juce::AudioBuffer<float>& buffer) {
        for (int ch = 0; ch < numChannels; ch++) {
            auto* writeChannelData = buffer.getWritePointer(ch);
            
            for (int i = 0; i < buffer.getNumSamples(); i++) {
                writeChannelData[i] = processSample(writeChannelData[i], ch);
            }
        }
    }
    
    float processSample(float sample, int ch) {
        float feedforward = state[ch].b1 * coefs.b1 + state[ch].b2 * coefs.b2;
        float feedback = state[ch].a1 * coefs.a1 + state[ch].a2 * coefs.a2;
        
        float output = sample * coefs.b0 + feedforward - feedback;
        
        state[ch].a2 = state[ch].a1;
        state[ch].b2 = state[ch].b1;
        state[ch].a1 = output;
        state[ch].b1 = sample;
        
        //DBG(state[ch].a2);
        
        return output;
    }
    
private:
    int numChannels;
    BiquadCoefficients coefs;
    std::vector<BiquadState> state {};
};
