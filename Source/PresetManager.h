#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <map>
#include <vector>

// ==============================================================================
// WAVESURFER — presets. Factory presets (built in, by category) and user presets
// (XML files, one sub-folder per category). Message thread only.
//
// A preset holds every parameter except the monitoring/session ones: Bypass, Delta and
// Boost (the global listening level) are left where the user put them.
// Factory values are starting points by ear, not measurements.
// ==============================================================================
class PresetManager {
public:
    struct Preset {
        juce::String category, name;
        bool factory = false;
        juce::File file;                                  // user presets only
        std::map<juce::String, float> values;             // parameter id -> natural value
        juce::String displayName() const { return category + " / " + name; }
    };

    static constexpr const char* fileExtension = ".wspreset";
    static constexpr const char* userCategory = "User";

    explicit PresetManager(juce::AudioProcessorValueTreeState& state);

    static const juce::StringArray& presetParameterIDs();
    static const std::vector<Preset>& factoryPresets();
    static juce::StringArray factoryCategories();

    juce::File userFolder() const;                        // created on demand
    std::vector<Preset> scanUserPresets() const;          // sorted by category, then name
    juce::StringArray userCategories() const;             // existing sub-folders (+ "User")
    std::vector<Preset> allPresets() const;               // factory, then user (prev/next order)

    void load(const Preset& p);
    bool save(const juce::String& category, const juce::String& name, juce::String& error);
    bool remove(const Preset& p, juce::String& error);
    void step(int direction);                             // previous (-1) / next (+1)

    std::map<juce::String, float> currentValues() const;
    juce::String currentName() const;                     // "" until a preset is loaded
    juce::String currentCategory() const;
    bool currentIsFactory() const;
    bool isModified();                                    // parameters moved since the preset was loaded
    int currentFactoryIndex() const;                      // -1 if not a factory preset

    static bool readFile(const juce::File& f, Preset& out);
    // copies 1.4.0's presets (old brand folder) into the new folder once, if the new one doesn't exist yet
    static bool migrateLegacyFolder(const juce::File& legacy, const juce::File& current);

private:
    juce::AudioProcessorValueTreeState& apvts;
    std::map<juce::String, float> loadedValues;           // cache of the current preset's values
    juce::String loadedKey;                               // which preset the cache belongs to

    void setCurrent(const Preset& p);
    const Preset* findCurrent(std::vector<Preset>& scratch) const;
};
