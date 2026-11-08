#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "ComplexOscillator.h"
#include "ComplexFilter.h"
#include "Modulation.h"
#include "Effects.h"
#include "PitchTracker.h"

//==============================================================================
class AudioPluginAudioProcessor final : public juce::AudioProcessor
{
public:
    //==============================================================================
    AudioPluginAudioProcessor();
    ~AudioPluginAudioProcessor() override;

    //==============================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    //==============================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    //==============================================================================
    const juce::String getName() const override;

    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    //==============================================================================
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    //==============================================================================
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

private:
    //==============================================================================
    int f0 = 440;
    // 16 narrow bands (harmonics 1-16) plus the high-end group. Needs to be well
    // above 2 for even-harmonic removal to have anything to remove.
    static constexpr int numHarmonics = 17;
    static constexpr int numChannels = 2;
    std::array<std::array<HarmonicBand, numHarmonics>, numChannels> bands;
    Biquad filter;
    DriftGenerator drift;
    // One per band, each handling both channels.
    std::array<CustomDistortion, numHarmonics> dists;

    // Scratch for one band at a time, plus the two accumulators.
    juce::AudioBuffer<float> bandBuffer, shiftedSum, unshiftedSum;

    // The distorted bands come out late by the oversampler's latency, so the
    // residual is delayed to match and the sum stays phase-aligned.
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::None> residualDelay;
    int distLatency = 0;

    // Drops every even harmonic. Only coherent if f0 is actually the fundamental,
    // which is the point: a mistracked f0 removes arbitrary frequencies instead.
    bool removeEvenHarmonics = true;

    // A flag rather than a commented-out call, so the reported latency and the
    // residual delay stay consistent with whether the bands are actually delayed.
    bool distortionEnabled = false;

    // Runs CREPE on its own thread. The audio thread only pushes samples into its
    // lock-free FIFO and reads the published estimate.
    PitchTracker pitchTracker;

public:
    float getTrackedF0() const noexcept         { return pitchTracker.getF0(); }
    float getTrackedConfidence() const noexcept { return pitchTracker.getConfidence(); }
    bool  isTrackerReady() const noexcept       { return pitchTracker.isReady(); }

private:
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioPluginAudioProcessor)
};
