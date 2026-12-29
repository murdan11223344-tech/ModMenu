#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/modify/CCTransitionScene.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/file.hpp>
#include <sstream>
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <thread>

using namespace geode::prelude;

// Pengaturan disimpan di memori supaya tidak dibaca ulang tiap frame
static struct Config {
    bool noTransition, noGlow, noTrail, noPulse, noDeath, noFlash, customDelay, limitFps, noParticle, noOrbPulse;
} cfg;

static bool saved(char const* key) {
    return Mod::get()->getSavedValue<bool>(key, false);
}

static void loadConfig() {
    cfg = {
        saved("no-transition"), saved("no-glow"), saved("no-trail"),
        saved("no-pulse"), saved("no-death"), saved("no-flash"), saved("custom-delay"),
        saved("limit-fps"), saved("no-particle"), saved("no-orb-pulse")
    };
}

$on_mod(Loaded) {
    loadConfig();
}

static Mod* cbfMod() {
    return Loader::get()->getLoadedMod("syzzi.click_between_frames");
}

// ===================== REPLAY BOT =====================
struct MacroInput {
    unsigned int frame;
    bool down;
    int button;
    bool player1;
};

enum class BotMode { Off, Record, Replay };

static struct Bot {
    BotMode mode = BotMode::Off;
    std::vector<MacroInput> inputs;
    size_t next = 0;          // input berikutnya yang diputar
    bool injecting = false;   // input ini berasal dari bot
    bool resetting = false;
    std::string name = "macro1";
} bot;

// fungsi file Geode menerima alamat dalam bentuk teks (std::string)
static std::string macroFolder() {
    return (Mod::get()->getSaveDir() / "macros").string();
}

static std::string macroPath() {
    return macroFolder() + "/" + bot.name + ".txt";
}

static void notify(std::string const& message) {
    Notification::create(message)->show();
}

static void saveMacro() {
    if (bot.name.empty()) return notify("Isi nama macro dulu");
    if (bot.inputs.empty()) return notify("Belum ada rekaman");

    std::ostringstream out;
    for (auto const& input : bot.inputs) {
        out << input.frame << ' ' << input.down << ' ' << input.button << ' ' << input.player1 << '\n';
    }
    auto folder = utils::file::createDirectoryAll(macroFolder());
    if (!folder || !utils::file::writeString(macroPath(), out.str())) {
        return notify("Gagal menyimpan macro");
    }
    notify("Tersimpan: " + bot.name);
}

static void loadMacro() {
    auto text = utils::file::readString(macroPath());
    if (!text) return notify("Macro tidak ditemukan: " + bot.name);

    std::istringstream in(text.unwrap());
    std::vector<MacroInput> loaded;
    MacroInput input;
    while (in >> input.frame >> input.down >> input.button >> input.player1) {
        loaded.push_back(input);
    }
    bot.inputs = std::move(loaded);
    bot.next = 0;
    notify("Dimuat: " + bot.name);
}

static std::vector<std::string> savedMacros() {
    std::vector<std::string> names;
    std::error_code error;
    std::filesystem::directory_iterator file(macroFolder(), error), end;
    while (!error && file != end) {
        if (file->path().extension() == ".txt") {
            names.push_back(file->path().stem().string());
        }
        file.increment(error);
    }
    std::sort(names.begin(), names.end());
    return names;
}

// ===================== DAFTAR MACRO =====================
class MacroList : public geode::Popup {
protected:
    static constexpr int PER_PAGE = 5;
    std::function<void()> m_onPick;
    std::vector<CCNode*> m_pages;
    int m_current = 0;

    void showPage(int page) {
        int count = static_cast<int>(m_pages.size());
        m_current = (page + count) % count;
        for (int i = 0; i < count; i++) m_pages[i]->setVisible(i == m_current);
    }

    void addButton(CCMenu* menu, char const* title, float x, float y, std::function<void()> action) {
        auto sprite = ButtonSprite::create(title);
        sprite->setScale(0.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        button->setPosition({x, y});
        menu->addChild(button);
    }

    bool init(std::function<void()> onPick) {
        if (!Popup::init(260.f, 250.f)) return false;
        this->setTitle("Pilih Macro");
        m_onPick = std::move(onPick);

        auto names = savedMacros();
        if (names.empty()) {
            auto text = CCLabelBMFont::create("Belum ada macro tersimpan", "bigFont.fnt");
            text->limitLabelWidth(220.f, 0.5f, 0.1f);
            text->setPosition({130.f, 125.f});
            m_mainLayer->addChild(text);
            return true;
        }

        CCMenu* menu = nullptr;
        for (size_t i = 0; i < names.size(); i++) {
            if (i % PER_PAGE == 0) {
                menu = CCMenu::create();
                menu->setPosition({0.f, 0.f});
                m_mainLayer->addChild(menu);
                m_pages.push_back(menu);
            }
            auto name = names[i];
            this->addButton(menu, name.c_str(), 130.f, 195.f - 31.f * (i % PER_PAGE), [this, name] {
                bot.name = name;
                loadMacro();
                m_onPick();
                this->onClose(nullptr);
            });
        }

        if (m_pages.size() > 1) {
            auto arrows = CCMenu::create();
            arrows->setPosition({0.f, 0.f});
            m_mainLayer->addChild(arrows);
            this->addButton(arrows, "<", 40.f, 28.f, [this] { this->showPage(m_current - 1); });
            this->addButton(arrows, ">", 220.f, 28.f, [this] { this->showPage(m_current + 1); });
        }
        this->showPage(0);
        return true;
    }

public:
    static MacroList* create(std::function<void()> onPick) {
        auto ret = new MacroList;
        if (ret->init(std::move(onPick))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ===================== MENU =====================
class ModMenu : public geode::Popup {
protected:
    CCMenu* m_list = nullptr;   // menu halaman yang sedang dibuat
    CCNode* m_page = nullptr;
    CCNode* m_playerPage = nullptr;
    CCNode* m_botPage = nullptr;
    CCLabelBMFont* m_playerTab = nullptr;
    CCLabelBMFont* m_botTab = nullptr;
    CCMenuItemToggler* m_cbfToggle = nullptr;
    CCMenuItemToggler* m_recordToggle = nullptr;
    CCMenuItemToggler* m_replayToggle = nullptr;
    geode::TextInput* m_nameInput = nullptr;

    CCMenuItemToggler* addRow(char const* label, bool checked, float x, float y, std::function<void(bool)> change) {
        auto toggle = CCMenuItemExt::createTogglerWithStandardSprites(
            0.6f, [change](CCMenuItemToggler* sender) {
                change(!sender->isToggled()); // nilai dibalik saat callback
            }
        );
        toggle->toggle(checked);
        toggle->setPosition({x, y});
        m_list->addChild(toggle);

        auto text = CCLabelBMFont::create(label, "bigFont.fnt");
        text->setAnchorPoint({0.f, 0.5f});
        text->limitLabelWidth(128.f, 0.4f, 0.1f);
        text->setPosition({x + 16.f, y});
        m_page->addChild(text);
        return toggle;
    }

    void addSaved(char const* label, char const* key, float x, float y) {
        this->addRow(label, saved(key), x, y, [key](bool value) {
            Mod::get()->setSavedValue<bool>(key, value);
            loadConfig();
        });
    }

    void addLine(float x, float y, float width, float height) {
        auto line = CCLayerColor::create({0, 0, 0, 255}, width, height);
        line->setPosition({x, y});
        m_mainLayer->addChild(line);
    }

    // kotak besar, 3 kotak kategori di kiri, fitur di kanan
    void addFrame() {
        this->addLine(12.f, 12.f, 436.f, 2.f);   // bawah
        this->addLine(12.f, 250.f, 436.f, 2.f);  // atas
        this->addLine(12.f, 12.f, 2.f, 240.f);   // kiri
        this->addLine(446.f, 12.f, 2.f, 240.f);  // kanan
        this->addLine(117.f, 12.f, 2.f, 240.f);  // pemisah
        this->addLine(12.f, 171.f, 107.f, 2.f);
        this->addLine(12.f, 91.f, 107.f, 2.f);

    }

    CCLabelBMFont* addTab(CCMenu* menu, char const* title, float y, int page) {
        auto label = CCLabelBMFont::create(title, "goldFont.fnt");
        label->limitLabelWidth(92.f, 0.7f, 0.1f);
        auto button = CCMenuItemExt::createSpriteExtra(label, [this, page](auto) {
            this->showPage(page);
        });
        button->setPosition({65.f, y});
        menu->addChild(button);
        return label;
    }

    void showPage(int page) {
        m_playerPage->setVisible(page == 0);
        m_botPage->setVisible(page == 1);
        m_nameInput->setEnabled(page == 1);
        m_playerTab->setOpacity(page == 0 ? 255 : 110);
        m_botTab->setOpacity(page == 1 ? 255 : 110);
    }

    void startPage(CCNode*& page) {
        page = CCNode::create();
        m_mainLayer->addChild(page);
        m_page = page;
        m_list = CCMenu::create();
        m_list->setPosition({0.f, 0.f});
        page->addChild(m_list);
    }

    void setMode(BotMode mode) {
        bot.mode = mode;
        bot.next = 0;
        if (mode == BotMode::Off) return;

        // CBF tidak cocok dengan bot, jadi dimatikan
        if (auto mod = cbfMod()) {
            mod->setSettingValue<bool>("soft-toggle", true);
            m_cbfToggle->toggle(false);
        }
        notify("Tekan Restart untuk mulai dari awal");
    }

    void addSmallButton(char const* title, float x, float y, std::function<void()> action) {
        auto sprite = ButtonSprite::create(title);
        sprite->setScale(0.7f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        button->setPosition({x, y});
        m_list->addChild(button);
    }

    void buildBotPage() {
        this->startPage(m_botPage);

        m_recordToggle = this->addRow("Record", bot.mode == BotMode::Record, 150.f, 222.f, [this](bool value) {
            if (value) {
                bot.inputs.clear();
                m_replayToggle->toggle(false);
            }
            this->setMode(value ? BotMode::Record : BotMode::Off);
        });
        m_replayToggle = this->addRow("Replay", bot.mode == BotMode::Replay, 300.f, 222.f, [this](bool value) {
            if (value) m_recordToggle->toggle(false);
            this->setMode(value ? BotMode::Replay : BotMode::Off);
        });

        m_nameInput = geode::TextInput::create(220.f, "Nama macro");
        m_nameInput->setCommonFilter(geode::CommonFilter::Alphanumeric);
        m_nameInput->setString(bot.name);
        m_nameInput->setCallback([](std::string const& value) { bot.name = value; });
        m_nameInput->setPosition({282.f, 165.f});
        m_botPage->addChild(m_nameInput);

        this->addSmallButton("Save Macro", 222.f, 105.f, [] { saveMacro(); });
        this->addSmallButton("Load Macro", 342.f, 105.f, [this] {
            MacroList::create([this] { m_nameInput->setString(bot.name); })->show();
        });
    }

    bool init() {
        if (!Popup::init(460.f, 290.f)) return false;
        this->setTitle("Mod Menu");
        this->addFrame();

        auto tabs = CCMenu::create();
        tabs->setPosition({0.f, 0.f});
        m_mainLayer->addChild(tabs);
        m_playerTab = this->addTab(tabs, "Player", 212.f, 0);
        m_botTab = this->addTab(tabs, "Replay Bot", 131.f, 1);

        this->startPage(m_playerPage);
        float left = 137.f, right = 297.f, top = 232.f, gap = 32.f;

        auto cbf = cbfMod();
        m_cbfToggle = this->addRow(
            cbf ? "Click Between Frames" : "CBF (belum terpasang)",
            cbf && !cbf->getSettingValue<bool>("soft-toggle"),
            left, top,
            [](bool value) {
                if (auto mod = cbfMod()) mod->setSettingValue<bool>("soft-toggle", !value);
                else FLAlertLayer::create("CBF", "Pasang dulu mod Click Between Frames.", "OK")->show();
            }
        );
        this->addSaved("Transisi 0", "no-transition", left, top - gap);
        this->addSaved("No Object Glow", "no-glow", left, top - gap * 2);
        this->addSaved("Trail Ship & Wave Saja", "no-trail", left, top - gap * 3);

        this->addSaved("Batasi FPS", "limit-fps", right, top);
        this->addSaved("No Wave Pulse", "no-pulse", right, top - gap);
        this->addSaved("No Death Effect", "no-death", right, top - gap * 2);
        this->addSaved("No Respawn Flash", "no-flash", right, top - gap * 3);
        this->addSaved("Atur Respawn Delay", "custom-delay", right, top - gap * 4);
        this->addSaved("No Particle Icon", "no-particle", left, top - gap * 4);
        this->addSaved("No Orb Pulse", "no-orb-pulse", right, top - gap * 5);

        auto sprite = ButtonSprite::create("Atur Delay & FPS");
        sprite->setScale(0.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            openSettingsPopup(Mod::get(), false);
        });
        button->setPosition({282.f, 32.f});
        m_list->addChild(button);

        this->buildBotPage();
        this->showPage(0);
        return true;
    }

public:
    static ModMenu* create() {
        auto ret = new ModMenu;
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(MyPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto size = CCDirector::get()->getWinSize();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        this->addChild(menu, 100);

        auto sprite = ButtonSprite::create("Mod");
        sprite->setScale(0.7f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            ModMenu::create()->show();
        });
        button->setPosition({35.f, size.height * 0.75f});
        menu->addChild(button);
    }
};

// ===================== GAMEPLAY =====================
class $modify(MyPlayLayer, PlayLayer) {
    struct Fields {
        bool hidTrail = false;
        bool hidParticle = false;
        bool botUsed = false; // attempt ini memakai replay
        std::unordered_map<CCMotionStreak*, float> fades; // kecepatan pudar asli
    };

    void setTrail(PlayerObject* player, bool visible) {
        if (!player) return;
        if (player->m_regularTrail) player->m_regularTrail->setVisible(visible);
        if (player->m_shipStreak) player->m_shipStreak->setVisible(visible);
    }

    // Trail panjang butuh tempat untuk titik 2x lebih banyak
    bool growStreak(CCMotionStreak* streak) {
        auto count = streak->m_uMaxPoints * 2;
        auto grow = [](auto*& array, size_t length) {
            auto result = std::realloc(array, length * sizeof(*array));
            if (!result) return false;
            array = static_cast<std::remove_reference_t<decltype(array)>>(result);
            return true;
        };
        if (!grow(streak->m_pPointState, count)) return false;
        if (!grow(streak->m_pPointVertexes, count)) return false;
        if (!grow(streak->m_pVertices, count * 2)) return false;
        if (!grow(streak->m_pTexCoords, count * 2)) return false;
        if (!grow(streak->m_pColorPointer, count * 8)) return false;
        streak->m_uMaxPoints = count;
        return true;
    }

    void setLength(CCMotionStreak* streak, bool doubled) {
        if (!streak) return;
        auto& fades = m_fields->fades;
        auto found = fades.find(streak);
        if (doubled) {
            if (found == fades.end()) {
                if (!this->growStreak(streak)) return;
                found = fades.emplace(streak, streak->m_fFadeDelta).first;
            }
            streak->m_fFadeDelta = found->second * 0.5f; // pudar 2x lebih lambat
        }
        else if (found != fades.end()) {
            streak->m_fFadeDelta = found->second;
        }
    }

    void updateShipTrail(PlayerObject* player) {
        if (!player) return;
        bool doubled = cfg.noTrail && player->m_isShip; // trail ship 2x panjang
        this->setLength(player->m_regularTrail, doubled);
        this->setLength(player->m_shipStreak, doubled);
    }

    void setParticles(PlayerObject* player, bool hide) {
        if (!player) return;
        // ship dan UFO tetap punya partikel
        bool visible = !hide || player->m_isShip || player->m_isBird;
        CCParticleSystemQuad* list[] = {
            player->m_playerGroundParticles, player->m_trailingParticles,
            player->m_shipClickParticles, player->m_vehicleGroundParticles,
            player->m_ufoClickParticles, player->m_robotBurstParticles,
            player->m_dashParticles, player->m_swingBurstParticles1,
            player->m_swingBurstParticles2, player->m_landParticles0,
            player->m_landParticles1
        };
        for (auto particle : list) {
            if (particle) particle->setVisible(visible);
        }
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        this->updateShipTrail(m_player1);
        this->updateShipTrail(m_player2);

        if (cfg.noParticle || m_fields->hidParticle) {
            this->setParticles(m_player1, cfg.noParticle);
            this->setParticles(m_player2, cfg.noParticle);
            m_fields->hidParticle = cfg.noParticle;
        }

        if (cfg.noTrail) {
            if (m_player1) this->setTrail(m_player1, m_player1->m_isShip);
            if (m_player2) this->setTrail(m_player2, m_player2->m_isShip);
            m_fields->hidTrail = true;
        }
        else if (m_fields->hidTrail) {
            this->setTrail(m_player1, true);
            this->setTrail(m_player2, true);
            m_fields->hidTrail = false;
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // safe mode: hasil replay tidak disimpan sebagai rekor
        bool testMode = m_isTestMode;
        if (m_fields->botUsed) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = testMode;

        if (!player || !player->m_isDead) return;

        // tag 16 = aksi respawn otomatis milik game
        if (cfg.customDelay) {
            if (this->getActionByTag(16)) {
                this->stopActionByTag(16);
                float delay = Mod::get()->getSettingValue<double>("respawn-delay");
                auto action = CCSequence::create(
                    CCDelayTime::create(delay),
                    CCCallFunc::create(this, callfunc_selector(PlayLayer::delayedResetLevel)),
                    nullptr
                );
                action->setTag(16);
                this->runAction(action);
            }
        }
    }

    void resetLevel() {
        bot.resetting = true;
        PlayLayer::resetLevel();
        bot.resetting = false;
        m_fields->botUsed = bot.mode == BotMode::Replay;

        // frame sekarang: 0, atau frame checkpoint di practice mode
        auto frame = m_gameState.m_currentProgress;
        if (bot.mode == BotMode::Record) {
            std::erase_if(bot.inputs, [frame](MacroInput const& input) {
                return input.frame >= frame;
            });
        }
        bot.next = 0;
        while (bot.next < bot.inputs.size() && bot.inputs[bot.next].frame < frame) bot.next++;
    }

    void levelComplete() {
        bool testMode = m_isTestMode;
        if (m_fields->botUsed) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = testMode;
    }

    void markBotUsed() {
        m_fields->botUsed = true;
    }

    void addObject(GameObject* object) {
        if (object && cfg.noGlow) object->m_hasNoGlow = true;
        // sama seperti opsi "NoAudioScale" di editor: orb memakai ukuran normal
        if (cfg.noOrbPulse && typeinfo_cast<RingObject*>(object)) {
            object->m_hasNoAudioScale = true;
            object->m_usesAudioScale = false;
        }
        PlayLayer::addObject(object);
    }
};

class $modify(GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto play = PlayLayer::get();
        if (play && static_cast<GJBaseGameLayer*>(play) == this) {
            // saat replay, sentuhan jari diabaikan
            if (bot.mode == BotMode::Replay && !bot.injecting && !bot.resetting) return;
            if (bot.mode == BotMode::Record) {
                bot.inputs.push_back({ m_gameState.m_currentProgress, down, button, isPlayer1 });
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto play = PlayLayer::get();
        if (play && static_cast<GJBaseGameLayer*>(play) == this && bot.mode == BotMode::Replay) {
            static_cast<MyPlayLayer*>(play)->markBotUsed();
            while (bot.next < bot.inputs.size() && bot.inputs[bot.next].frame <= m_gameState.m_currentProgress) {
                auto input = bot.inputs[bot.next++];
                bot.injecting = true;
                this->handleButton(input.down, input.button, input.player1);
                bot.injecting = false;
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayerObject) {
    void playDeathEffect() {
        if (cfg.noDeath) return;
        PlayerObject::playDeathEffect();
    }

    void playSpawnEffect() {
        if (cfg.noFlash) return;
        PlayerObject::playSpawnEffect();
    }

    void toggleGhostEffect(GhostType type) {
        if (cfg.noTrail) type = GhostType::Disabled;
        PlayerObject::toggleGhostEffect(type);
    }
};

class $modify(HardStreak) {
    void updateStroke(float dt) {
        if (cfg.noPulse) m_pulseSize = 1.f;
        HardStreak::updateStroke(dt);
    }
};

class $modify(CCTransitionScene) {
    bool initWithDuration(float duration, CCScene* scene) {
        if (cfg.noTransition) duration = 0.f;
        return CCTransitionScene::initWithDuration(duration, scene);
    }
};

// ===================== PEMBATAS FPS =====================
class $modify(CCDirector) {
    void drawScene() {
        using clock = std::chrono::steady_clock;
        static auto next = clock::now();

        if (cfg.limitFps) {
            auto fps = Mod::get()->getSettingValue<int64_t>("fps-limit");
            auto frame = std::chrono::duration_cast<clock::duration>(
                std::chrono::duration<double>(1.0 / fps)
            );
            next += frame;
            auto now = clock::now();
            // kalau tertinggal jauh (misalnya habis loading), mulai hitung ulang
            if (next < now || next > now + frame) next = now;
            std::this_thread::sleep_until(next);
        }

        CCDirector::drawScene();
    }
};
