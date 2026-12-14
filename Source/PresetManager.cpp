#include "PresetManager.h"

using namespace juce;

namespace {
enum Ref { Ear = 0, Pink = 1 };

struct Spec {
    const char* category; const char* name;
    float recover, tame, bias, brighten; int reference;
    float amount = 1.0f, low = 20.0f, high = 20000.0f; bool lookahead = false; float output = 0.0f;
};

// Starting points by ear [estimate]. Recover/Tame 0..2 (1 = 100 %), Bias/Brighten -1..1.
const Spec specs[] = {
    { "Init",        "Default",                  0.00f, 0.00f,  0.0f,  0.00f, Ear },
    // mix bus
    { "Mix Bus",     "Gentle Clarity",           0.30f, 0.30f,  0.0f,  0.00f, Ear },
    { "Mix Bus",     "Open Up the Mix",          0.55f, 0.30f,  0.3f,  0.00f, Ear },
    { "Mix Bus",     "Tame a Harsh Mix",         0.20f, 0.60f, -0.4f, -0.15f, Ear },
    { "Mix Bus",     "Balance to Commercial",    0.35f, 0.35f,  0.0f,  0.00f, Pink },
    // mastering
    { "Mastering",   "Master Polish",            0.25f, 0.25f,  0.0f,  0.00f, Ear,  1.0f, 25.0f },
    { "Mastering",   "Commercial Balance",       0.40f, 0.40f,  0.0f,  0.00f, Pink, 1.0f, 25.0f },
    { "Mastering",   "Commercial Balance Strong",0.80f, 0.80f,  0.0f,  0.00f, Pink, 1.0f, 25.0f },
    { "Mastering",   "Loud Master Taming",       0.15f, 0.45f, -0.3f,  0.00f, Ear,  1.0f, 25.0f, 20000.0f, true },
    { "Mastering",   "Bright & Open",            0.35f, 0.25f,  0.2f,  0.20f, Ear,  1.0f, 25.0f },
    // vocals
    { "Vocals",      "Vocal Presence",           0.60f, 0.40f,  0.2f,  0.00f, Ear,  1.0f, 120.0f, 16000.0f },
    { "Vocals",      "De-Harsh Vocal",           0.10f, 0.80f, -0.5f,  0.00f, Ear,  1.0f, 200.0f },
    { "Vocals",      "Vocal Air",                0.50f, 0.20f,  0.3f,  0.30f, Ear,  1.0f, 150.0f },
    { "Vocals",      "Backing Vocals Tuck",      0.15f, 0.60f, -0.3f, -0.10f, Ear,  1.0f, 150.0f },
    // drums
    { "Drums",       "Drum Bus Punch",           0.50f, 0.40f,  0.0f,  0.00f, Pink, 1.0f, 20.0f, 20000.0f, true },
    { "Drums",       "Smooth Overheads",         0.20f, 0.70f, -0.4f,  0.00f, Ear,  1.0f, 300.0f },
    { "Drums",       "Room Mic Unmask",          0.80f, 0.30f,  0.3f,  0.00f, Ear },
    { "Drums",       "Snare Ring Control",       0.10f, 0.90f, -0.6f,  0.00f, Ear,  1.0f, 150.0f, 12000.0f },
    // bass
    { "Bass",        "Bass Definition",          0.60f, 0.30f,  0.2f,  0.00f, Ear,  1.0f, 30.0f, 5000.0f },
    { "Bass",        "Tighten Low End",          0.20f, 0.60f, -0.3f,  0.00f, Pink, 1.0f, 20.0f, 1500.0f },
    // instruments
    { "Instruments", "Acoustic Guitar Sparkle",  0.40f, 0.30f,  0.1f,  0.20f, Ear,  1.0f, 80.0f },
    { "Instruments", "Electric Guitar Fizz Tame",0.15f, 0.70f, -0.4f, -0.10f, Ear,  1.0f, 100.0f },
    { "Instruments", "Piano Clarity",            0.40f, 0.40f,  0.0f,  0.00f, Ear,  1.0f, 40.0f },
    { "Instruments", "Synth Pad Smooth",         0.20f, 0.60f, -0.3f,  0.00f, Ear },
    { "Instruments", "Orchestral Depth",         1.00f, 1.00f,  0.0f,  0.00f, Ear },
    // creative
    { "Creative",    "Hi-Fi Lift",               1.20f, 0.60f,  0.4f,  0.40f, Ear },
    { "Creative",    "Dark & Warm",              0.40f, 0.40f,  0.0f, -0.50f, Ear },
    { "Creative",    "Extreme Unmask",           2.00f, 2.00f,  0.0f,  0.00f, Ear,  0.6f },
    { "Creative",    "Lo-Fi Smooth",             0.00f, 1.20f, -0.8f, -0.40f, Ear },
};

std::vector<PresetManager::Preset> buildFactory() {
    std::vector<PresetManager::Preset> v;
    for (const auto& s : specs) {
        PresetManager::Preset p;
        p.category = s.category; p.name = s.name; p.factory = true;
        p.values = { { "recover", s.recover }, { "tame", s.tame }, { "bias", s.bias }, { "brighten", s.brighten },
                     { "reference", (float) s.reference }, { "amount", s.amount }, { "lowLimit", s.low },
                     { "highLimit", s.high }, { "lookahead", s.lookahead ? 1.0f : 0.0f }, { "output", s.output },
                     { "gainMatch", 1.0f }, { "clip", 0.0f } };
        v.push_back(std::move(p));
    }
    return v;
}

String keyOf(const String& cat, const String& name, bool factory) { return (factory ? "F|" : "U|") + cat + "|" + name; }
}

PresetManager::PresetManager(AudioProcessorValueTreeState& s) : apvts(s) {}

const StringArray& PresetManager::presetParameterIDs() {
    static const StringArray ids { "recover", "tame", "bias", "brighten", "output", "reference", "lookahead",
                                   "amount", "lowLimit", "highLimit", "gainMatch", "clip" };
    return ids;
}

const std::vector<PresetManager::Preset>& PresetManager::factoryPresets() {
    static const std::vector<Preset> f = buildFactory();
    return f;
}

StringArray PresetManager::factoryCategories() {
    StringArray c;
    for (const auto& p : factoryPresets()) c.addIfNotAlreadyThere(p.category);
    return c;
}

static File brandFolder(const char* brand) {
   #if JUCE_MAC
    return File::getSpecialLocation(File::userApplicationDataDirectory)              // ~/Library
               .getChildFile("Audio/Presets").getChildFile(brand).getChildFile("WaveSurfer");
   #else
    return File::getSpecialLocation(File::userApplicationDataDirectory)              // %APPDATA% / ~/.config
               .getChildFile(brand).getChildFile("WaveSurfer/Presets");
   #endif
}

bool PresetManager::migrateLegacyFolder(const File& legacy, const File& current) {
    // 1.4.0 saved presets under the old brand name. Copy them over once (the old folder is left alone).
    if (current.isDirectory() || ! legacy.isDirectory()) return false;
    if (legacy.findChildFiles(File::findFiles, true, String("*") + fileExtension).isEmpty()) return false;
    return legacy.copyDirectoryTo(current);
}

File PresetManager::userFolder() const {
    const auto env = SystemStats::getEnvironmentVariable("WAVESURFER_PRESET_DIR", {});
    File dir;
    if (env.isNotEmpty()) dir = File(env);
    else {
        dir = brandFolder("Hamilton Research Labs");
        migrateLegacyFolder(brandFolder("Quantum Research Audio"), dir);
    }
    if (! dir.isDirectory()) dir.createDirectory();
    return dir;
}

bool PresetManager::readFile(const File& f, Preset& out) {
    auto xml = XmlDocument::parse(f);
    if (xml == nullptr || ! xml->hasTagName("WaveSurferPreset")) return false;
    out = {};
    out.factory = false; out.file = f;
    out.name = xml->getStringAttribute("name", f.getFileNameWithoutExtension());
    out.category = xml->getStringAttribute("category", userCategory);
    for (auto* e : xml->getChildWithTagNameIterator("PARAM"))
        if (presetParameterIDs().contains(e->getStringAttribute("id")))
            out.values[e->getStringAttribute("id")] = (float) e->getDoubleAttribute("value");
    return true;
}

std::vector<PresetManager::Preset> PresetManager::scanUserPresets() const {
    std::vector<Preset> v;
    const auto root = userFolder();
    for (const auto& entry : RangedDirectoryIterator(root, true, String("*") + fileExtension, File::findFiles)) {
        const auto f = entry.getFile();
        Preset p;
        if (! readFile(f, p)) continue;
        // the folder decides the category (users may move files between folders)
        const auto parent = f.getParentDirectory();
        p.category = parent == root ? String(userCategory) : parent.getRelativePathFrom(root).replaceCharacter('\\', '/');
        p.name = f.getFileNameWithoutExtension();
        v.push_back(std::move(p));
    }
    std::sort(v.begin(), v.end(), [](const Preset& a, const Preset& b) {
        const int c = a.category.compareNatural(b.category);
        return c != 0 ? c < 0 : a.name.compareNatural(b.name) < 0;
    });
    return v;
}

StringArray PresetManager::userCategories() const {
    StringArray c { userCategory };
    for (const auto& p : scanUserPresets()) c.addIfNotAlreadyThere(p.category);
    for (const auto& d : userFolder().findChildFiles(File::findDirectories, false)) c.addIfNotAlreadyThere(d.getFileName());
    return c;
}

std::vector<PresetManager::Preset> PresetManager::allPresets() const {
    auto v = factoryPresets();
    for (auto& p : scanUserPresets()) v.push_back(std::move(p));
    return v;
}

std::map<String, float> PresetManager::currentValues() const {
    std::map<String, float> m;
    for (const auto& id : presetParameterIDs())
        if (auto* p = dynamic_cast<RangedAudioParameter*>(apvts.getParameter(id)))
            m[id] = p->convertFrom0to1(p->getValue());
    return m;
}

void PresetManager::load(const Preset& p) {
    for (const auto& id : presetParameterIDs()) {
        auto* param = dynamic_cast<RangedAudioParameter*>(apvts.getParameter(id));
        if (param == nullptr) continue;
        const auto it = p.values.find(id);
        const float norm = it != p.values.end() ? param->convertTo0to1(param->getNormalisableRange().snapToLegalValue(it->second))
                                                : param->getDefaultValue();   // missing in an old file: default
        param->beginChangeGesture();
        param->setValueNotifyingHost(norm);
        param->endChangeGesture();
    }
    setCurrent(p);
}

void PresetManager::setCurrent(const Preset& p) {
    apvts.state.setProperty("presetName", p.name, nullptr);
    apvts.state.setProperty("presetCategory", p.category, nullptr);
    apvts.state.setProperty("presetFactory", p.factory, nullptr);
    loadedValues = currentValues();   // what the controls actually landed on (snapped, quantised)
    loadedKey = keyOf(p.category, p.name, p.factory);
}

bool PresetManager::save(const String& category, const String& name, String& error) {
    const auto cleanName = File::createLegalFileName(name.trim());
    auto cleanCat = File::createLegalFileName(category.trim());
    if (cleanName.isEmpty()) { error = "Please enter a preset name."; return false; }
    if (cleanCat.isEmpty()) cleanCat = userCategory;
    auto dir = userFolder();
    if (cleanCat != userCategory) dir = dir.getChildFile(cleanCat);
    if (! dir.isDirectory() && ! dir.createDirectory()) { error = "Couldn't create the folder " + dir.getFullPathName(); return false; }

    XmlElement xml("WaveSurferPreset");
    xml.setAttribute("version", 1);
    xml.setAttribute("name", cleanName);
    xml.setAttribute("category", cleanCat);
    for (const auto& [id, v] : currentValues()) {
        auto* e = xml.createNewChildElement("PARAM");
        e->setAttribute("id", id);
        e->setAttribute("value", (double) v);
    }
    const auto file = dir.getChildFile(cleanName + fileExtension);
    if (! xml.writeTo(file)) { error = "Couldn't write " + file.getFullPathName(); return false; }

    Preset p; p.category = cleanCat; p.name = cleanName; p.file = file; p.values = currentValues();
    setCurrent(p);
    return true;
}

bool PresetManager::remove(const Preset& p, String& error) {
    if (p.factory) { error = "Factory presets can't be deleted."; return false; }
    if (! p.file.existsAsFile() || ! p.file.deleteFile()) { error = "Couldn't delete " + p.file.getFullPathName(); return false; }
    if (keyOf(p.category, p.name, false) == keyOf(currentCategory(), currentName(), currentIsFactory())) {
        apvts.state.removeProperty("presetName", nullptr);
        apvts.state.removeProperty("presetCategory", nullptr);
        apvts.state.removeProperty("presetFactory", nullptr);
        loadedKey.clear();
    }
    return true;
}

String PresetManager::currentName() const { return apvts.state.getProperty("presetName").toString(); }
String PresetManager::currentCategory() const { return apvts.state.getProperty("presetCategory").toString(); }
bool PresetManager::currentIsFactory() const { return (bool) apvts.state.getProperty("presetFactory", true); }

int PresetManager::currentFactoryIndex() const {
    if (! currentIsFactory()) return -1;
    const auto& f = factoryPresets();
    for (size_t i = 0; i < f.size(); ++i)
        if (f[i].name == currentName() && f[i].category == currentCategory()) return (int) i;
    return -1;
}

const PresetManager::Preset* PresetManager::findCurrent(std::vector<Preset>& scratch) const {
    const auto n = currentName(), c = currentCategory();
    if (n.isEmpty()) return nullptr;
    if (currentIsFactory()) {
        for (const auto& p : factoryPresets()) if (p.name == n && p.category == c) return &p;
        return nullptr;
    }
    scratch = scanUserPresets();
    for (const auto& p : scratch) if (p.name == n && p.category == c) return &p;
    return nullptr;
}

bool PresetManager::isModified() {
    const auto n = currentName();
    if (n.isEmpty()) return false;
    const auto key = keyOf(currentCategory(), n, currentIsFactory());
    if (key != loadedKey) {   // session reopened: rebuild the reference values from the preset itself
        std::vector<Preset> scratch;
        const auto* p = findCurrent(scratch);
        loadedKey = key;
        loadedValues.clear();
        if (p == nullptr) return false;   // preset file gone: show the name, no marker
        for (const auto& id : presetParameterIDs())
            if (auto* param = dynamic_cast<RangedAudioParameter*>(apvts.getParameter(id))) {
                const auto it = p->values.find(id);
                const auto& r = param->getNormalisableRange();
                loadedValues[id] = it != p->values.end() ? r.snapToLegalValue(it->second) : r.convertFrom0to1(param->getDefaultValue());
            }
    }
    if (loadedValues.empty()) return false;
    for (const auto& [id, v] : currentValues()) {
        const auto it = loadedValues.find(id);
        if (it == loadedValues.end()) continue;
        auto* param = dynamic_cast<RangedAudioParameter*>(apvts.getParameter(id));
        const auto& r = param->getNormalisableRange();
        const float span = r.end - r.start;
        if (std::abs(v - it->second) > 1.0e-3f * span) return true;
    }
    return false;
}

void PresetManager::step(int direction) {
    const auto all = allPresets();
    if (all.empty()) return;
    int idx = -1;
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].name == currentName() && all[i].category == currentCategory() && all[i].factory == currentIsFactory()) idx = (int) i;
    const int n = (int) all.size();
    const int next = idx < 0 ? (direction > 0 ? 0 : n - 1) : ((idx + direction) % n + n) % n;
    load(all[(size_t) next]);
}
