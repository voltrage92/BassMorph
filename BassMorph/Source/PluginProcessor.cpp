#include "PluginProcessor.h"

namespace
{
    // Formant frequencies (F1, F2, F3) for A, E, I, O, U
    constexpr float kVowels[5][3] = {
        { 600.0f, 1040.0f, 2250.0f }, // A
        { 400.0f, 1620.0f, 2400.0f }, // E
        { 250.0f, 1750.0f, 2600.0f }, // I
        { 400.0f,  750.0f, 2400.0f }, // O
        { 350.0f,  600.0f, 2400.0f }  // U
    };

    constexpr float kFormantGain[3] = { 1.0f, 0.8f, 0.5f };

    float softClip (float x)
    {
        const float a = std::abs (x);
        if (a <= 0.9f)
            return x;
        const float y = 0.9f + 0.1f * std::tanh ((a - 0.9f) / 0.1f);
        return x < 0.0f ? -y : y;
    }
}

BassMorphAudioProcessor::BassMorphAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
}

juce::AudioProcessorValueTreeState::ParameterLayout BassMorphAudioProcessor::createLayout()
{
    using juce::AudioParameterFloat;
    using juce::AudioParameterFloatAttributes;
    using juce::NormalisableRange;
    using juce::ParameterID;

    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "input", 1 }, "Input",
        NormalisableRange<float> (-24.0f, 24.0f, 0.01f), 0.0f,
        AudioParameterFloatAttributes().withLabel ("dB")));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "drive", 1 }, "Drive",
        NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.4f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "vowel", 1 }, "Vowel (A E I O U)",
        NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.2f));

    {
        NormalisableRange<float> r (0.5f, 2.0f, 0.001f);
        r.setSkewForCentre (1.0f);
        layout.add (std::make_unique<AudioParameterFloat> (
            ParameterID { "shift", 1 }, "Formant Shift", r, 1.0f,
            AudioParameterFloatAttributes().withLabel ("x")));
    }

    {
        NormalisableRange<float> r (1.0f, 20.0f, 0.01f);
        r.setSkewForCentre (5.0f);
        layout.add (std::make_unique<AudioParameterFloat> (
            ParameterID { "res", 1 }, "Resonance", r, 6.0f));
    }

    {
        NormalisableRange<float> r (0.05f, 12.0f, 0.01f);
        r.setSkewForCentre (1.5f);
        layout.add (std::make_unique<AudioParameterFloat> (
            ParameterID { "lfoRate", 1 }, "Vowel LFO Rate", r, 1.0f,
            AudioParameterFloatAttributes().withLabel ("Hz")));
    }

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "lfoDepth", 1 }, "Vowel LFO Depth",
        NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.5f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "body", 1 }, "Body (Sub)",
        NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.3f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "ott", 1 }, "OTT Squash",
        NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.6f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "mix", 1 }, "Dry/Wet",
        NormalisableRange<float> (0.0f, 1.0f, 0.001f), 1.0f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { "output", 1 }, "Output",
        NormalisableRange<float> (-24.0f, 6.0f, 0.01f), -6.0f,
        AudioParameterFloatAttributes().withLabel ("dB")));

    return layout;
}

void BassMorphAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sr = sampleRate;

    juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) samplesPerBlock, 2 };

    split1.prepare (spec);
    split1.setCutoffFrequency (200.0f);
    split1.reset();

    split2.prepare (spec);
    split2.setCutoffFrequency (2500.0f);
    split2.reset();

    for (int ch = 0; ch < 2; ++ch)
    {
        bodyLP[ch] = 0.0f;
        for (int k = 0; k < 3; ++k)
        {
            svf[ch][k].reset();
            comp[ch][k].reset();
        }
    }

    bodyCoef = 1.0f - std::exp (-juce::MathConstants<float>::twoPi * 120.0f / (float) sr);
    atkCoef = std::exp (-1.0f / (0.005f * (float) sr));
    relCoef = std::exp (-1.0f / (0.100f * (float) sr));
    lfoPhase = 0.0f;

    inGain.reset (sampleRate, 0.03);
    mixAmt.reset (sampleRate, 0.03);
    outGain.reset (sampleRate, 0.03);
    inGain.setCurrentAndTargetValue (1.0f);
    mixAmt.setCurrentAndTargetValue (1.0f);
    outGain.setCurrentAndTargetValue (0.5f);

    updateFormants (0.2f, 1.0f, 6.0f);
}

bool BassMorphAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();

    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;

    return out == layouts.getMainInputChannelSet();
}

void BassMorphAudioProcessor::updateFormants (float vowelPos, float shift, float q)
{
    const float pos = juce::jlimit (0.0f, 1.0f, vowelPos) * 4.0f;
    const int i = juce::jmin ((int) std::floor (pos), 3);
    const float f = pos - (float) i;
    const float maxFreq = 0.45f * (float) sr;

    for (int k = 0; k < 3; ++k)
    {
        float freq = (kVowels[i][k] + (kVowels[i + 1][k] - kVowels[i][k]) * f) * shift;
        freq = juce::jlimit (20.0f, maxFreq, freq);

        for (int ch = 0; ch < 2; ++ch)
            svf[ch][k].set (freq, q, (float) sr);
    }
}

void BassMorphAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int totalIn = getTotalNumInputChannels();
    const int totalOut = getTotalNumOutputChannels();
    const int numSamples = buffer.getNumSamples();

    for (int ch = totalIn; ch < totalOut; ++ch)
        buffer.clear (ch, 0, numSamples);

    const int numCh = juce::jmin (buffer.getNumChannels(), 2);

    // Read parameters
    const float inputDb  = apvts.getRawParameterValue ("input")->load();
    const float drive    = apvts.getRawParameterValue ("drive")->load();
    const float vowel    = apvts.getRawParameterValue ("vowel")->load();
    const float shift    = apvts.getRawParameterValue ("shift")->load();
    const float q        = apvts.getRawParameterValue ("res")->load();
    const float lfoRate  = apvts.getRawParameterValue ("lfoRate")->load();
    const float lfoDepth = apvts.getRawParameterValue ("lfoDepth")->load();
    const float body     = apvts.getRawParameterValue ("body")->load();
    const float ott      = apvts.getRawParameterValue ("ott")->load();
    const float mix      = apvts.getRawParameterValue ("mix")->load();
    const float outDb    = apvts.getRawParameterValue ("output")->load();

    inGain.setTargetValue (juce::Decibels::decibelsToGain (inputDb));
    mixAmt.setTargetValue (mix);
    outGain.setTargetValue (juce::Decibels::decibelsToGain (outDb));

    const float preGain = 1.0f + drive * 14.0f;
    const float postGain = 1.0f + drive * 2.0f;
    const float makeup = 1.5f * std::sqrt (q);
    const float lfoInc = lfoRate / (float) sr;

    float* channels[2] = { nullptr, nullptr };
    for (int ch = 0; ch < numCh; ++ch)
        channels[ch] = buffer.getWritePointer (ch);

    for (int n = 0; n < numSamples; ++n)
    {
        // Vowel LFO + formant coefficient update (every 16 samples)
        lfoPhase += lfoInc;
        if (lfoPhase >= 1.0f)
            lfoPhase -= 1.0f;

        if ((n & 15) == 0)
        {
            const float mod = std::sin (juce::MathConstants<float>::twoPi * lfoPhase);
            const float vNow = juce::jlimit (0.0f, 1.0f, vowel + lfoDepth * 0.5f * mod);
            updateFormants (vNow, shift, q);
        }

        const float g = inGain.getNextValue();
        const float m = mixAmt.getNextValue();
        const float o = outGain.getNextValue();

        for (int ch = 0; ch < numCh; ++ch)
        {
            const float dry = channels[ch][n];
            const float pre = std::tanh (dry * g * preGain);

            // Body: low-passed copy so the bass keeps its low end
            bodyLP[ch] += bodyCoef * (pre - bodyLP[ch]);

            // Formant bank
            float fsum = 0.0f;
            for (int k = 0; k < 3; ++k)
                fsum += svf[ch][k].bandpass (pre) * kFormantGain[k];

            float wet = fsum * makeup + bodyLP[ch] * body * 1.5f;
            wet = std::tanh (wet * postGain);

            // OTT-style 3-band up/down compression
            if (ott > 0.0001f)
            {
                float low, rest, mid, high;
                split1.processSample (ch, wet, low, rest);
                split2.processSample (ch, rest, mid, high);

                low  = comp[ch][0].process (low,  atkCoef, relCoef);
                mid  = comp[ch][1].process (mid,  atkCoef, relCoef);
                high = comp[ch][2].process (high, atkCoef, relCoef);

                const float squashed = low + mid + high;
                wet = wet * (1.0f - ott) + squashed * ott;
            }

            float out = dry * (1.0f - m) + wet * m;
            out *= o;
            channels[ch][n] = softClip (out);
        }
    }
}

juce::AudioProcessorEditor* BassMorphAudioProcessor::createEditor()
{
    return new juce::GenericAudioProcessorEditor (*this);
}

void BassMorphAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void BassMorphAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));

    if (xml != nullptr && xml->hasTagName (apvts.state.getType()))
        apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

// Required entry point for the plugin
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new BassMorphAudioProcessor();
}
