#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

class BassMorphAudioProcessor : public juce::AudioProcessor
{
public:
    BassMorphAudioProcessor();
    ~BassMorphAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "BassMorph"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void updateFormants (float vowelPos, float shift, float q);

    // Simple zero-delay-feedback state variable filter, normalised band-pass output
    struct SVF
    {
        float s1 = 0.0f, s2 = 0.0f;
        float g = 0.0f, k = 1.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;

        void set (float fc, float q, float sr)
        {
            g = std::tan (juce::MathConstants<float>::pi * fc / sr);
            k = 1.0f / q;
            a1 = 1.0f / (1.0f + g * (g + k));
            a2 = g * a1;
            a3 = g * a2;
        }

        float bandpass (float v0)
        {
            const float v3 = v0 - s2;
            const float v1 = a1 * s1 + a2 * v3;
            const float v2 = s2 + a2 * s1 + a3 * v3;
            s1 = 2.0f * v1 - s1;
            s2 = 2.0f * v2 - s2;
            return v1 * k;
        }

        void reset() { s1 = s2 = 0.0f; }
    };

    // Upward + downward compressor for one band (the "OTT" idea)
    struct BandComp
    {
        float env = 0.0f;

        float process (float x, float atkCoef, float relCoef)
        {
            const float lvl = std::abs (x);
            const float coef = lvl > env ? atkCoef : relCoef;
            env = coef * env + (1.0f - coef) * lvl;

            const float db = juce::Decibels::gainToDecibels (env, -100.0f);
            const float downThr = -20.0f;
            const float upThr = -42.0f;
            float gainDb = 0.0f;

            if (db > downThr)
                gainDb = -(db - downThr) * 0.8f;
            else if (db < upThr)
                gainDb = juce::jmin ((upThr - db) * 0.7f, 18.0f);

            return x * juce::Decibels::decibelsToGain (gainDb);
        }

        void reset() { env = 0.0f; }
    };

    SVF svf[2][3];
    BandComp comp[2][3];
    juce::dsp::LinkwitzRileyFilter<float> split1; // low / rest
    juce::dsp::LinkwitzRileyFilter<float> split2; // mid / high

    float bodyLP[2] { 0.0f, 0.0f };
    float bodyCoef = 0.02f;
    float lfoPhase = 0.0f;
    float atkCoef = 0.9f, relCoef = 0.999f;
    double sr = 44100.0;

    juce::SmoothedValue<float> inGain, mixAmt, outGain;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BassMorphAudioProcessor)
};
