#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "Crepe.h"

//==============================================================================
AudioPluginAudioProcessor::AudioPluginAudioProcessor()
     : AudioProcessor (BusesProperties()
                     #if ! JucePlugin_IsMidiEffect
                      #if ! JucePlugin_IsSynth
                       .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                      #endif
                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                     #endif
                       )
{
}

AudioPluginAudioProcessor::~AudioPluginAudioProcessor()
{
}

//==============================================================================
const juce::String AudioPluginAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool AudioPluginAudioProcessor::acceptsMidi() const
{
   #if JucePlugin_WantsMidiInput
    return true;
   #else
    return false;
   #endif
}

bool AudioPluginAudioProcessor::producesMidi() const
{
   #if JucePlugin_ProducesMidiOutput
    return true;
   #else
    return false;
   #endif
}

bool AudioPluginAudioProcessor::isMidiEffect() const
{
   #if JucePlugin_IsMidiEffect
    return true;
   #else
    return false;
   #endif
}

double AudioPluginAudioProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

int AudioPluginAudioProcessor::getNumPrograms()
{
    return 1;   // NB: some hosts don't cope very well if you tell them there are 0 programs,
                // so this should be at least 1, even if you're not really implementing programs.
}

int AudioPluginAudioProcessor::getCurrentProgram()
{
    return 0;
}

void AudioPluginAudioProcessor::setCurrentProgram (int index)
{
    juce::ignoreUnused (index);
}

const juce::String AudioPluginAudioProcessor::getProgramName (int index)
{
    juce::ignoreUnused (index);
    return {};
}

void AudioPluginAudioProcessor::changeProgramName (int index, const juce::String& newName)
{
    juce::ignoreUnused (index, newName);
}

//==============================================================================
void AudioPluginAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // Use this method as the place to do any pre-playback
    // initialisation that you need..
    currentSampleRate = sampleRate;
    f0AtLastRedesign  = 0.0;        // force the first coefficient design

    for (int ch = 0; ch < numChannels; ch++) {
        for (int k = 0; k < numHarmonics; k++) {
            double centre, cutoff;

            if (k < numHarmonics - 1)
            {
                centre = f0Smoothed * (k + 1);   // one harmonic per band
                cutoff = f0Smoothed / 2.0;       // half the harmonic spacing
            }
            else
            {
                const auto lo = (numHarmonics - 0.5) * f0Smoothed;
                const auto hi = juce::jmin (2.0 * lo, sampleRate * 0.49);

                centre = (lo + hi) * 0.5;
                cutoff = (hi - lo) * 0.5;
            }

            bands[ch][k].prepare(sampleRate, centre, cutoff, samplesPerBlock);
        }
    }
    
    BiquadCoefficients coefs {
        .a1 = -1.682821f,
        .a2 = 0.753531f,
        .b0 = 0.017678f,
        .b1 = 0.035355f,
        .b2 = 0.017678f
    };
    
    filter.prepare(coefs, 2);
    drift.prepare(sampleRate);
    drift.setRate(6);
    for (auto& d : dists)
        d.prepare(sampleRate, samplesPerBlock, numChannels);

    // Every instance has the same config, so they all report the same latency. With
    // distortion off the bands are not delayed at all, so neither is the residual.
    distLatency = distortionEnabled ? dists[0].getLatencySamples() : 0;

    bandBuffer.setSize(numChannels, samplesPerBlock, false, false, true);
    shiftedSum.setSize(numChannels, samplesPerBlock, false, false, true);
    unshiftedSum.setSize(numChannels, samplesPerBlock, false, false, true);

    const juce::dsp::ProcessSpec spec { sampleRate,
                                        (juce::uint32) samplesPerBlock,
                                        (juce::uint32) numChannels };

    residualDelay.setMaximumDelayInSamples(juce::jmax(1, distLatency));
    residualDelay.prepare(spec);
    residualDelay.setDelay((float) distLatency);
    residualDelay.reset();

    setLatencySamples(distLatency);

    pitchTracker.prepare(sampleRate, samplesPerBlock);

    updateBandLayout (f0Smoothed);
}

void AudioPluginAudioProcessor::releaseResources()
{
    // When playback stops, you can use this as an opportunity to free up any
    // spare memory, etc.
    pitchTracker.releaseResources();
}

bool AudioPluginAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
  #if JucePlugin_IsMidiEffect
    juce::ignoreUnused (layouts);
    return true;
  #else
    // This is the place where you check if the layout is supported.
    // In this template code we only support mono or stereo.
    // Some plugin hosts, such as certain GarageBand versions, will only
    // load plugins that support stereo bus layouts.
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()
     && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    // This checks if the input layout matches the output layout
   #if ! JucePlugin_IsSynth
    if (layouts.getMainOutputChannelSet() != layouts.getMainInputChannelSet())
        return false;
   #endif

    return true;
  #endif
}

void AudioPluginAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                              juce::MidiBuffer& midiMessages)
{
    juce::ignoreUnused (midiMessages);

    juce::ScopedNoDenormals noDenormals;
    auto totalNumInputChannels  = getTotalNumInputChannels();
    auto totalNumOutputChannels = getTotalNumOutputChannels();
    auto bufferLength = buffer.getNumSamples();

    // In case we have more outputs than inputs, this code clears any output
    // channels that didn't contain input data, (because these aren't
    // guaranteed to be empty - they may contain garbage).
    // This is here to avoid people getting screaming feedback
    // when they first compile a plugin, but obviously you don't need to keep
    // this code if your algorithm always overwrites all the output channels.
    for (auto i = totalNumInputChannels; i < totalNumOutputChannels; ++i)
        buffer.clear (i, 0, buffer.getNumSamples());
    
    // Feed the pitch tracker. Lock-free FIFO write, nothing else.
    if (totalNumInputChannels > 0)
        pitchTracker.pushBlock (buffer.getReadPointer (0), bufferLength);

    // One read of the tracker per block, at the start. No polling, no blocking.
    updatePitchEstimate (bufferLength);
    updateBandLayout (f0Smoothed);

    drift.advance(bufferLength);
    
    /*for (int k = 0; k < numHarmonics; ++k)
    {
        const auto ratio   = drift.ratioFor (k + 1);
        const auto centre  = bands[0][k].bandFrequency;
        const auto deltaHz = centre * ((double) ratio - 1.0);
        const auto clamped = (float) juce::jlimit (-f0Smoothed * 0.8, f0Smoothed * 0.8, deltaHz);

        //DBG("ratio: " << ratio);
        //DBG("delta hz: " << clamped);
        bands[0][k].setDrift (clamped);
        bands[1][k].setDrift (clamped);
        //DBG("absolute freq: " << bands[0][k].upShifter.getFreq());
    }*/
    
    // This is the place where you'd normally do the guts of your plugin's
    // audio processing...
    // Make sure to reset the state if your inner loop is processing
    // the samples and the outer loop is handling the channels.
    // Alternatively, you can process the samples with the channels
    // interleaved by keeping the same state.
    const auto numCh = juce::jmin (totalNumInputChannels, numChannels);

    shiftedSum.clear();
    unshiftedSum.clear();

    // Band-outer rather than sample-outer: Effect::process is block based (its
    // oversampler needs real blocks to filter, and its mix ramps across the block),
    // so a band has to be rendered across the whole buffer before it can be distorted.
    for (int k = 0; k < numActiveBands; k++)
    {
        // Harmonic number is k + 1, so k % 2 == 0 is an odd harmonic. The last band is
        // the high-end group rather than a single harmonic, so it is always kept.
        const auto isTailBand = (k == numHarmonics - 1);
        const auto keepBand   = isTailBand || ! removeEvenHarmonics || (k % 2 == 1);

        for (int ch = 0; ch < numCh; ch++)
        {
            const auto* in        = buffer.getReadPointer (ch);
            auto*       band      = bandBuffer.getWritePointer (ch);
            auto*       unshifted = unshiftedSum.getWritePointer (ch);

            for (int i = 0; i < bufferLength; i++)
            {
                const auto out = bands[ch][k].processSample (in[i]);
                band[i]       = out.shifted;        // this band alone, drifted
                unshifted[i] += out.unshifted;      // what to remove from the dry path
            }
        }

        // A dropped band was still accumulated into unshiftedSum above, so it is
        // subtracted out of the dry path and simply never added back. That is the whole
        // removal - no notch filter, no extra phase distortion.
        // (Its distortion state goes stale while skipped, which only matters if the
        // toggle is flipped mid-playback.)
        if (! keepBand)
            continue;

        // One distortion per band, fed that band in isolation. It takes both channels
        // at once, so this is numHarmonics instances, not numHarmonics * numChannels.
        if (distortionEnabled)
            dists[k].process (bandBuffer, 0, bufferLength);

        for (int ch = 0; ch < numCh; ch++)
            shiftedSum.addFrom (ch, 0, bandBuffer, ch, 0, bufferLength);
    }

    for (int ch = 0; ch < numCh; ch++)
    {
        auto*       out       = buffer.getWritePointer (ch);
        const auto* unshifted = unshiftedSum.getReadPointer (ch);
        const auto* shifted   = shiftedSum.getReadPointer (ch);

        for (int i = 0; i < bufferLength; i++)
        {
            // Everything no band captured passes through, delayed to line up with the
            // distorted bands. Without the delay the two comb-filter where they
            // overlap at the band edges.
            residualDelay.pushSample (ch, out[i] - unshifted[i]);
            out[i] = residualDelay.popSample (ch) + shifted[i];
        }
    }
}

//==============================================================================
void AudioPluginAudioProcessor::updatePitchEstimate (int numSamples)
{
    samplesSinceUpdate += numSamples;

    // Nothing new since last time: leave the estimate where it is. The glide below
    // then advances once per inference (~10 ms) rather than once per block.
    const auto count = pitchTracker.getUpdateCount();

    if (count == lastUpdateCount)
        return;

    lastUpdateCount = count;

    const auto elapsedSamples = samplesSinceUpdate;
    samplesSinceUpdate = 0;

    const auto raw  = (double) pitchTracker.getF0();
    const auto conf = pitchTracker.getConfidence();

    // No estimate yet, or not confident: hold the last good value. Following the
    // tracker through a rest is far more audible than being slightly stale.
    if (raw <= 0.0 || conf < confidenceThreshold)
    {
        jumpAgreement = 0;
        return;
    }

    const auto centsAway = 1200.0 * std::log2 (raw / f0Smoothed);

    if (std::abs (centsAway) > jumpThresholdCents)
    {
        // Either a real note change or a single-frame octave error. Only jump once
        // successive estimates agree with each other.
        if (jumpCandidate > 0.0 && std::abs (1200.0 * std::log2 (raw / jumpCandidate)) < 50.0)
        {
            ++jumpAgreement;
        }
        else
        {
            jumpCandidate = raw;
            jumpAgreement = 1;
        }

        if (jumpAgreement >= jumpFramesRequired)
        {
            f0Smoothed    = raw;
            jumpAgreement = 0;
        }
    }
    else
    {
        jumpAgreement = 0;

        // Glide, capped in cents per second: fast enough for vibrato, too slow to
        // teleport on a bad frame.
        const auto maxCents = slewCentsPerSecond * elapsedSamples / currentSampleRate;
        f0Smoothed *= std::pow (2.0, juce::jlimit (-maxCents, maxCents, centsAway) / 1200.0);
    }
}

void AudioPluginAudioProcessor::updateBandLayout (double fundamental)
{
    const auto nyquistLimit = currentSampleRate * 0.45;

    numActiveBands = 0;

    for (int k = 0; k < numHarmonics; ++k)
    {
        const auto isTail = (k == numHarmonics - 1);
        double centre;

        if (! isTail)
        {
            centre = fundamental * (k + 1);
        }
        else
        {
            const auto lo = (numHarmonics - 0.5) * fundamental;
            const auto hi = juce::jmin (2.0 * lo, nyquistLimit);
            centre = (lo + hi) * 0.5;
        }

        // A carrier above Nyquist aliases rather than going quiet. If this truncates
        // before reaching the tail band, the high end just stays in the residual.
        if (centre >= nyquistLimit)
            break;

        for (int ch = 0; ch < numChannels; ++ch)
            bands[ch][k].setCentre (centre);

        ++numActiveBands;
    }

    // Cutoffs are the expensive half: makeLowPass heap-allocates, so only redesign
    // when the fundamental has actually moved, and design one set rather than one
    // per band. Four allocations instead of numHarmonics * numChannels * 2.
    const auto movedCents = f0AtLastRedesign > 0.0
                              ? std::abs (1200.0 * std::log2 (fundamental / f0AtLastRedesign))
                              : 1.0e6;

    if (movedCents > 1.0)
    {
        const auto narrowCut = juce::jlimit (10.0, nyquistLimit, fundamental * 0.5);
        auto nA = juce::dsp::IIR::Coefficients<float>::makeLowPass (currentSampleRate, narrowCut, 0.54119610f);
        auto nB = juce::dsp::IIR::Coefficients<float>::makeLowPass (currentSampleRate, narrowCut, 1.30656296f);

        const auto lo      = (numHarmonics - 0.5) * fundamental;
        const auto hi      = juce::jmin (2.0 * lo, nyquistLimit);
        const auto tailCut = juce::jlimit (10.0, nyquistLimit, (hi - lo) * 0.5);
        auto tA = juce::dsp::IIR::Coefficients<float>::makeLowPass (currentSampleRate, tailCut, 0.54119610f);
        auto tB = juce::dsp::IIR::Coefficients<float>::makeLowPass (currentSampleRate, tailCut, 1.30656296f);

        for (int k = 0; k < numActiveBands; ++k)
        {
            const auto isTail = (k == numHarmonics - 1);

            for (int ch = 0; ch < numChannels; ++ch)
                bands[ch][k].setCoefficients (isTail ? tA : nA, isTail ? tB : nB);
        }

        f0AtLastRedesign = fundamental;
    }
}

//==============================================================================
bool AudioPluginAudioProcessor::hasEditor() const
{
    return true; // (change this to false if you choose to not supply an editor)
}

juce::AudioProcessorEditor* AudioPluginAudioProcessor::createEditor()
{
    return new AudioPluginAudioProcessorEditor (*this);
}

//==============================================================================
void AudioPluginAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    // You should use this method to store your parameters in the memory block.
    // You could do that either as raw data, or use the XML or ValueTree classes
    // as intermediaries to make it easy to save and load complex data.
    juce::ignoreUnused (destData);
}

void AudioPluginAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    // You should use this method to restore your parameters from this memory block,
    // whose contents will have been created by the getStateInformation() call.
    juce::ignoreUnused (data, sizeInBytes);
}

//==============================================================================
// This creates new instances of the plugin..
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new AudioPluginAudioProcessor();
}
