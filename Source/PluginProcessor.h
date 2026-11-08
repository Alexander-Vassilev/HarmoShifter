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
    // --- pitch tracking state -------------------------------------------------
    double f0Smoothed        = 440.0;    // what the bands are actually laid out on
    double f0AtLastRedesign  = 0.0;      // guards the allocating coefficient redesign
    double currentSampleRate = 44100.0;
    int    numActiveBands    = 0;        // Nyquist can cut this below numHarmonics

    // Below this, freeze on the last good value rather than follow the tracker into
    // noise. Worth measuring: a clear note reads ~0.93 in testing.
    float  confidenceThreshold = 0.5f;

    // Small moves glide so vibrato tracks; large ones must persist for a few frames
    // before we jump, which rejects single-frame octave errors without making a
    // genuine note change crawl.
    double slewCentsPerSecond = 3000.0;
    double jumpThresholdCents = 200.0;
    int    jumpFramesRequired = 3;
    double jumpCandidate      = 0.0;
    int    jumpAgreement      = 0;

    // Only advance the estimate on a genuinely new inference. At a 128-sample buffer
    // the audio thread sees ~4 blocks per 10 ms hop, so counting agreement per block
    // would let one bad frame satisfy jumpFramesRequired on its own.
    uint32_t lastUpdateCount  = 0;
    int      samplesSinceUpdate = 0;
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
    
    void updatePitchEstimate (int numSamples);
    void updateBandLayout (double fundamental);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioPluginAudioProcessor)
};
