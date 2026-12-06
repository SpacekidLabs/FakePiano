#pragma once

#include "DeterministicRng.h"

#include <array>
#include <vector>
#include <cstdint>

namespace fakepiano
{
struct FeltPianoParameters
{
    float felt = 0.65f;
    float dynamics = 0.65f;
    float mechanics = 0.70f;
    float imperfection = 0.55f;
    float stereoWidth = 0.75f;
    float outputDb = -6.0f;
    // 0.5 is the modelled piano as it was before this control existed.
    // Below: idealised, ending in a fully synthetic tone. Above: fuller
    // body, more bass and mechanical detail, and a synthesized room.
    float realism = 0.5f;
};

struct StereoSample
{
    float left = 0.0f;
    float right = 0.0f;
};

// A small, dark room built from an eight-line feedback delay network.
// Procedural: no impulse response, no samples.
class SmallRoom
{
public:
    void prepare (double sampleRate);
    void clear() noexcept;
    [[nodiscard]] StereoSample process (float input) noexcept;

private:
    static constexpr int lineCount = 8;
    std::array<std::vector<float>, lineCount> lines;
    std::array<int, lineCount> positions {};
    std::array<float, lineCount> feedback {};
    std::array<float, lineCount> lowpass {};
    std::vector<float> predelay;
    int predelayPosition = 0;
    float damping = 0.5f;
    float inputLowpass = 0.0f;
    float inputCoefficient = 0.5f;
};

// Prepared piano (FakePiano#14): an object between the strings of a range of
// keys, at a point along them (a fraction of the speaking length).
enum class PreparationType
{
    none = 0,
    bolt,   // a bolt or screw: a point mass, inharmonic gong-like partials
    rubber, // a rubber wedge: a lossy point damper, a pitched thud
    paper   // paper or foil: a rattle that buzzes when played hard
};

struct Preparation
{
    PreparationType type = PreparationType::none;
    int lowNote = 48;
    int highNote = 55;
    float position = 0.12f; // 0.02 .. 0.5 of the string from the bridge
    float amount = 1.0f;    // 0 .. 1
};

class FeltPianoEngine
{
public:
    static constexpr int maximumPreparations = 4;
    using Preparations = std::array<Preparation, maximumPreparations>;

    static constexpr int minimumMidiNote = 36;
    static constexpr int maximumMidiNote = 96;
    static constexpr int numberOfKeys = maximumMidiNote - minimumMidiNote + 1;
    static constexpr int maximumActiveKeys = 32;
    static constexpr std::uint64_t defaultPatchSeed = 0xF37A2026ULL;

    void prepare (double newSampleRate,
                  std::uint64_t newPatchSeed = defaultPatchSeed) noexcept;
    void reset() noexcept;

    void setParameters (const FeltPianoParameters& newParameters) noexcept;
    [[nodiscard]] const FeltPianoParameters& getParameters() const noexcept;

    // frequency: the key's pitch in Hz from a tuning master (MTS-ESP), or 0
    // for equal temperament. A key whose pitch changes is re-strung on its
    // next strike; its tone and decay stay those of its place on the keyboard.
    void noteOn (int midiNote, float velocity, float frequency = 0.0f) noexcept;
    void noteOff (int midiNote) noexcept;
    // Re-strings a silent key ahead of its next strike, so that a new tuning
    // costs nothing at note-on. Returns true if the key had to be re-strung.
    bool tuneIdleKey (int midiNote, float frequency) noexcept;
    void setSustainPedal (bool isDown) noexcept;
    // The preparation list, and the Prepare amount that scales all of it
    // (0 = an unprepared piano, bit-identical to before). A key takes the
    // first preparation whose range holds it; changes reach a key on its
    // next strike from silence, so ringing strings never jump.
    void setPreparations (const Preparations& newPreparations) noexcept;
    void setPrepareAmount (float amount) noexcept { prepareAmount = clamp01 (amount); }
    // The upright's middle-pedal felt rail (FakePiano#15): a strip of felt
    // between the hammers and the strings. It changes the next strikes only;
    // strings already ringing carry on.
    void setFeltMute (bool isOn) noexcept { feltMute = isOn; }
    [[nodiscard]] bool isFeltMuteOn() const noexcept { return feltMute; }
    void allNotesOff (bool immediate = false) noexcept;

    [[nodiscard]] StereoSample processSample() noexcept;
    [[nodiscard]] int getActiveKeyCount() const noexcept;
    [[nodiscard]] bool isPrepared() const noexcept;

private:
    static constexpr int maximumPrimaryModes = 64;
    static constexpr int maximumModes = 84;
    static constexpr int maximumPrimaryStrings = 3;
    static constexpr int maximumWaveguideDelaySamples = 4096;
    static constexpr int waveguideDispersionSectionCount = 6;
    static constexpr int bassDispersionBiquadCount = 4;
    static constexpr int maximumHammerCombDelaySamples = 512;
    static constexpr int hammerContactSlotsPerKey = 2;
    static constexpr int transientSlotsPerKey = 4;
    static constexpr int mechanicalModeCount = 4;
    static constexpr int lowSoundboardModeCount = 48;
    static constexpr int highSoundboardModeCount = 24;
    static constexpr int soundboardModeCount = lowSoundboardModeCount
                                                + highSoundboardModeCount;
    static constexpr int sympatheticPartialCount = 6;
    static constexpr int bridgeRegionCount = 4;
    static constexpr int longitudinalModeCount = 2;

    struct Mode
    {
        float frequency = 0.0f;
        float subtleFrequency = 0.0f;
        float extremeFrequency = 0.0f;
        float cosine = 1.0f;
        float targetCosine = 1.0f;
        float settledCosine = 1.0f;
        float pitchDerivativePerCent = 0.0f;
        float pitchRelaxScale = 1.0f;
        float subtleCosine = 1.0f;
        float extremeCosine = 1.0f;
        float sine = 0.0f;
        float subtleSine = 0.0f;
        float extremeSine = 0.0f;
        float naturalRadius = 0.0f;
        float subtleNaturalRadius = 0.0f;
        float extremeNaturalRadius = 0.0f;
        float dampedRadius = 0.0f;
        float subtleDampedRadius = 0.0f;
        float extremeDampedRadius = 0.0f;
        float currentRadius = 0.0f;
        float targetRadius = 0.0f;
        float state1 = 0.0f;
        float state2 = 0.0f;
        float pendingExcitation = 0.0f;
        float stringWeight = 1.0f;
        float bridgeWeight = 1.0f;
        float unisonCouplingRate = 0.0f;
        int partial = 1;
        int stringIndex = 0;
        int stringCount = 1;
        int contactDelaySamples = 0;
        int damperOrder = 0;
        int dampingDelaySamples = 0;

        void clear() noexcept;
        [[nodiscard]] float process (float coefficientSmoothing,
                                     float pitchRelaxSmoothing) noexcept;
    };

    struct FirstOrderAllpass
    {
        float coefficient = 0.0f;
        float inputState = 0.0f;
        float outputState = 0.0f;

        [[nodiscard]] float process (float input) noexcept;
        void clear() noexcept;
    };

    struct SecondOrderAllpass
    {
        float a1 = 0.0f;
        float a2 = 0.0f;
        float input1 = 0.0f;
        float input2 = 0.0f;
        float output1 = 0.0f;
        float output2 = 0.0f;

        [[nodiscard]] float process (float input) noexcept;
        void clear() noexcept;
    };

    struct WaveguideString
    {
        std::array<float, maximumWaveguideDelaySamples> delayLine {};
        std::array<FirstOrderAllpass, waveguideDispersionSectionCount> dispersion {};
        std::array<SecondOrderAllpass, bassDispersionBiquadCount> bassDispersion {};
        FirstOrderAllpass tuning {};
        float frequency = 440.0f;
        float subtleFrequency = 440.0f;
        float extremeFrequency = 440.0f;
        float naturalLoopGain = 0.999f;
        float dampedLoopGain = 0.95f;
        float currentLoopGain = 0.999f;
        float targetLoopGain = 0.999f;
        float naturalLossPole = 0.0f;
        float dampedLossPole = 0.0f;
        float currentLossPole = 0.0f;
        float targetLossPole = 0.0f;
        float lossState = 0.0f;
        float stringWeight = 1.0f;
        float bridgeWeight = 1.0f;
        float incoming = 0.0f;
        float previousIncoming = 0.0f;
        float reflected = 0.0f;
        int delaySamples = 2;
        int writeIndex = 0;
        int primingSamples = 2;
        int dispersionSectionCount = 0;
        int bassDispersionCount = 0;
        int damperOrder = 0;
        int dampingDelaySamples = 0;

        // the object on this string, in the loop (all passive: the damper
        // comb's gain is at most 1, the allpass comb's exactly 1, the rattle
        // only ever takes away)
        static constexpr int preparationHistorySize = maximumWaveguideDelaySamples;
        std::array<float, preparationHistorySize> preparationHistory {};
        PreparationType preparationType = PreparationType::none;
        int preparationIndex = 0;
        int preparationDelay = 1;
        float preparationDamper = 0.0f;
        float preparationAllpass = 0.0f;
        float preparationKeep = 1.0f;
        float preparationRattle = 0.0f;
        float preparationGap = 1.0f;
        std::uint32_t rattleNoise = 0x9e3779b9u;

        [[nodiscard]] float prepare (float value) noexcept;
        void clearPreparation() noexcept;
        [[nodiscard]] float readIncoming() noexcept;
        void writeReflected (float value) noexcept;
        void clear() noexcept;
    };

    enum class TransientType
    {
        keyBed,
        keyRelease,
        damper
    };

    struct MechanicalTransient
    {
        bool active = false;
        int delaySamples = 0;
        float attackState = 0.0f;
        float decayState = 0.0f;
        float attackCoefficient = 0.0f;
        float decayCoefficient = 0.0f;
        std::array<float, mechanicalModeCount> oscillatorSin {};
        std::array<float, mechanicalModeCount> oscillatorCos {};
        std::array<float, mechanicalModeCount> rotationSin {};
        std::array<float, mechanicalModeCount> rotationCos {};
        std::array<float, mechanicalModeCount> modalDecay {};
        std::array<float, mechanicalModeCount> modalGain {};
        float gain = 0.0f;
        DeterministicRng random { 1 };

        void start (TransientType type,
                    double sampleRate,
                    std::uint64_t seed,
                    float velocityTexture,
                    float variation,
                    float registerPosition,
                    int delay) noexcept;
        [[nodiscard]] float process() noexcept;
        void clear() noexcept;
        [[nodiscard]] float approximateLevel() const noexcept;
    };

    struct HammerContact
    {
        std::array<float, maximumModes> modeGains {};
        std::array<float, maximumModes> observationGains {};
        std::array<float, maximumPrimaryStrings> stringGains {};
        std::array<float, maximumPrimaryStrings> stringObservationGains {};
        std::array<float, maximumPrimaryStrings> excitationStates {};
        std::array<float, maximumPrimaryStrings> excitationStates2 {};
        std::array<float, maximumPrimaryStrings> excitationCoefficients {};
        std::array<float, maximumPrimaryStrings> hammerCombDelaySamples {};
        std::array<std::array<float, maximumHammerCombDelaySamples>,
                   maximumPrimaryStrings> hammerCombHistory {};
        std::array<float, 12> forceHistory {};
        bool active = false;
        bool compressionStarted = false;
        bool contactFinished = false;
        int sampleIndex = 0;
        int contactSamples = 1;
        int maximumContactSamples = 1;
        int maximumDelaySamples = 0;
        int releaseSamplesRemaining = 0;
        float bodyGain = 0.0f;
        float hammerPosition = 0.0f;
        float hammerVelocity = 0.0f;
        float hammerStiffness = 0.0f;
        float hammerExponent = 2.5f;
        float forceNormalisation = 1.0f;
        float stringMotionScale = 1.0f;
        float previousStringPosition = 0.0f;
        float feltHysteresis = 0.0f;
        std::array<int, maximumPrimaryStrings> hammerCombWriteIndices {};

        [[nodiscard]] float processForce (float stringPosition) noexcept;
        [[nodiscard]] float processStringExcitation (int stringIndex,
                                                     float force) noexcept;
        [[nodiscard]] float forceForDelay (int delaySamples) const noexcept;
        void clear() noexcept;
        [[nodiscard]] float approximateLevel() const noexcept;
    };

    // The far, idealised end of Realism: plain harmonic partials and a short
    // bell partial with clean exponential decays, like an e-piano tone.
    struct SyntheticVoice
    {
        static constexpr int partialCount = 6;
        std::array<float, partialCount> sine {};
        std::array<float, partialCount> cosine {};
        std::array<float, partialCount> rotationSine {};
        std::array<float, partialCount> rotationCosine {};
        std::array<float, partialCount> gain {};
        std::array<float, partialCount> decay {};
        float releaseDecay = 1.0f;
        float envelope = 0.0f;
        float attackCoefficient = 0.0f;
        bool active = false;
        bool released = false;

        [[nodiscard]] float process() noexcept;
        [[nodiscard]] float level() const noexcept;
        void clear() noexcept;
    };

    struct LongitudinalMode
    {
        float coefficient1 = 0.0f;
        float coefficient2 = 0.0f;
        float inputGain = 0.0f;
        float outputGain = 0.0f;
        float state1 = 0.0f;
        float state2 = 0.0f;

        [[nodiscard]] float process (float input) noexcept;
        void clear() noexcept;
    };

    struct Biquad
    {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
        float state1 = 0.0f;
        float state2 = 0.0f;

        [[nodiscard]] float process (float input) noexcept;
        void clear() noexcept;
    };

    struct PianoKey
    {
        std::array<Mode, maximumModes> modes {};
        std::array<WaveguideString, maximumPrimaryStrings> strings {};
        std::array<HammerContact, hammerContactSlotsPerKey> hammerContacts {};
        std::array<MechanicalTransient, transientSlotsPerKey> transients {};
        std::array<LongitudinalMode, longitudinalModeCount> longitudinalModes {};
        SyntheticVoice synthetic {};
        std::array<float, 4> spectralAnchors {};
        std::uint64_t keySeed = 0;
        std::uint32_t strikeCounter = 0;
        std::uint64_t age = 0;
        int midiNote = 0;
        float tunedFrequency = 0.0f;
        int modeCount = 0;
        int stringCount = 0;
        int heldCount = 0;
        bool active = false;
        bool keyDown = false;
        bool heldBySustain = false;
        // Set when Imperfection or Realism changed since this key's string
        // loops were built; the rebuild waits for the key's next fresh strike.
        bool organicStale = false;
        float pitchPersonality = 0.0f;
        float decayPersonality = 0.0f;
        float inharmonicityPersonality = 0.0f;
        float hammerPersonality = 0.0f;
        float panPersonality = 0.0f;
        float mechanicsPersonality = 0.0f;
        float mechanicalOutputGain = 0.0f;
        float lastVelocity = 0.5f;
        float panLeft = 0.70710678f;
        float panRight = 0.70710678f;
        float targetPanLeft = 0.70710678f;
        float targetPanRight = 0.70710678f;
        float bridgePosition = 0.5f;
        float bridgeForceScale = 1.0f;
        float pitchRelaxSmoothing = 0.0f;
        float smoothedEnergy = 0.0f;
        float previousTension = 0.0f;
        float tensionHighPass = 0.0f;
        float directRadiationState1 = 0.0f;
        float directRadiationState2 = 0.0f;
        float bodyRadiationState1 = 0.0f;
        float bodyRadiationState2 = 0.0f;
        float radiationCoefficient = 1.0f;
        float radiationNormalisation = 1.0f;
        Biquad directH2Dip {};
        Biquad bodyH2Dip {};
        float longitudinalAmount = 0.0f;
        float waveguideHammerPosition = 0.0f;
        int quietSamples = 0;

        void clearAudioState() noexcept;
    };

    struct SoundboardMode
    {
        float coefficient1 = 0.0f;
        float coefficient2 = 0.0f;
        float inputGain = 0.0f;
        float state1 = 0.0f;
        float state2 = 0.0f;
        float feedbackState1 = 0.0f; // copy driven by the unfiltered bridge force
        float feedbackState2 = 0.0f;
        float leftGain = 0.0f;
        float rightGain = 0.0f;
        float velocityNormalisation = 1.0f;
        float feedbackParticipation = 0.0f;
        std::array<float, bridgeRegionCount> regionCoupling {};
        float legacyBassCoupling = 1.0f;
        float legacyTrebleCoupling = 1.0f;

        [[nodiscard]] float process (float input) noexcept;
        [[nodiscard]] float processFeedback (float input) noexcept;
        void clear() noexcept;
    };

    struct SympatheticMode
    {
        float cosine = 1.0f;
        float naturalRadius = 0.0f;
        float dampedRadius = 0.0f;
        float currentRadius = 0.0f;
        float inputCoefficient = 0.0f;
        float outputWeight = 0.0f;
        float state1 = 0.0f;
        float state2 = 0.0f;

        [[nodiscard]] float process (float input,
                                     bool damperOpen,
                                     float coefficientSmoothing) noexcept;
        void clear() noexcept;
    };

    struct SympatheticKey
    {
        std::array<SympatheticMode, sympatheticPartialCount> modes {};
        float bridgePosition = 0.5f;
    };

    void initialiseKeyPersonality (PianoKey& key, int midiNote) noexcept;
    void configureKeyModes (PianoKey& key) noexcept;
    void configureKeyWaveguides (PianoKey& key) noexcept;
    void configureLongitudinalModes (PianoKey& key) noexcept;
    void applyImperfectionToKeyModes (PianoKey& key, bool resetSmoothing) noexcept;
    void applyImperfectionToWaveguides (PianoKey& key, bool resetState) noexcept;
    void configureSoundboard() noexcept;
    void configureSympatheticStrings() noexcept;
    void configureSympatheticString (int keyIndex, float fundamental) noexcept;
    bool retuneKey (PianoKey& key, float frequency) noexcept;
    void updateStereoPans() noexcept;
    void updateMechanicalGains() noexcept;
    void injectStrike (PianoKey& key, float velocity) noexcept;
    void applyPreparation (PianoKey& key) noexcept;
    void startSyntheticVoice (PianoKey& key, float velocity) noexcept;
    void updateRealismTargets() noexcept;
    [[nodiscard]] float organicLevel() const noexcept;
    void beginDamping (PianoKey& key, bool addDamperNoise) noexcept;
    void setNaturalDecay (PianoKey& key) noexcept;
    void launchTransient (PianoKey& key,
                          TransientType type,
                          float velocityTexture,
                          float variation,
                          int delaySamples) noexcept;
    [[nodiscard]] PianoKey* chooseKeyToSteal() noexcept;
    [[nodiscard]] static float midiNoteToFrequency (int midiNote) noexcept;
    [[nodiscard]] static float decibelsToGain (float decibels) noexcept;
    [[nodiscard]] static float clamp01 (float value) noexcept;
    [[nodiscard]] static float interpolateAnchors (const std::array<float, 4>& anchors,
                                                   int partial) noexcept;

    std::array<PianoKey, numberOfKeys> keys {};
    std::array<SoundboardMode, soundboardModeCount> soundboard {};
    std::array<SympatheticKey, numberOfKeys> sympatheticStrings {};
    std::array<float, bridgeRegionCount> soundboardReturnRegions {};
    float soundboardReturnBass = 0.0f;
    float soundboardReturnTreble = 0.0f;
    FeltPianoParameters parameters {};
    double sampleRate = 48000.0;
    std::uint64_t patchSeed = defaultPatchSeed;
    std::uint64_t ageCounter = 0;
    bool sustainPedalDown = false;
    bool feltMute = false;
    Preparations preparations {};
    float prepareAmount = 0.0f;
    bool prepared = false;
    float radiusSmoothing = 0.0f;
    float energySmoothing = 0.0f;
    float panSmoothing = 0.0f;
    float outputGain = 0.5f;
    float targetOutputGain = 0.5f;
    float outputSmoothing = 0.0f;
    float dcInputLeft = 0.0f;
    float dcInputRight = 0.0f;
    float dcOutputLeft = 0.0f;
    float dcOutputRight = 0.0f;
    float dcCoefficient = 0.0f;
    float tensionDcCoefficient = 0.0f;
    // The soundboard radiates the lowest fundamentals weakly: in both
    // references the bass's second partial is louder than its first.
    Biquad radiationHighPassLeft {};
    Biquad radiationHighPassRight {};
    float currentStereoWidth = 0.75f;
    // Realism split into its two halves, each 0..1 and 0 at the midpoint.
    float targetRealismDown = 0.0f;
    float targetRealismUp = 0.0f;
    float realismDown = 0.0f;
    float realismUp = 0.0f;
    SmallRoom room;
    bool roomActive = false;
};
} // namespace fakepiano
