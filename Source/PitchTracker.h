#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include "Crepe.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>

/**
    Asynchronous CREPE pitch tracking.

    Threading contract:
      - pushBlock(), getF0(), getConfidence(), isReady() are the AUDIO THREAD side.
        pushBlock() is a lock-free FIFO write; the getters are relaxed atomic loads.
        None of them block, allocate, or touch a mutex.
      - Everything else runs on the worker. The worker POLLS rather than waiting on a
        condition variable, so there is nowhere for the audio thread to invert
        priority against it.

    The worker keeps a rolling 1024-sample history at 16 kHz (a 64 ms window, which
    at 48 kHz spans three 1024-sample blocks) and re-infers every 10 ms hop.
*/
class PitchTracker final : private juce::Thread
{
public:
    PitchTracker() : juce::Thread ("crepe-inference") {}

    ~PitchTracker() override
    {
        // Must stop before members are destroyed: the base Thread destructor runs
        // after them, so a still-running worker would touch a dead CrepeSession.
        stopThread (2000);
    }

    void prepare (double sampleRate, int maxBlockSize)
    {
        stopThread (2000);

        fs           = sampleRate;
        resampleStep = fs / CrepeSession::modelRate;
        hopSamples   = (int) (CrepeSession::modelRate * hopSeconds);

        // Room for several blocks, so a briefly descheduled worker drops nothing.
        const auto fifoSize = juce::nextPowerOfTwo (juce::jmax (8192, maxBlockSize * 8));
        fifoBuffer.setSize (1, fifoSize);
        fifoBuffer.clear();
        fifo.setTotalSize (fifoSize);
        fifo.reset();

        // Anti-alias before decimating: anything above the 8 kHz Nyquist of the
        // model rate would otherwise fold straight into the band CREPE looks at.
        const juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) maxBlockSize, 1 };
        antiAliasA.prepare (spec);
        antiAliasB.prepare (spec);

        const auto cutoff = juce::jmin (7000.0, sampleRate * 0.45);
        antiAliasA.coefficients = juce::dsp::IIR::Coefficients<float>::makeLowPass (
                                     sampleRate, cutoff, 0.54119610f);
        antiAliasB.coefficients = juce::dsp::IIR::Coefficients<float>::makeLowPass (
                                     sampleRate, cutoff, 1.30656296f);

        inputStage.clear();
        inputStage.reserve ((size_t) fifoSize);
        history.clear();
        history.reserve ((size_t) CrepeSession::frameSize * 2);
        frame.assign ((size_t) CrepeSession::frameSize, 0.0f);

        resamplePos        = 0.0;
        newSinceLastFrame  = 0;

        f0.store (0.0f, std::memory_order_relaxed);
        confidence.store (0.0f, std::memory_order_relaxed);

        startThread (Priority::low);
    }

    void releaseResources() { stopThread (2000); }

    //== audio thread =============================================================

    /** Lock-free. If the FIFO is full the excess is dropped - we lose an analysis
        frame, never audio. */
    void pushBlock (const float* in, int numSamples) noexcept
    {
        const auto scope = fifo.write (numSamples);

        if (scope.blockSize1 > 0)
            juce::FloatVectorOperations::copy (fifoBuffer.getWritePointer (0, scope.startIndex1),
                                               in, scope.blockSize1);
        if (scope.blockSize2 > 0)
            juce::FloatVectorOperations::copy (fifoBuffer.getWritePointer (0, scope.startIndex2),
                                               in + scope.blockSize1, scope.blockSize2);
    }

    float getF0() const noexcept         { return f0.load (std::memory_order_relaxed); }
    float getConfidence() const noexcept { return confidence.load (std::memory_order_relaxed); }
    bool  isReady() const noexcept       { return sessionReady.load (std::memory_order_relaxed); }

    /** Increments on every published estimate. Lets a consumer tell a genuinely new
        estimate from the same one read again - at small buffer sizes the audio thread
        reads several times per 10 ms hop. */
    uint32_t getUpdateCount() const noexcept { return updateCount.load (std::memory_order_relaxed); }

    /** Samples of model-rate history behind the newest sample, i.e. how far back the
        analysis window reaches. Useful for sizing a latency-compensating delay. */
    static constexpr int windowSamples16k = CrepeSession::frameSize;

private:
    //== worker thread ============================================================

    void run() override
    {
        // Built here, not in the constructor: session creation plus the CoreML model
        // compile costs a few hundred milliseconds, and the message thread is busy
        // instantiating the plugin.
        crepe = std::make_unique<CrepeSession>();

        if (crepe->isReady())
        {
            crepe->warmUp();
            sessionReady.store (true, std::memory_order_relaxed);
        }

        while (! threadShouldExit())
        {
            collectInput();

            if (sessionReady.load (std::memory_order_relaxed)
                && newSinceLastFrame >= hopSamples
                && history.size() >= (size_t) CrepeSession::frameSize)
            {
                infer();
            }
            else
            {
                wait (5);   // 5 ms poll against a 10 ms hop
            }
        }

        crepe.reset();
    }

    /** FIFO -> anti-alias -> resample to 16 kHz -> rolling history. */
    void collectInput()
    {
        const auto numReady = fifo.getNumReady();

        if (numReady > 0)
        {
            const auto base = inputStage.size();
            inputStage.resize (base + (size_t) numReady);

            const auto scope = fifo.read (numReady);

            if (scope.blockSize1 > 0)
                juce::FloatVectorOperations::copy (inputStage.data() + base,
                                                   fifoBuffer.getReadPointer (0, scope.startIndex1),
                                                   scope.blockSize1);
            if (scope.blockSize2 > 0)
                juce::FloatVectorOperations::copy (inputStage.data() + base + scope.blockSize1,
                                                   fifoBuffer.getReadPointer (0, scope.startIndex2),
                                                   scope.blockSize2);

            for (auto i = base; i < inputStage.size(); ++i)
                inputStage[i] = antiAliasB.processSample (antiAliasA.processSample (inputStage[i]));
        }

        // Linear interpolation is ample here: the lowpass leaves nothing above 7 kHz,
        // so at 48 kHz the signal is heavily oversampled relative to its own
        // bandwidth and the interpolation error sits far below a cent.
        while (resamplePos + 1.0 < (double) inputStage.size())
        {
            const auto i    = (size_t) resamplePos;
            const auto frac = (float) (resamplePos - (double) i);

            history.push_back (inputStage[i] + frac * (inputStage[i + 1] - inputStage[i]));
            ++newSinceLastFrame;
            resamplePos += resampleStep;
        }

        // resamplePos can overshoot the staged length by up to one step (the loop
        // only checks BEFORE advancing), so this must be clamped or the erase runs
        // off the end of the vector.
        if (const auto consumed = std::min ((size_t) resamplePos, inputStage.size()); consumed > 0)
        {
            inputStage.erase (inputStage.begin(), inputStage.begin() + (long) consumed);
            resamplePos -= (double) consumed;
        }

        // Keep exactly one window; the frame is always the newest frameSize samples.
        if (history.size() > (size_t) CrepeSession::frameSize)
            history.erase (history.begin(),
                           history.begin() + (long) (history.size() - (size_t) CrepeSession::frameSize));
    }

    void infer()
    {
        // run() normalises in place, so it gets a copy rather than the history.
        std::copy (history.end() - CrepeSession::frameSize, history.end(), frame.begin());

        float conf = 0.0f;
        const auto hz = crepe->run (frame.data(), conf);

        f0.store (hz, std::memory_order_relaxed);
        confidence.store (conf, std::memory_order_relaxed);

        updateCount.fetch_add (1, std::memory_order_relaxed);
        newSinceLastFrame = 0;
    }

    static constexpr double hopSeconds = 0.010;

    std::unique_ptr<CrepeSession> crepe;          // worker thread only

    juce::AbstractFifo fifo { 1 };
    juce::AudioBuffer<float> fifoBuffer;

    std::vector<float> inputStage;                // input rate, anti-aliased
    std::vector<float> history;                   // model rate, one window
    std::vector<float> frame;                     // scratch for inference

    juce::dsp::IIR::Filter<float> antiAliasA, antiAliasB;

    double fs = 44100.0, resampleStep = 3.0, resamplePos = 0.0;
    int hopSamples = 160, newSinceLastFrame = 0;

    std::atomic<float> f0 { 0.0f }, confidence { 0.0f };
    std::atomic<bool>  sessionReady { false };
    std::atomic<uint32_t> updateCount { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PitchTracker)
};
