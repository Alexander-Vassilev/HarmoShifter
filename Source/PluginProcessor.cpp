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
    juce::ignoreUnused (sampleRate, samplesPerBlock);
    
    for (int ch = 0; ch < numChannels; ch++) {
        for (int k = 0; k < numHarmonics; k++) {
            double centre, cutoff;

            if (k < numHarmonics - 1)
            {
                centre = f0 * (k + 1);      // one harmonic per band
                cutoff = f0 / 2.0;          // half the harmonic spacing
            }
            else
            {
                const auto lo = (numHarmonics - 0.5) * f0;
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

    drift.advance(bufferLength);
    
    /*for (int k = 0; k < numHarmonics; ++k)
    {
        const auto ratio   = drift.ratioFor (k + 1);
        const auto centre  = bands[0][k].bandFrequency;
        const auto deltaHz = centre * ((double) ratio - 1.0);
        const auto clamped = (float) juce::jlimit (-f0 * 0.8, f0 * 0.8, deltaHz);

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
    for (int k = 0; k < numHarmonics; k++)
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
