#pragma once

#include <juce_audio_basics/juce_audio_basics.h>   // AudioBuffer, SmoothedValue, Reverb
#include <juce_dsp/juce_dsp.h>                     // DelayLine, Oversampling, AudioBlock
#include <array>
#include <memory>

/**
    Base class for a single effect in a band's chain.

    Subclasses implement processCore(), which always runs fully wet and in place.
    The dry/wet blend is done here, once, so every effect gets it identically and
    a new subclass cannot get it wrong. An effect that needs a non-standard blend
    (internal parallel routing, say) should leave mix at 1 and do it itself.

    An effect may introduce latency (oversampling does). Report it from
    getLatencySamples() and this class delays the dry path to match, so the blend
    stays a mix rather than becoming a comb filter.
*/
class Effect {
public:
    virtual ~Effect() = default;

    /** Sizes the internal buffers, prepares the subclass, then sets up dry-path
        latency compensation. numChannels is the widest buffer that will ever be
        passed to process(); the per-band chain is mono. */
    void prepare(double sampleRate, int maxBlockSize, int numChannels);

    /** Captures the dry signal, runs processCore() in place, blends the two. */
    void process(juce::AudioBuffer<float>& buffer, int startSample, int numSamples);

    void reset();

    /** 0 = fully dry (a click-free bypass, since the blend is ramped), 1 = fully wet. */
    void setMix(float newMix) noexcept { mix.setTargetValue(juce::jlimit(0.0f, 1.0f, newMix)); }
    float getMix() const noexcept      { return mix.getTargetValue(); }

    /** Samples of delay processCore() introduces. Only valid after prepare(). */
    virtual int getLatencySamples() const { return 0; }

protected:
    virtual void prepareCore(double sampleRate, int maxBlockSize, int numChannels) = 0;

    /** Always fully wet, always in place. */
    virtual void processCore(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) = 0;

    virtual void resetCore() = 0;

private:
    juce::AudioBuffer<float> dryBuffer;
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::None> dryDelay;
    juce::SmoothedValue<float> mix { 1.0f };
    int latency = 0;
};

class CustomReverb: public Effect {
public:
    CustomReverb();

protected:
    void prepareCore(double sampleRate, int, int) override { reverb.setSampleRate(sampleRate); }
    void processCore(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) override;
    void resetCore() override { reverb.reset(); }

private:
    juce::Reverb reverb;
};

class CustomDistortion: public Effect {
public:
    int getLatencySamples() const override { return latency; }

protected:
    void prepareCore(double sampleRate, int maxBlockSize, int numChannels) override;
    void processCore(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) override;
    // NB oversampler->reset(), not oversampler.reset() - the latter would delete it.
    void resetCore() override { if (oversampler != nullptr) oversampler->reset(); }

private:
    // juce::dsp::Oversampling fixes its channel count at construction and offers no
    // setter, so it cannot exist until prepare() says how wide the buffers are.
    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler;

    int preparedChannels = 0;
    int latency = 0;
    double drive = 10.0;
};
