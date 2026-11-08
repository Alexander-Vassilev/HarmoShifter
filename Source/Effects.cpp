#include "Effects.h"

void Effect::prepare(double sampleRate, int maxBlockSize, int numChannels) {
    dryBuffer.setSize(numChannels, maxBlockSize, false, false, true);
    mix.reset(sampleRate, 0.02);

    prepareCore(sampleRate, maxBlockSize, numChannels);

    // Only meaningful once the subclass has been prepared - an oversampler does
    // not know its own latency until initProcessing has run.
    latency = getLatencySamples();

    const juce::dsp::ProcessSpec spec { sampleRate,
                                        (juce::uint32) maxBlockSize,
                                        (juce::uint32) numChannels };

    dryDelay.setMaximumDelayInSamples(juce::jmax(1, latency));
    dryDelay.prepare(spec);
    dryDelay.setDelay((float) latency);
}

void Effect::reset() {
    resetCore();
    dryDelay.reset();
}

void Effect::process(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) {
    jassert(buffer.getNumSamples() >= startSample + numSamples);

    // Fully wet and not moving: nothing to blend, so skip the copy entirely.
    // This is the common case, so it is worth the branch.
    if (! mix.isSmoothing() && mix.getTargetValue() >= 1.0f) {
        processCore(buffer, startSample, numSamples);
        return;
    }

    jassert(numSamples <= dryBuffer.getNumSamples());
    const auto numChannels = juce::jmin(buffer.getNumChannels(), dryBuffer.getNumChannels());

    for (int ch = 0; ch < numChannels; ch++)
        dryBuffer.copyFrom(ch, 0, buffer, ch, startSample, numSamples);

    // Note processCore still runs at mix 0. Starving a stateful effect would let
    // its delay lines go stale, so turning the mix back up would resume frozen
    // content rather than fade in.
    processCore(buffer, startSample, numSamples);

    for (int ch = 0; ch < numChannels; ch++) {
        auto channelMix = mix;   // every channel walks the same ramp
        auto* wet = buffer.getWritePointer(ch, startSample);
        const auto* dry = dryBuffer.getReadPointer(ch);

        for (int sample = 0; sample < numSamples; sample++) {
            // processCore may have delayed the wet path. Summing it against an
            // undelayed dry would comb-filter, so the dry goes through a matching
            // delay. At zero latency this line is an identity.
            dryDelay.pushSample(ch, dry[sample]);
            const float delayedDry = dryDelay.popSample(ch);

            const float m = channelMix.getNextValue();

            // Exact at both endpoints, unlike dry + m * (wet - dry).
            wet[sample] = (m * wet[sample]) + ((1.0f - m) * delayedDry);
        }
    }

    mix.skip(numSamples);
}

CustomReverb::CustomReverb() {
    // juce::Reverb has its own wet/dry, but the blend is the base class's job now,
    // so run it fully wet. It scales wetLevel by 3 and dryLevel by 2 internally.
    auto params = reverb.getParameters();
    params.wetLevel = 1.0f / 3.0f;
    params.dryLevel = 0.0f;
    params.width    = 1.0f;
    params.damping  = 0.0f;
    reverb.setParameters(params);
}

void CustomReverb::processCore(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) {
    auto* left = buffer.getWritePointer(0, startSample);
    auto* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, startSample) : nullptr;

    if (right)
        reverb.processStereo(left, right, numSamples);
    else
        reverb.processMono(left, numSamples);
}

void CustomDistortion::prepareCore(double, int maxBlockSize, int numChannels) {
    preparedChannels = juce::jmax(1, numChannels);

    // The channel count is fixed at construction and has no setter, so the object is
    // built here instead of being a plain member. Allocates - prepare only.
    // The second argument is an exponent, not a ratio: 2 means 2^2 == 4x.
    // Polyphase IIR rather than FIR because the latency is a few samples instead
    // of tens, and every band has to be padded out to the slowest chain.
    oversampler = std::make_unique<juce::dsp::Oversampling<float>>(
        (size_t) preparedChannels,
        2,                                                          // 4x
        juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR,
        true,                                                       // max quality
        true);                                                      // integer latency

    // Takes the block size BEFORE oversampling; it sizes its own internal buffers
    // to maxBlockSize * factor. This allocates, so it must not be reached from
    // processCore.
    oversampler->initProcessing((size_t) maxBlockSize);
    oversampler->reset();

    // useIntegerLatency was requested at construction, so this is a whole number
    // and the dry path can be compensated with a plain integer delay.
    latency = (int) std::lround(oversampler->getLatencyInSamples());
}

void CustomDistortion::processCore(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) {
    if (oversampler == nullptr)
        return;

    const auto d = (float) drive;
    const auto norm = 1.0f / std::tanh(d);

    // The stages assert if handed more channels than they were built for, so never
    // pass a wider block than prepare() sized us for. Narrower is fine.
    const auto numCh = (size_t) juce::jmin(buffer.getNumChannels(), preparedChannels);

    auto sub = juce::dsp::AudioBlock<float>(buffer)
                 .getSubsetChannelBlock(0, numCh)
                 .getSubBlock((size_t) startSample, (size_t) numSamples);

    // The returned block is a view into the oversampler's internal buffer, valid
    // only until the next processSamplesUp call - never hold on to it.
    auto upsampled = oversampler->processSamplesUp(sub);

    const auto numOversampled = (int) upsampled.getNumSamples();

    for (size_t ch = 0; ch < upsampled.getNumChannels(); ch++) {
        auto* samples = upsampled.getChannelPointer(ch);

        for (int sample = 0; sample < numOversampled; sample++)
            samples[sample] = std::tanh(d * samples[sample]) * norm;
    }

    // Takes a non-const lvalue reference, hence the named sub. Writes back in place.
    oversampler->processSamplesDown(sub);
}

