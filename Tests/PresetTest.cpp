// WaveSurferPresetTest — presets in-process (lesson 33: plugin-private state is tested in-process).
// Factory presets set every stored parameter and leave Bypass/Delta/Boost alone; the modified marker;
// user save/scan/load/overwrite/delete in a temp folder; session round trip; host programs.
#include "PluginProcessor.h"
#include <cstdio>
#include <cstdlib>

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { ++fails; std::printf("    FAIL: " __VA_ARGS__); std::printf("\n"); } } while (0)

static float val(WaveSurferProcessor& p, const char* id) {
    auto* r = dynamic_cast<juce::RangedAudioParameter*>(p.apvts.getParameter(id));
    return r->convertFrom0to1(r->getValue());
}
static void setVal(WaveSurferProcessor& p, const char* id, float v) {
    auto* r = dynamic_cast<juce::RangedAudioParameter*>(p.apvts.getParameter(id));
    r->setValueNotifyingHost(r->convertTo0to1(v));
}
static bool near(float a, float b, float tol = 1.0e-3f) { return std::abs(a - b) <= tol; }

int main() {
    juce::ScopedJuceInitialiser_GUI init;
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                         .getChildFile("ws_preset_test_" + juce::String((juce::int64) juce::Time::currentTimeMillis()));
   #if JUCE_WINDOWS
    _putenv_s("WAVESURFER_PRESET_DIR", dir.getFullPathName().toRawUTF8());
   #else
    setenv("WAVESURFER_PRESET_DIR", dir.getFullPathName().toRawUTF8(), 1);
   #endif

    const auto& factory = PresetManager::factoryPresets();
    std::printf("[P1] factory presets: %d in %d categories\n", (int) factory.size(), PresetManager::factoryCategories().size());
    CHECK(factory.size() >= 20, "too few factory presets");
    CHECK(PresetManager::factoryCategories().size() >= 6, "too few categories");
    {   // every factory value is legal for its parameter and every stored id exists
        WaveSurferProcessor p;
        for (const auto& f : factory)
            for (const auto& [id, v] : f.values) {
                auto* r = dynamic_cast<juce::RangedAudioParameter*>(p.apvts.getParameter(id));
                CHECK(r != nullptr, "unknown parameter %s in %s", id.toRawUTF8(), f.name.toRawUTF8());
                if (r) CHECK(v >= r->getNormalisableRange().start && v <= r->getNormalisableRange().end,
                             "%s out of range in %s", id.toRawUTF8(), f.name.toRawUTF8());
            }
    }

    std::puts("[P2] loading a factory preset sets the stored parameters, keeps Bypass/Delta/Boost");
    {
        WaveSurferProcessor p;
        setVal(p, "boost", 12.0f); setVal(p, "delta", 1.0f); setVal(p, "bypass", 1.0f); setVal(p, "recover", 1.7f);
        int idx = -1;
        for (size_t i = 0; i < factory.size(); ++i) if (factory[i].name == "Commercial Balance") idx = (int) i;
        CHECK(idx >= 0, "Commercial Balance preset missing");
        p.loadPreset(factory[(size_t) idx]);
        CHECK(near(val(p, "recover"), 0.4f) && near(val(p, "tame"), 0.4f), "recover/tame not set");
        CHECK(near(val(p, "reference"), 1.0f), "reference not Pink");
        CHECK(near(val(p, "boost"), 12.0f) && val(p, "delta") > 0.5f && val(p, "bypass") > 0.5f, "monitoring parameters changed");
        CHECK(p.getCurrentProgram() == idx, "host program doesn't follow (%d vs %d)", p.getCurrentProgram(), idx);
        CHECK(! p.presets.isModified(), "freshly loaded preset shows as modified");
        setVal(p, "boost", -10.0f);
        CHECK(! p.presets.isModified(), "Boost (not stored) marks the preset modified");
        setVal(p, "tame", 0.9f);
        CHECK(p.presets.isModified(), "moving Tame doesn't mark the preset modified");
    }

    std::puts("[P3] user presets: save, scan, load, overwrite, categories, delete");
    {
        WaveSurferProcessor p;
        setVal(p, "recover", 0.73f); setVal(p, "tame", 0.21f); setVal(p, "bias", -0.4f); setVal(p, "highLimit", 9000.0f);
        juce::String err;
        CHECK(p.presets.save("Vocals", "Lead Vox: Bright/Air", err), "save failed: %s", err.toRawUTF8());
        CHECK(! p.presets.save("Vocals", "   ", err), "empty name accepted");
        CHECK(p.presets.save("", "Loose One", err), "save into default category failed: %s", err.toRawUTF8());
        auto user = p.presets.scanUserPresets();
        CHECK(user.size() == 2, "scan found %d user presets", (int) user.size());
        const PresetManager::Preset* vox = nullptr;
        for (const auto& u : user) if (u.category == "Vocals") vox = &u;
        CHECK(vox != nullptr, "Vocals category not found");
        CHECK(p.presets.userCategories().contains("Vocals") && p.presets.userCategories().contains("User"), "categories wrong");
        if (vox) {
            CHECK(vox->file.existsAsFile(), "preset file missing");
            CHECK(! vox->name.containsAnyOf(":/"), "illegal file-name characters kept: %s", vox->name.toRawUTF8());
            p.loadPreset(factory[0]);                                   // Init
            CHECK(near(val(p, "recover"), 0.0f), "Init didn't reset recover");
            p.loadPreset(*vox);
            CHECK(near(val(p, "recover"), 0.73f) && near(val(p, "tame"), 0.21f) && near(val(p, "bias"), -0.4f)
                  && near(val(p, "highLimit"), 9000.0f, 0.5f), "user preset didn't restore values");
            CHECK(p.presets.currentCategory() == "Vocals" && ! p.presets.currentIsFactory(), "current preset not tracked");
            // overwrite
            setVal(p, "recover", 1.1f);
            CHECK(p.presets.isModified(), "user preset change not marked");
            CHECK(p.presets.save(p.presets.currentCategory(), p.presets.currentName(), err), "overwrite failed");
            CHECK(! p.presets.isModified(), "still modified after save");
            CHECK(p.presets.scanUserPresets().size() == 2, "overwrite created a duplicate");
            PresetManager::Preset again; PresetManager::readFile(vox->file, again);
            CHECK(near(again.values["recover"], 1.1f), "overwrite not written");
        }
        // prev/next walks factory then user and wraps
        const int total = (int) p.presets.allPresets().size();
        p.loadPreset(factory[0]);
        for (int i = 0; i < total; ++i) p.presets.step(+1);
        CHECK(p.presets.currentName() == factory[0].name, "next doesn't wrap around (%s)", p.presets.currentName().toRawUTF8());
        p.presets.step(-1);
        CHECK(! p.presets.currentIsFactory(), "previous from the first preset doesn't wrap to the last user preset");

        // session round trip keeps the preset name and the modified state
        auto cur = p.presets.scanUserPresets();
        p.loadPreset(cur[0]);
        setVal(p, "amount", 0.5f);
        juce::MemoryBlock mb; p.getStateInformation(mb);
        WaveSurferProcessor q; q.setStateInformation(mb.getData(), (int) mb.getSize());
        CHECK(q.presets.currentName() == cur[0].name && q.presets.currentCategory() == cur[0].category, "preset name lost in session");
        CHECK(q.presets.isModified(), "modified state lost in session");
        CHECK(near(val(q, "amount"), 0.5f), "session values lost");

        // delete
        for (const auto& u : p.presets.scanUserPresets()) { CHECK(p.presets.remove(u, err), "delete failed: %s", err.toRawUTF8()); }
        CHECK(p.presets.scanUserPresets().empty(), "files left after delete");
        CHECK(! p.presets.remove(factory[1], err), "factory preset deletable");
        CHECK(p.presets.currentName().isEmpty(), "deleted preset still shown as current");
    }

    std::puts("[P3b] presets saved under the old brand folder move to the new one");
    {
        const auto legacy = dir.getSiblingFile(dir.getFileName() + "_legacy"), current = dir.getSiblingFile(dir.getFileName() + "_new");
        legacy.getChildFile("Vocals").createDirectory();
        legacy.getChildFile("Vocals/Old Vox.wspreset").replaceWithText("<WaveSurferPreset version=\"1\" name=\"Old Vox\" category=\"Vocals\">"
                                                                       "<PARAM id=\"recover\" value=\"0.6\"/></WaveSurferPreset>");
        CHECK(PresetManager::migrateLegacyFolder(legacy, current), "migration didn't run");
        PresetManager::Preset p;
        CHECK(PresetManager::readFile(current.getChildFile("Vocals/Old Vox.wspreset"), p) && std::abs(p.values["recover"] - 0.6f) < 1e-4f,
              "migrated preset unreadable");
        CHECK(legacy.getChildFile("Vocals/Old Vox.wspreset").existsAsFile(), "old folder was touched");
        current.getChildFile("Vocals/New.wspreset").replaceWithText("x");
        CHECK(! PresetManager::migrateLegacyFolder(legacy, current), "migration ran twice");
        const auto empty = dir.getSiblingFile(dir.getFileName() + "_empty"), cur2 = dir.getSiblingFile(dir.getFileName() + "_new2");
        empty.createDirectory();
        CHECK(! PresetManager::migrateLegacyFolder(empty, cur2) && ! cur2.exists(), "empty old folder copied");
        for (const auto& f : { legacy, current, empty, cur2 }) f.deleteRecursively();
    }

    std::puts("[P4] host programs");
    {
        WaveSurferProcessor p;
        CHECK(p.getNumPrograms() == (int) factory.size(), "program count");
        CHECK(p.getProgramName(3) == factory[3].displayName(), "program name");
        CHECK(p.getProgramName(-1).isEmpty() && p.getProgramName(9999).isEmpty(), "out-of-range program name");
        p.setCurrentProgram(5);
        CHECK(p.getCurrentProgram() == 5 && p.presets.currentName() == factory[5].name, "setCurrentProgram didn't load");
        // a host re-selecting the current program after restoring a session must not overwrite it
        setVal(p, "recover", 1.9f);
        p.setCurrentProgram(5);
        CHECK(near(val(p, "recover"), 1.9f), "re-selecting the current program overwrote the session");
        p.setCurrentProgram(9999); p.setCurrentProgram(-3);
        CHECK(p.getCurrentProgram() == 5, "out-of-range program accepted");
        // session restore keeps the program index
        juce::MemoryBlock mb; p.getStateInformation(mb);
        WaveSurferProcessor q; q.setStateInformation(mb.getData(), (int) mb.getSize());
        CHECK(q.getCurrentProgram() == 5, "program index lost in session (%d)", q.getCurrentProgram());
        // old session without preset properties
        WaveSurferProcessor r; juce::MemoryBlock old;
        { auto st = r.apvts.copyState(); st.removeProperty("presetName", nullptr); if (auto x = st.createXml()) r.copyXmlToBinary(*x, old); }
        WaveSurferProcessor s2; s2.setStateInformation(old.getData(), (int) old.getSize());
        CHECK(s2.presets.currentName().isEmpty() && ! s2.presets.isModified() && s2.getCurrentProgram() == 0, "old session handling");
    }

    dir.deleteRecursively();
    std::printf("=== %d preset checks passed, %d failed ===\n", checks - fails, fails);
    return fails == 0 ? 0 : 1;
}
