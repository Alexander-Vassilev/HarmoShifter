#pragma once

#include <onnxruntime_cxx_api.h>
#include <BinaryData.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>

/**
    CREPE pitch estimation over ONNX Runtime.

    The model takes 1024 samples at 16 kHz - a 64 ms window - normalised to zero
    mean and unit variance, and returns 360 pitch-bin probabilities spaced 20
    cents apart, covering roughly 32 Hz to 2 kHz.

    Construct this OFF the audio thread: it reads and compiles the model, and on
    macOS the CoreML provider compiles again on the first inference. Only ever
    call run() from one worker thread.
*/
class CrepeSession
{
public:
    static constexpr int    frameSize = 1024;      // samples, at modelRate
    static constexpr int    numBins   = 360;
    static constexpr double modelRate = 16000.0;

    CrepeSession()
    {
        try
        {
            Ort::SessionOptions opts;
            opts.SetIntraOpNumThreads (1);   // already on a dedicated worker thread
            opts.SetGraphOptimizationLevel (GraphOptimizationLevel::ORT_ENABLE_ALL);

           #if defined (__APPLE__)
            // __APPLE__ rather than JUCE_MAC: this header pulls in no JUCE, and an
            // undefined JUCE_MAC would quietly evaluate to 0 and drop this block.
            const std::unordered_map<std::string, std::string> coreml {
                { "ModelFormat",    "MLProgram" },
                { "MLComputeUnits", "CPUAndNeuralEngine" }
            };
            opts.AppendExecutionProvider ("CoreML", coreml);
           #endif

            session = std::make_unique<Ort::Session> (
                env, BinaryData::tiny_onnx, (size_t) BinaryData::tiny_onnxSize, opts);

            // Read the tensor names off the graph instead of hardcoding them. This
            // model calls them "frames" and "probabilities", but an export from a
            // different tool will not.
            Ort::AllocatorWithDefaultOptions alloc;
            inputName  = session->GetInputNameAllocated  (0, alloc).get();
            outputName = session->GetOutputNameAllocated (0, alloc).get();
        }
        catch (const Ort::Exception& e)
        {
            // Never let this escape: an exception out of a plugin constructor
            // takes the host down with it.
            lastError = e.what();
            session.reset();
        }
    }

    bool isReady() const noexcept             { return session != nullptr; }
    const std::string& getLastError() const    { return lastError; }

    /** Runs one 64 ms frame and returns the pitch in Hz, or 0 on failure.
        `frame` is normalised in place, so hand it a scratch copy.
        Worker thread only. */
    float run (float* frame, float& confidenceOut)
    {
        confidenceOut = 0.0f;

        if (session == nullptr)
            return 0.0f;

        normalise (frame);

        try
        {
            // Both tensors wrap existing memory, so a run allocates nothing.
            auto in = Ort::Value::CreateTensor<float> (
                memInfo, frame, (size_t) frameSize, inShape.data(), inShape.size());

            auto out = Ort::Value::CreateTensor<float> (
                memInfo, probabilities.data(), probabilities.size(),
                outShape.data(), outShape.size());

            const char* inNames[]  { inputName.c_str() };
            const char* outNames[] { outputName.c_str() };

            session->Run (Ort::RunOptions { nullptr },
                          inNames,  &in,  1,
                          outNames, &out, 1);
        }
        catch (const Ort::Exception& e)
        {
            lastError = e.what();
            return 0.0f;
        }

        return decode (probabilities.data(), confidenceOut);
    }

    /** One throwaway inference on silence. The first real run is otherwise far
        slower - graph optimisation, arena warm-up, and a CoreML model compile
        that can take hundreds of milliseconds. Worker thread only. */
    void warmUp()
    {
        std::array<float, frameSize> silence {};
        float ignored = 0.0f;
        run (silence.data(), ignored);
    }

private:
    /** CREPE normalises every frame to zero mean and unit variance. Skip this and
        the model tracks loudness rather than pitch. */
    static void normalise (float* f) noexcept
    {
        double sum = 0.0;
        for (int i = 0; i < frameSize; ++i)
            sum += f[i];

        const auto mean = (float) (sum / frameSize);

        double sumSq = 0.0;
        for (int i = 0; i < frameSize; ++i)
        {
            f[i] -= mean;
            sumSq += (double) f[i] * (double) f[i];
        }

        const auto sd = std::max ((float) std::sqrt (sumSq / frameSize), 1.0e-8f);

        for (int i = 0; i < frameSize; ++i)
            f[i] /= sd;
    }

    /** argmax, then a probability-weighted average of cents over +/-4 bins, as the
        reference implementation does. Causal: no Viterbi, which needs future
        frames and would add latency on top of the 64 ms window. */
    static float decode (const float* p, float& confidenceOut) noexcept
    {
        int centre = 0;

        for (int i = 1; i < numBins; ++i)
            if (p[i] > p[centre])
                centre = i;

        confidenceOut = p[centre];

        const auto lo = std::max (0, centre - 4);
        const auto hi = std::min (numBins, centre + 5);

        double weighted = 0.0, total = 0.0;

        for (int i = lo; i < hi; ++i)
        {
            const auto cents = 1997.3794084376191 + 20.0 * i;   // bin 0 ~ 31.7 Hz
            weighted += cents * (double) p[i];
            total    += (double) p[i];
        }

        if (total <= 0.0)
            return 0.0f;

        return (float) (10.0 * std::pow (2.0, (weighted / total) / 1200.0));
    }

    Ort::Env env { ORT_LOGGING_LEVEL_WARNING, "crepe" };
    std::unique_ptr<Ort::Session> session;
    Ort::MemoryInfo memInfo = Ort::MemoryInfo::CreateCpu (OrtArenaAllocator, OrtMemTypeDefault);

    std::string inputName, outputName, lastError;

    std::array<int64_t, 2> inShape  { 1, frameSize };
    std::array<int64_t, 2> outShape { 1, numBins };
    std::array<float, numBins> probabilities {};
};
