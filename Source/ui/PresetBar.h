#pragma once
#include "WaveSurferUI.h"

// ==============================================================================
// WAVESURFER — preset strip: < [category / name *  v] >  SAVE  SAVE AS
// Click the name for the menu (factory categories, user categories, delete, folder).
// Dialogs are added to `dialogParent` (the editor, which isn't scaled) as modal children.
// ==============================================================================
namespace wsui {

class PresetBar : public Component, private Timer {
public:
    PresetBar(Theme& t, WaveSurferProcessor& p, Component& dialogHost)
        : theme(t), proc(p), dialogParent(dialogHost)
    {
        prevBtn.onClick = [this] { proc.presets.step(-1); proc.presetChanged(); refresh(); };
        nextBtn.onClick = [this] { proc.presets.step(+1); proc.presetChanged(); refresh(); };
        prevBtn.setTooltip("Previous preset");
        nextBtn.setTooltip("Next preset");
        saveBtn.setTooltip("Save: overwrite the current user preset (factory presets ask for a new name).");
        saveAsBtn.setTooltip("Save the current settings as a new preset, in a category you choose.");
        saveBtn.onClick = [this] { save(); };
        saveAsBtn.onClick = [this] { showSaveDialog(); };
        name.onClick = [this] { showMenu(); };
        name.setTooltip("Presets: click to browse by category. Bypass, Delta and Boost aren't stored in presets.");
        for (auto* c : std::initializer_list<Component*> { &prevBtn, &name, &nextBtn, &saveBtn, &saveAsBtn }) addAndMakeVisible(c);
        refresh();
        startTimerHz(4);
    }
    ~PresetBar() override { stopTimer(); }

    void resized() override {
        auto r = getLocalBounds();
        saveAsBtn.setBounds(r.removeFromRight(86));
        r.removeFromRight(6);
        saveBtn.setBounds(r.removeFromRight(62));
        r.removeFromRight(10);
        prevBtn.setBounds(r.removeFromLeft(r.getHeight()));
        r.removeFromLeft(4);
        nextBtn.setBounds(r.removeFromRight(r.getHeight()));
        r.removeFromRight(4);
        name.setBounds(r);
    }

    void refresh() {
        auto& pm = proc.presets;
        const auto n = pm.currentName();
        name.set(n.isEmpty() ? String() : pm.currentCategory(), n.isEmpty() ? String("No preset") : n, pm.isModified());
    }

    // for the snapshot/stress tools
    void openMenuForTest() { showMenu(); }

private:
    // ------------------------------------------------------------------ parts ----
    struct Chevron : Button {
        explicit Chevron(bool left) : Button(left ? "prev" : "next"), isLeft(left) {}
        void paintButton(Graphics& g, bool over, bool down) override {
            getLookAndFeel().drawButtonBackground(g, *this, {}, over, down);
            const auto c = getLocalBounds().toFloat().getCentre();
            const float s = 4.0f, dir = isLeft ? 1.0f : -1.0f;
            Path p; p.startNewSubPath(c.x + dir * s * 0.6f, c.y - s); p.lineTo(c.x - dir * s * 0.6f, c.y); p.lineTo(c.x + dir * s * 0.6f, c.y + s);
            g.setColour(Pal::text.withAlpha(over ? 1.0f : 0.75f));
            g.strokePath(p, PathStrokeType(1.6f, PathStrokeType::curved, PathStrokeType::rounded));
        }
        bool isLeft;
    };

    struct NameBox : Component, SettableTooltipClient {
        explicit NameBox(Theme& t) : theme(t) { setMouseCursor(MouseCursor::PointingHandCursor); }
        std::function<void()> onClick;
        void set(const String& c, const String& n, bool mod) {
            if (c == cat && n == nm && mod == modified) return;
            cat = c; nm = n; modified = mod; repaint();
        }
        void mouseEnter(const MouseEvent&) override { repaint(); }
        void mouseExit(const MouseEvent&) override { repaint(); }
        void mouseDown(const MouseEvent&) override { if (onClick) onClick(); }
        void paint(Graphics& g) override {
            const auto r = getLocalBounds().toFloat().reduced(0.5f);
            const float rad = r.getHeight() * 0.5f;
            g.setColour(Pal::panel.brighter(isMouseOver() ? 0.10f : 0.0f));
            g.fillRoundedRectangle(r, rad);
            g.setColour(isMouseOver() ? Pal::faint.brighter(0.3f) : Pal::border.brighter(0.15f));
            g.drawRoundedRectangle(r, rad, 1.0f);

            auto a = getLocalBounds().reduced(14, 0);
            // chevron (menu)
            auto chev = a.removeFromRight(12).toFloat();
            const auto cc = chev.getCentre();
            Path p; p.startNewSubPath(cc.x - 4.0f, cc.y - 2.0f); p.lineTo(cc.x, cc.y + 2.0f); p.lineTo(cc.x + 4.0f, cc.y - 2.0f);
            g.setColour(Pal::dim);
            g.strokePath(p, PathStrokeType(1.4f, PathStrokeType::curved, PathStrokeType::rounded));
            a.removeFromRight(8);
            if (cat.isNotEmpty()) {
                const auto f = theme.caps(9.0f);
                const int w = jmin(a.getWidth() / 2, (int) std::ceil(GlyphArrangement::getStringWidth(f, cat.toUpperCase())) + 4);
                g.setFont(f); g.setColour(Pal::teal.withAlpha(0.85f));
                g.drawText(cat.toUpperCase(), a.removeFromLeft(w), Justification::centredLeft, true);
                a.removeFromLeft(10);
            }
            const auto nf = theme.font(theme.semibold, 13.0f, 0.02f);
            g.setFont(nf);
            g.setColour(cat.isEmpty() ? Pal::dim : Pal::text);
            const String shown = nm + (modified ? " *" : "");
            g.drawText(shown, a, Justification::centredLeft, true);
        }
        Theme& theme; String cat, nm; bool modified = false;
    };

    // ------------------------------------------------------------------ actions ----
    void timerCallback() override { refresh(); }

    void save() {
        auto& pm = proc.presets;
        if (pm.currentName().isNotEmpty() && ! pm.currentIsFactory()) {
            String err;
            if (! pm.save(pm.currentCategory(), pm.currentName(), err)) showMessage("Couldn't save the preset", err);
            proc.presetChanged(); refresh();
        } else showSaveDialog();
    }

    void showMenu() {
        auto& pm = proc.presets;
        menuPresets = pm.allPresets();
        const auto curName = pm.currentName(), curCat = pm.currentCategory();
        const bool curFactory = pm.currentIsFactory();
        PopupMenu m;
        m.addSectionHeader("FACTORY");
        std::map<String, PopupMenu> subs; StringArray order;
        auto addTo = [&](const PresetManager::Preset& p, int id) {
            if (! subs.count(p.category)) order.add(p.category);
            subs[p.category].addItem(id, p.name, true, p.name == curName && p.category == curCat && p.factory == curFactory);
        };
        size_t i = 0;
        for (; i < menuPresets.size() && menuPresets[i].factory; ++i) addTo(menuPresets[i], (int) i + 1);
        for (const auto& c : order) m.addSubMenu(c, subs[c], true, nullptr, c == curCat && curFactory);
        m.addSeparator();
        m.addSectionHeader("USER");
        subs.clear(); order.clear();
        for (; i < menuPresets.size(); ++i) addTo(menuPresets[i], (int) i + 1);
        if (order.isEmpty()) m.addItem(-1, "No user presets yet - use Save As", false, false);
        for (const auto& c : order) m.addSubMenu(c, subs[c], true, nullptr, c == curCat && ! curFactory);
        m.addSeparator();
        m.addItem(kSaveAs, "Save As...");
        const bool canDelete = curName.isNotEmpty() && ! curFactory;
        m.addItem(kDelete, canDelete ? "Delete \"" + curName + "\"" : String("Delete (user presets only)"), canDelete);
        m.addItem(kReveal, "Open Preset Folder");

        Component::SafePointer<PresetBar> safe(this);
        m.showMenuAsync(PopupMenu::Options().withTargetComponent(&name).withMinimumWidth(name.getWidth()),
                        [safe](int r) { if (safe != nullptr) safe->menuResult(r); });
    }

    void menuResult(int r) {
        if (r > 0 && r <= (int) menuPresets.size()) { proc.loadPreset(menuPresets[(size_t) r - 1]); refresh(); return; }
        if (r == kSaveAs) showSaveDialog();
        else if (r == kDelete) confirmDelete();
        else if (r == kReveal) proc.presets.userFolder().startAsProcess();
    }

    void showSaveDialog() {
        auto& pm = proc.presets;
        dialog = std::make_unique<AlertWindow>("Save Preset", "Name the preset and pick a category (or type a new one).",
                                               MessageBoxIconType::NoIcon);
        const auto suggest = pm.currentName().isNotEmpty() && ! pm.currentIsFactory() ? pm.currentName()
                           : pm.currentName().isNotEmpty() ? pm.currentName() + " (mine)" : String("My Preset");
        dialog->addTextEditor("name", suggest, "Name");
        dialog->addComboBox("category", pm.userCategories(), "Category");
        if (auto* cb = dialog->getComboBoxComponent("category")) {
            cb->setEditableText(true);
            const auto cats = pm.userCategories();
            const auto want = ! pm.currentIsFactory() && pm.currentCategory().isNotEmpty() ? pm.currentCategory()
                            : pm.currentCategory().isNotEmpty() && pm.currentCategory() != "Init" ? pm.currentCategory()
                            : String(PresetManager::userCategory);
            if (cats.contains(want)) cb->setSelectedItemIndex(cats.indexOf(want), dontSendNotification);
            else cb->setText(want, dontSendNotification);
        }
        dialog->addButton("Save", 1, KeyPress(KeyPress::returnKey));
        dialog->addButton("Cancel", 0, KeyPress(KeyPress::escapeKey));
        Component::SafePointer<PresetBar> safe(this);
        openDialog([safe](int result) {
            if (safe == nullptr || safe->dialog == nullptr) return;
            if (result == 1) {
                const auto nm = safe->dialog->getTextEditorContents("name");
                auto* cb = safe->dialog->getComboBoxComponent("category");
                const auto cat = cb != nullptr ? cb->getText() : String(PresetManager::userCategory);
                String err;
                if (! safe->proc.presets.save(cat, nm, err)) { safe->closeDialog(); safe->showMessage("Couldn't save the preset", err); return; }
                safe->proc.presetChanged();
            }
            safe->closeDialog(); safe->refresh();
        });
    }

    void confirmDelete() {
        auto& pm = proc.presets;
        if (pm.currentName().isEmpty() || pm.currentIsFactory()) return;
        dialog = std::make_unique<AlertWindow>("Delete Preset", "Delete \"" + pm.currentName() + "\" from " + pm.currentCategory()
                                               + "? This removes the file.", MessageBoxIconType::NoIcon);
        dialog->addButton("Delete", 1);
        dialog->addButton("Cancel", 0, KeyPress(KeyPress::escapeKey));
        Component::SafePointer<PresetBar> safe(this);
        openDialog([safe](int result) {
            if (safe == nullptr) return;
            if (result == 1) {
                std::vector<PresetManager::Preset> all = safe->proc.presets.scanUserPresets();
                for (const auto& p : all)
                    if (p.name == safe->proc.presets.currentName() && p.category == safe->proc.presets.currentCategory()) {
                        String err;
                        if (! safe->proc.presets.remove(p, err)) { safe->closeDialog(); safe->showMessage("Couldn't delete the preset", err); return; }
                        break;
                    }
            }
            safe->closeDialog(); safe->refresh();
        });
    }

    void showMessage(const String& title, const String& text) {
        dialog = std::make_unique<AlertWindow>(title, text, MessageBoxIconType::WarningIcon);
        dialog->addButton("OK", 0, KeyPress(KeyPress::returnKey));
        Component::SafePointer<PresetBar> safe(this);
        openDialog([safe](int) { if (safe != nullptr) safe->closeDialog(); });
    }

    void openDialog(std::function<void(int)> done) {
        dialogParent.addAndMakeVisible(*dialog);
        dialog->setCentrePosition(dialogParent.getLocalBounds().getCentre());
        dialog->enterModalState(true, ModalCallbackFunction::create(std::move(done)), false);
        if (auto* te = dialog->getTextEditor("name")) { te->grabKeyboardFocus(); te->selectAll(); }
    }

    void closeDialog() {
        if (dialog == nullptr) return;
        dialog->exitModalState(0);
        dialog->setVisible(false);
        dialogParent.removeChildComponent(dialog.get());
        // destroy later: we may be inside the dialog's own callback
        MessageManager::callAsync([d = std::shared_ptr<AlertWindow>(dialog.release())] {});
    }

    enum { kSaveAs = 100000, kDelete, kReveal };

    Theme& theme;
    WaveSurferProcessor& proc;
    Component& dialogParent;
    Chevron prevBtn { true }, nextBtn { false };
    NameBox name { theme };
    TextButton saveBtn { "Save" }, saveAsBtn { "Save As" };
    std::vector<PresetManager::Preset> menuPresets;
    std::unique_ptr<AlertWindow> dialog;
};

} // namespace wsui
