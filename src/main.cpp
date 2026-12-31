#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/binding/UILayer.hpp>
#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/modify/CCTransitionScene.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/file.hpp>
#include <sstream>
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <thread>
#include <random>

using namespace geode::prelude;

// Pengaturan disimpan di memori supaya tidak dibaca ulang tiap frame
static struct Config {
     bool noTransition, noGlow, noTrail, noPulse, noDeath, noFlash, customDelay, limitFps, noOrbPulse, trajectory;
} cfg;

static bool saved(char const* key) {
    return Mod::get()->getSavedValue<bool>(key, false);
}

static void loadConfig() {
    cfg = {
        saved("no-transition"), saved("no-glow"), saved("no-trail"),
        saved("no-pulse"), saved("no-death"), saved("no-flash"), saved("custom-delay"),
        saved("limit-fps"), saved("no-orb-pulse"), saved("show-trajectory")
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
    float x = -1.f; // posisi pemain saat input, dipakai untuk start pos
};

enum class BotMode { Off, Record, Replay };

static struct Bot {
    BotMode mode = BotMode::Off;
    std::vector<MacroInput> inputs;
    size_t next = 0;          // input berikutnya yang diputar
    bool injecting = false;   // input ini berasal dari bot
    bool inCommands = false;  // sedang di dalam processCommands
    unsigned int tick = 0;    // frame saat processCommands mulai
    bool resetting = false;
    std::string name = "macro1";
    bool stepper = false;     // frame stepper aktif
    bool pending = false;     // diminta maju 1 frame
    bool stepping = false;    // sedang menjalankan 1 frame
    bool rewinding = false;   // sedang mundur 1 frame
    int speed = 10;           // speed hack dalam persepuluh (10 = 1.0x)
    float tickX = 0.f;        // posisi pemain saat processCommands mulai
    bool byPos = false;       // replay mengikuti posisi (mulai dari start pos)
    bool restoreHeld = false; // tekan ulang tombol yang sedang tertahan
    bool speedOn = false;     // speed hack aktif atau tidak
} bot;

// ===================== BOT (main seperti manusia) =====================
// Memutar rekamanmu, tapi bisa salah klik. Makin sulit level, makin sering salah.
static struct HumanBot {
    bool on = false;
    std::vector<MacroInput> plan; // salinan rekaman untuk percobaan ini
    bool counted = false;         // hasil percobaan ini sudah dihitung
    int attempts = 0;
    float bestPercent = 0.f;
    void* level = nullptr;
} human;

struct LevelRating {
    char const* name;
    int chance; // peluang tamat per percobaan (%)
};

static int botChoice = 0; // 0 = otomatis dari level

static LevelRating rateLevel(GJGameLevel* level) {
    static LevelRating const manual[] = {
        { "Auto / Easy", 90 }, { "Normal", 70 }, { "Hard", 50 },
        { "Harder", 40 }, { "Insane", 30 }, { "Easy / Medium Demon", 20 },
        { "Hard Demon", 15 }, { "Insane Demon", 10 }, { "Extreme Demon", 3 },
        { "Extreme Demon Sulit", 1 }
    };
    if (botChoice > 0) return manual[botChoice - 1];

    if (!level) return { "-", 0 };
    int difficulty = static_cast<int>(level->m_difficulty);
    if (level->m_demon.value() > 0) {
        switch (level->m_demonDifficulty) {
            case 6: return { "Extreme Demon", 3 };
            case 5: return { "Insane Demon", 10 };
            case 3: return { "Easy Demon", 20 };
            case 4: return { "Medium Demon", 20 };
            default: return { "Hard Demon", 15 };
        }
    }
    if (level->m_autoLevel) return { "Auto", 90 };

    int average = level->m_ratings > 0 ? level->m_ratingsSum / level->m_ratings : 0;
    if (average > 0) difficulty = average;
    else {
        int id = level->m_levelID.value();
        bool official = id > 0 && id < 10000; // level bawaan game
        if (!official) return { "Belum dinilai", 50 };
    }
    switch (difficulty) {
        case 0: return { "Auto", 90 };
        case 1: return { "Easy", 90 };
        case 2: return { "Normal", 70 };
        case 3: return { "Hard", 50 };
        case 4: return { "Harder", 40 };
        case 5: return { "Insane", 30 };
        default: return { "Demon", 20 };
    }
}

// rekaman yang sedang diputar
static std::vector<MacroInput> const& playList() {
    return human.on && PlayLayer::get() ? human.plan : bot.inputs;
}

static int randomInt(int low, int high) {
    static std::mt19937 engine{ std::random_device{}() };
    return std::uniform_int_distribution<int>(low, high)(engine);
}

// undi nasib percobaan ini: kalau gagal, satu klik dibuat telat / terlewat
static void addMistake(int chance, size_t from) {
    if (randomInt(1, 100) <= chance) return; // percobaan ini bersih

    std::vector<size_t> presses;
    for (size_t i = from; i < human.plan.size(); i++) {
        if (human.plan[i].down) presses.push_back(i);
    }
    if (presses.empty()) return;

    size_t index = presses[randomInt(0, static_cast<int>(presses.size()) - 1)];
    MacroInput press = human.plan[index];
    MacroInput release = press;
    release.down = false;
    release.frame += 6;
    for (size_t i = index + 1; i < human.plan.size(); i++) {
        auto const& other = human.plan[i];
        if (!other.down && other.button == press.button && other.player1 == press.player1) {
            release = other;
            break;
        }
    }

    // buang klik ini dan sesudahnya (bot kehilangan irama)
    human.plan.resize(index);
    if (randomInt(0, 1) == 0) return; // klik terlewat

    int late = randomInt(12, 30); // atau klik telat
    for (auto input : { press, release }) {
        input.frame += late;
        if (input.x >= 0.f) input.x += late * 1.3f;
        human.plan.push_back(input);
    }
}

static float playerX(GJBaseGameLayer* layer) {
    return layer && layer->m_player1 ? layer->m_player1->m_position.x : 0.f;
}

// buang input mulai dari frame ini, lalu lepas tombol yang masih tertahan
static void cutInputs(unsigned int frame) {
    std::erase_if(bot.inputs, [frame](MacroInput const& input) {
        return input.frame >= frame;
    });
    std::map<std::pair<int, bool>, bool> held;
    for (auto const& input : bot.inputs) held[{input.button, input.player1}] = input.down;
    for (auto const& [key, down] : held) {
        if (down) bot.inputs.push_back({ frame, false, key.first, key.second, playerX(PlayLayer::get()) });
    }
}

// cari input berikutnya yang harus diputar
static void seekMacro(GJBaseGameLayer* layer, unsigned int frame, bool startPos) {
    // di start pos, frame mulai dari 0 lagi, jadi patokannya posisi pemain
    auto const& inputs = playList();
    bot.byPos = startPos && !inputs.empty() && inputs.front().x >= 0.f;
    float x = playerX(layer);
    bot.next = 0;
    while (bot.next < inputs.size() && (bot.byPos
        ? inputs[bot.next].x < x - 0.05f
        : inputs[bot.next].frame < frame)) bot.next++;
    bot.restoreHeld = bot.byPos;
}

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
    out.precision(9);
    for (auto const& input : bot.inputs) {
        out << input.frame << ' ' << input.down << ' ' << input.button << ' ' << input.player1 << ' ' << input.x << '\n';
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
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream row(line);
        MacroInput input;
        if (!(row >> input.frame >> input.down >> input.button >> input.player1)) continue;
        if (!(row >> input.x)) input.x = -1.f; // macro lama belum menyimpan posisi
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

// pemain bayangan untuk menghitung trajectory (0 = ditekan, 1 = dilepas)
static PlayerObject* ghosts[2] = { nullptr, nullptr };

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
    CCNode* m_humanPage = nullptr;
    CCLabelBMFont* m_humanTab = nullptr;
    CCMenuItemToggler* m_humanToggle = nullptr;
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
        // area tombol seukuran kotak kategori, bukan cuma tulisannya
        auto area = CCNode::create();
        area->setContentSize({105.f, 78.f});
        auto label = CCLabelBMFont::create(title, "goldFont.fnt");
        label->limitLabelWidth(92.f, 0.7f, 0.1f);
        label->setPosition({52.5f, 39.f});
        area->addChild(label);
        auto button = CCMenuItemExt::createSpriteExtra(area, [this, page](auto) {
            this->showPage(page);
        });
        button->setPosition({65.f, y});
        menu->addChild(button);
        return label;
    }

    void showPage(int page) {
        m_playerPage->setVisible(page == 0);
        m_botPage->setVisible(page == 1);
        m_humanPage->setVisible(page == 2);
        m_nameInput->setEnabled(page == 1);
        m_playerTab->setOpacity(page == 0 ? 255 : 110);
        m_botTab->setOpacity(page == 1 ? 255 : 110);
        m_humanTab->setOpacity(page == 2 ? 255 : 110);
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
        // Record/Replay biasa mematikan BOT
        human.on = false;
        m_humanToggle->toggle(false);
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
        m_replayToggle = this->addRow("Replay", bot.mode == BotMode::Replay && !human.on, 300.f, 222.f, [this](bool value) {
            if (value) m_recordToggle->toggle(false);
            this->setMode(value ? BotMode::Replay : BotMode::Off);
        });

        m_nameInput = geode::TextInput::create(220.f, "Nama macro");
        m_nameInput->setCommonFilter(geode::CommonFilter::Alphanumeric);
        m_nameInput->setString(bot.name);
        m_nameInput->setCallback([](std::string const& value) { bot.name = value; });
        m_nameInput->setPosition({282.f, 180.f});
        m_botPage->addChild(m_nameInput);

        this->addSaved("Show Trajectory", "show-trajectory", 150.f, 94.f);

        this->addRow("Frame Stepper", bot.stepper, 300.f, 94.f, [this](bool value) {
            bot.stepper = value;
            bot.pending = false;
            if (!value) return;
            if (auto mod = cbfMod()) {
                mod->setSettingValue<bool>("soft-toggle", true);
                m_cbfToggle->toggle(false);
            }
        });

        this->addSmallButton("Save Macro", 222.f, 137.f, [] { saveMacro(); });
        this->addSmallButton("Load Macro", 342.f, 137.f, [this] {
            MacroList::create([this] { m_nameInput->setString(bot.name); })->show();
        });

        // speed hack: < kurangi 0.1, > tambah 0.1
        auto speedText = CCLabelBMFont::create("", "bigFont.fnt");
        speedText->setPosition({282.f, 46.f});
        m_botPage->addChild(speedText);
        auto change = [speedText](int step) {
            bot.speed = std::clamp(bot.speed + step, 1, 50); // 0.1x sampai 5.0x
            auto text = fmt::format("Speed: {:.1f}x", bot.speed / 10.f);
            speedText->setString(text.c_str());
            speedText->limitLabelWidth(130.f, 0.5f, 0.1f);
        };
        change(0);
        this->addRow("Speed", bot.speedOn, 150.f, 46.f, [](bool value) {
            bot.speedOn = value;
        });
        this->addSmallButton("<", 374.f, 46.f, [change] { change(-1); });
        this->addSmallButton(">", 420.f, 46.f, [change] { change(1); });
    }

    void addText(CCNode* page, std::string const& text, float y, float scale) {
        auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
        label->limitLabelWidth(310.f, scale, 0.1f);
        label->setPosition({282.f, y});
        page->addChild(label);
    }

    void buildHumanPage() {
        this->startPage(m_humanPage);

        m_humanToggle = this->addRow("Bot Main", human.on, 150.f, 222.f, [this](bool value) {
            human.on = value;
            human.plan = bot.inputs;
            bot.mode = value ? BotMode::Replay : BotMode::Off;
            bot.next = 0;
            if (!value) return;
            m_recordToggle->toggle(false);
            m_replayToggle->toggle(false);
            bot.stepper = false;
            if (auto mod = cbfMod()) {
                mod->setSettingValue<bool>("soft-toggle", true);
                m_cbfToggle->toggle(false);
            }
            notify(bot.inputs.empty()
                ? "Rekam atau Load Macro dulu, lalu Restart"
                : "Tekan Restart untuk mulai");
        });

        auto play = PlayLayer::get();
        GJGameLevel* level = play ? play->m_level : nullptr;

        auto levelText = CCLabelBMFont::create("", "bigFont.fnt");
        levelText->setPosition({282.f, 178.f});
        m_humanPage->addChild(levelText);
        auto chanceText = CCLabelBMFont::create("", "bigFont.fnt");
        chanceText->setPosition({282.f, 148.f});
        m_humanPage->addChild(chanceText);

        // < > memilih kesulitan; pilihan pertama = otomatis
        auto change = [levelText, chanceText, level](int step) {
            botChoice = (botChoice + step + 11) % 11;
            auto rating = rateLevel(level);
            auto name = botChoice == 0
                ? fmt::format("Otomatis: {}", rating.name)
                : std::string(rating.name);
            auto chance = fmt::format("Peluang tamat: {}%", rating.chance);
            levelText->setString(name.c_str());
            levelText->limitLabelWidth(210.f, 0.5f, 0.1f);
            chanceText->setString(chance.c_str());
            chanceText->limitLabelWidth(210.f, 0.5f, 0.1f);
        };
        change(0);
        this->addSmallButton("<", 145.f, 178.f, [change] { change(-1); });
        this->addSmallButton(">", 420.f, 178.f, [change] { change(1); });

        this->addText(m_humanPage, fmt::format("Percobaan: {}", human.attempts), 112.f, 0.5f);
        this->addText(m_humanPage, fmt::format("Terbaik: {:.1f}%", human.bestPercent), 86.f, 0.5f);

        this->addSmallButton("Reset Hitungan", 282.f, 46.f, [] {
            human.attempts = 0;
            human.bestPercent = 0.f;
            notify("Hitungan direset");
        });
    }

    bool init() {
        if (!Popup::init(460.f, 290.f)) return false;
        this->setTitle("Mod Menu");
        this->addFrame();

        auto tabs = CCMenu::create();
        tabs->setPosition({0.f, 0.f});
        m_mainLayer->addChild(tabs);
        m_playerTab = this->addTab(tabs, "Global", 212.f, 0);
        m_playerTab->setPositionX(63.5f); // geser supaya muat ikon
        if (auto globe = CCSprite::createWithSpriteFrameName("geode.loader/globe.png")) {
            globe->setScale(18.f / globe->getContentSize().width);
            globe->setPosition({20.5f, 39.f});
            m_playerTab->getParent()->addChild(globe);
        }
        m_botTab = this->addTab(tabs, "Replay Bot", 131.f, 1);
        m_humanTab = this->addTab(tabs, "BOT", 51.f, 2);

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
        this->addSaved("No Orb Pulse", "no-orb-pulse", left, top - gap * 4);

        auto sprite = ButtonSprite::create("Atur Delay & FPS");
        sprite->setScale(0.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            openSettingsPopup(Mod::get(), false);
        });
        button->setPosition({282.f, 32.f});
        m_list->addChild(button);

        this->buildBotPage();
        this->buildHumanPage();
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

        // tombol kotak ukuran 52 x 52
        auto sprite = cocos2d::extension::CCScale9Sprite::create("GJ_button_01.png");
        sprite->setContentSize({52.f, 52.f});
        auto text = CCLabelBMFont::create("Mod", "goldFont.fnt");
        text->limitLabelWidth(40.f, 0.7f, 0.1f);
        text->setPosition({26.f, 28.f});
        sprite->addChild(text);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            ModMenu::create()->show();
        });
        button->setPosition({36.f, size.height * 0.43f});
        menu->addChild(button);
    }
};

// ===================== GAMEPLAY =====================
class $modify(MyPlayLayer, PlayLayer) {
    struct Fields {
        bool hidTrail = false;
        bool botUsed = false; // attempt ini memakai replay atau trajectory
        CCDrawNode* line = nullptr;
        std::vector<GameObject*> obstacles; // blok dan bahaya di level
        bool sorted = false;
        CCMenu* stepMenu = nullptr;   // tombol < dan > di layar
        bool audioPaused = false;
        CCMenuItemSpriteExtra* forward = nullptr; // tombol >
        float holdTime = 0.f;   // lama tombol > ditahan
        float holdSteps = 0.f;  // frame yang menunggu dijalankan
        bool held = false;
        // keadaan game sebelum tiap langkah, dipakai untuk mundur
        std::vector<std::pair<unsigned int, Ref<CheckpointObject>>> history;

        ~Fields() {
            ghosts[0] = ghosts[1] = nullptr;
        }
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

    void copyState(PlayerObject* from, PlayerObject* to) {
        to->setPosition(from->getPosition());
        to->m_position = from->getPosition();
        to->setRotation(from->getRotation());
        to->m_yVelocity = from->m_yVelocity;
        to->m_gravity = from->m_gravity;
        to->m_gravityMod = from->m_gravityMod;
        to->m_playerSpeed = from->m_playerSpeed;
        to->m_vehicleSize = from->m_vehicleSize;
        to->m_platformerXVelocity = from->m_platformerXVelocity;
        to->m_isPlatformer = from->m_isPlatformer;
        to->m_isShip = from->m_isShip;
        to->m_isBird = from->m_isBird;
        to->m_isBall = from->m_isBall;
        to->m_isDart = from->m_isDart;
        to->m_isRobot = from->m_isRobot;
        to->m_isSpider = from->m_isSpider;
        to->m_isSwing = from->m_isSwing;
        to->m_isUpsideDown = from->m_isUpsideDown;
        to->m_isOnGround = from->m_isOnGround;
        to->m_isGoingLeft = from->m_isGoingLeft;
        to->m_isSideways = from->m_isSideways;
        to->m_isDashing = false;
        to->m_isLocked = false;
        to->m_playEffects = false;
    }

    // false kalau jalur berhenti (kena bahaya atau menabrak sisi blok)
    bool checkGhost(PlayerObject* ghost, CCPoint const& before) {
        float half = (ghost->m_isDart ? 5.f : 15.f) * ghost->m_vehicleSize;
        float inner = 4.5f * ghost->m_vehicleSize; // hitbox dalam untuk tabrakan samping
        bool flying = ghost->m_isShip || ghost->m_isBird || ghost->m_isSwing ||
            ghost->m_isBall || ghost->m_isSpider;
        CCPoint pos = ghost->getPosition();

        auto land = [&](float y) {
            pos.y = y;
            ghost->setPosition(pos);
            ghost->m_position = pos;
            ghost->m_yVelocity = 0.0;
            ghost->m_isOnGround = true;
        };
        if (pos.y - half < 90.f) land(90.f + half); // tanah dasar level

        auto& list = m_fields->obstacles;
        auto it = std::lower_bound(list.begin(), list.end(), pos.x - 150.f,
            [](GameObject* object, float x) { return object->getPositionX() < x; });

        for (; it != list.end() && (*it)->getPositionX() < pos.x + 150.f; ++it) {
            auto object = *it;
            CCRect rect = object->getObjectRect();
            CCRect body(pos.x - half, pos.y - half, half * 2.f, half * 2.f);

            if (object->m_objectType != GameObjectType::Solid) {
                float radius = object->m_objectRadius * std::abs(object->getScaleX());
                if (radius > 0.f) { // gergaji: hitbox lingkaran
                    CCPoint center = object->getPosition();
                    float dx = center.x - std::clamp(center.x, body.getMinX(), body.getMaxX());
                    float dy = center.y - std::clamp(center.y, body.getMinY(), body.getMaxY());
                    if (dx * dx + dy * dy <= radius * radius) return false;
                }
                else if (body.intersectsRect(rect)) return false;
                continue;
            }

            if (!body.intersectsRect(rect)) continue;
            if (ghost->m_isDart) return false;

            bool fromTop = before.y - half >= rect.getMaxY() - 10.f;
            bool fromBottom = before.y + half <= rect.getMinY() + 10.f;
            if (fromTop && (flying || !ghost->m_isUpsideDown)) land(rect.getMaxY() + half);
            else if (fromBottom && (flying || ghost->m_isUpsideDown)) land(rect.getMinY() - half);
            else {
                CCRect core(pos.x - inner, pos.y - inner, inner * 2.f, inner * 2.f);
                if (core.intersectsRect(rect)) return false;
            }
        }
        return true;
    }

    void drawTrajectory() {
        auto fields = m_fields.self();
        if (!cfg.trajectory) {
            if (fields->line) fields->line->clear();
            return;
        }
        if (!m_player1 || m_player1->m_isDead || !m_objectLayer) return;

        if (!fields->line) {
            fields->line = CCDrawNode::create();
            m_objectLayer->addChild(fields->line, 1000);
        }
        if (!ghosts[0]) {
            for (auto& ghost : ghosts) {
                ghost = PlayerObject::create(1, 1, this, m_objectLayer, true);
                ghost->setVisible(false);
                m_objectLayer->addChild(ghost);
            }
        }
        if (!fields->sorted) {
            std::sort(fields->obstacles.begin(), fields->obstacles.end(),
                [](GameObject* a, GameObject* b) { return a->getPositionX() < b->getPositionX(); });
            fields->sorted = true;
        }

        fields->botUsed = true; // safe mode: rekor tidak disimpan
        fields->line->clear();

        for (int i = 0; i < 2; i++) {
            auto ghost = ghosts[i];
            this->copyState(m_player1, ghost);
            if (i == 0) ghost->pushButton(PlayerButton::Jump);
            else ghost->releaseButton(PlayerButton::Jump);

            ccColor4F color = i == 0 ? ccColor4F{0.f, 1.f, 0.f, 1.f} : ccColor4F{1.f, 0.f, 0.f, 1.f};
            for (int step = 0; step < 312; step++) {
                CCPoint before = ghost->getPosition();
                ghost->update(0.25f);
                bool alive = this->checkGhost(ghost, before);
                fields->line->drawSegment(before, ghost->getPosition(), 0.6f, color);
                if (!alive) break;
            }

            // kotak di ujung garis: posisi pemain di akhir prediksi
            CCPoint end = ghost->getPosition();
            auto box = [&](float half, ccColor4F const& fill, ccColor4F const& border) {
                CCPoint points[4] = {
                    {end.x - half, end.y - half}, {end.x + half, end.y - half},
                    {end.x + half, end.y + half}, {end.x - half, end.y + half}
                };
                fields->line->drawPolygon(points, 4, fill, 0.5f, border);
            };
            box(15.f * ghost->m_vehicleSize, {1.f, 0.2f, 0.8f, 1.f}, {1.f, 0.f, 0.2f, 1.f});
            box(4.f * ghost->m_vehicleSize, {1.f, 1.f, 1.f, 1.f}, {0.f, 1.f, 0.4f, 1.f});
        }
    }

    CCMenuItemSpriteExtra* addStepButton(CCMenu* menu, char const* title, CCPoint const& position, std::function<void()> action) {
        auto sprite = ButtonSprite::create(title);
        sprite->setScale(0.9f);
        sprite->setOpacity(170);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        button->setPosition(position);
        button->setScale(2.f);     // tombol 2x lebih besar
        button->m_baseScale = 2.f; // tetap 2x setelah ditekan
        menu->addChild(button);
        return button;
    }

    // tombol > ditahan: game jalan dengan kecepatan 0.20
    void updateHold(float dt) {
        auto fields = m_fields.self();
        if (!fields->forward || !fields->forward->isSelected()) {
            fields->holdTime = 0.f;
            fields->holdSteps = 0.f;
            fields->held = false;
            return;
        }
        fields->holdTime += dt;
        if (fields->holdTime < 0.25f) return; // ketukan biasa = 1 frame
        fields->held = true;
        fields->holdSteps += dt * 240.f * 0.20f;
        if (fields->holdSteps >= 1.f) {
            fields->holdSteps = std::min(fields->holdSteps - 1.f, 1.f);
            this->stepForward();
        }
    }

    void forgetFrom(unsigned int frame) {
        auto& history = m_fields->history;
        while (!history.empty() && history.back().first >= frame) history.pop_back();
    }

    void stepForward() {
        if (!m_player1 || m_player1->m_isDead) return;
        unsigned int frame = m_gameState.m_currentProgress;
        this->forgetFrom(frame);
        if (m_isPracticeMode) {
            if (auto checkpoint = this->createCheckpoint()) {
                auto& history = m_fields->history;
                history.emplace_back(frame, checkpoint);
                if (history.size() > 240) history.erase(history.begin());
            }
        }
        bot.pending = true;
    }

    void stepBack() {
        if (!m_isPracticeMode) return notify("Mundur butuh Practice Mode");
        this->forgetFrom(m_gameState.m_currentProgress);
        auto& history = m_fields->history;
        if (history.empty()) return notify("Tidak bisa mundur lagi");

        unsigned int frame = history.back().first;
        Ref<CheckpointObject> checkpoint = history.back().second;
        history.pop_back();

        bot.pending = false;
        this->stopActionByTag(16); // batalkan respawn otomatis
        this->storeCheckpoint(checkpoint);
        bot.rewinding = true;
        this->resetLevel();
        bot.rewinding = false;
        this->removeCheckpoint(false);
        m_gameState.m_currentProgress = frame;

        if (bot.mode == BotMode::Record) cutInputs(frame);
        seekMacro(this, frame, m_startPosObject != nullptr);
        this->drawTrajectory();
    }

    void updateStepper(float dt) {
        auto fields = m_fields.self();
        if (!bot.stepper) {
            if (fields->stepMenu) fields->stepMenu->setVisible(false);
            if (fields->audioPaused) {
                FMODAudioEngine::get()->resumeAllAudio();
                fields->audioPaused = false;
            }
            fields->history.clear();
            return;
        }

        fields->botUsed = true; // safe mode: rekor tidak disimpan
        if (!fields->stepMenu && m_uiLayer) {
            auto size = CCDirector::get()->getWinSize();
            auto menu = CCMenu::create();
            menu->setPosition({0.f, 0.f});
            float y = size.height * 0.55f;
            this->addStepButton(menu, "<", {size.width - 130.f, y}, [this] { this->stepBack(); });
            fields->forward = this->addStepButton(menu, ">", {size.width - 50.f, y}, [this] {
                // setelah ditahan, saat dilepas jangan maju 1 frame lagi
                if (!m_fields->held) this->stepForward();
            });
            m_uiLayer->addChild(menu, 100);
            fields->stepMenu = menu;
        }
        if (fields->stepMenu) fields->stepMenu->setVisible(true);
        FMODAudioEngine::get()->pauseAllAudio();
        fields->audioPaused = true;
        this->updateHold(dt);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        this->updateShipTrail(m_player1);
        this->updateShipTrail(m_player2);
        this->drawTrajectory();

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

    // hitung hasil satu percobaan BOT
    void countAttempt(float percent) {
        if (!human.on || human.counted) return;
        human.counted = true;
        human.attempts++;
        human.bestPercent = std::max(human.bestPercent, percent);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // safe mode: hasil replay tidak disimpan sebagai rekor
        bool testMode = m_isTestMode;
        if (m_fields->botUsed) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = testMode;

        if (!player || !player->m_isDead) return;
        this->countAttempt(this->getCurrentPercent());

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
        bot.pending = false;
        m_fields->botUsed = bot.mode == BotMode::Replay;

        // frame sekarang: 0, atau frame checkpoint di practice mode
        auto frame = m_gameState.m_currentProgress;
        if (bot.mode == BotMode::Record && !bot.rewinding) cutInputs(frame);
        if (human.on) {
            if (human.level != static_cast<void*>(m_level)) {
                human.level = m_level;
                human.attempts = 0;
                human.bestPercent = 0.f;
            }
            human.counted = false;
            human.plan = bot.inputs;
        }
        seekMacro(this, frame, m_startPosObject != nullptr);
        if (human.on) addMistake(rateLevel(m_level).chance, bot.next);
    }

    void levelComplete() {
        bool testMode = m_isTestMode;
        if (m_fields->botUsed) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = testMode;
        if (human.on && !human.counted) {
            this->countAttempt(100.f);
            notify(fmt::format("Bot tamat di percobaan ke-{}", human.attempts));
        }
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

        if (object && !object->m_isNoTouch && (
            object->m_objectType == GameObjectType::Solid ||
            object->m_objectType == GameObjectType::Hazard ||
            object->m_objectType == GameObjectType::AnimatedHazard
        )) {
            m_fields->obstacles.push_back(object);
            m_fields->sorted = false;
        }
    }
};

// ===================== REPLAY BOT DI EDITOR =====================
static unsigned int editorStart = 0; // frame saat playtest dimulai

static bool botActive(GJBaseGameLayer* layer) {
    auto play = PlayLayer::get();
    if (play && static_cast<GJBaseGameLayer*>(play) == layer) return true;
    auto editor = LevelEditorLayer::get();
    return editor && static_cast<GJBaseGameLayer*>(editor) == layer &&
        editor->m_playbackMode == PlaybackMode::Playing;
}

static unsigned int botFrame(GJBaseGameLayer* layer) {
    auto editor = LevelEditorLayer::get();
    bool inEditor = editor && static_cast<GJBaseGameLayer*>(editor) == layer;
    return layer->m_gameState.m_currentProgress - (inEditor ? editorStart : 0);
}

class $modify(LevelEditorLayer) {
    void onPlaytest() {
        bot.resetting = true;
        LevelEditorLayer::onPlaytest();
        bot.resetting = false;
        editorStart = m_gameState.m_currentProgress;
        if (bot.mode == BotMode::Record) cutInputs(0); // rekam dari awal
        seekMacro(this, 0, playerX(this) > 30.f);
    }
};

// tombol Mod di menu pause editor
class $modify(EditorPauseLayer) {
    void customSetup() {
        EditorPauseLayer::customSetup();
        auto size = CCDirector::get()->getWinSize();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        this->addChild(menu, 100);

        auto sprite = ButtonSprite::create("Mod");
        sprite->setScale(0.7f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            ModMenu::create()->show();
        });
        button->setPosition({36.f, size.height * 0.43f});
        menu->addChild(button);
        handleTouchPriority(this); // supaya tombolnya bisa ditekan
    }
};

class $modify(GJBaseGameLayer) {
    void update(float dt) {
        auto play = PlayLayer::get();
        if (play && static_cast<GJBaseGameLayer*>(play) == this) {
            static_cast<MyPlayLayer*>(play)->updateStepper(dt);
            if (bot.stepper) {
                if (!bot.pending) return; // game diam sampai tombol > ditekan
                bot.pending = false;
                bot.stepping = true;
                auto before = m_gameState.m_currentProgress;
                GJBaseGameLayer::update(1.f / 240.f);
                bot.stepping = false;

                // setelah mundur, game bisa melewatkan langkah pertama: ulangi
                static int retries = 0;
                if (m_gameState.m_currentProgress == before && retries < 3) {
                    retries++;
                    bot.pending = true;
                }
                else retries = 0;
                return;
            }
        }
        GJBaseGameLayer::update(dt);
    }

    double getModifiedDelta(float dt) {
        double result = GJBaseGameLayer::getModifiedDelta(dt);
        if (bot.stepping) {
            m_extraDelta = 0.0;
            return 1.0 / 240.0 + 0.0000001; // 1 langkah = 1/240 detik
        }
        return result;
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (botActive(this)) {
            // saat replay, sentuhan jari diabaikan
            if (bot.mode == BotMode::Replay && !bot.injecting && !bot.resetting) return;
            if (bot.mode == BotMode::Record) {
                // catat frame yang sama dengan yang dicek saat replay
                unsigned int frame = bot.inCommands ? bot.tick : botFrame(this);
                float x = bot.inCommands ? bot.tickX : playerX(this);
                bot.inputs.push_back({ frame, down, button, isPlayer1, x });
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!botActive(this)) {
            GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
            return;
        }

        // Click Between Steps bawaan game bikin bot tidak akurat
        if (bot.mode != BotMode::Off || bot.stepper) m_clickBetweenSteps = false;

        bot.tick = botFrame(this);
        bot.tickX = playerX(this);
        if (bot.mode == BotMode::Replay) {
            if (auto play = PlayLayer::get()) static_cast<MyPlayLayer*>(play)->markBotUsed();
            auto const& inputs = playList();
            // mulai dari start pos: tekan lagi tombol yang seharusnya sedang ditahan
            if (bot.restoreHeld) {
                bot.restoreHeld = false;
                std::map<std::pair<int, bool>, bool> held;
                for (size_t i = 0; i < bot.next && i < inputs.size(); i++) {
                    held[{inputs[i].button, inputs[i].player1}] = inputs[i].down;
                }
                for (auto const& [key, down] : held) {
                    if (!down) continue;
                    bot.injecting = true;
                    this->handleButton(true, key.first, key.second);
                    bot.injecting = false;
                }
            }

            while (bot.next < inputs.size() && (bot.byPos
                ? inputs[bot.next].x <= bot.tickX + 0.05f
                : inputs[bot.next].frame <= bot.tick)) {
                auto input = inputs[bot.next++];
                bot.injecting = true;
                this->handleButton(input.down, input.button, input.player1);
                bot.injecting = false;
            }
        }

        bot.inCommands = true;
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        bot.inCommands = false;
    }
};

class $modify(PlayerObject) {
    void incrementJumps() {
        // lompatan pemain bayangan tidak boleh masuk statistik
        if (this == ghosts[0] || this == ghosts[1]) return;
        PlayerObject::incrementJumps();
    }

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

// ===================== SPEED HACK =====================
class $modify(CCScheduler) {
    void update(float dt) {
        // hanya saat bermain; menu, pause, dan frame stepper tetap normal
        auto play = PlayLayer::get();
        float speed = 1.f;
        if (play && !play->m_isPaused && !bot.stepper && bot.speedOn) speed = bot.speed / 10.f;

        // musik ikut dipercepat / diperlambat
        static float pitch = 1.f;
        if (speed != pitch) {
            if (auto music = FMODAudioEngine::get()->m_backgroundMusicChannel) {
                music->setPitch(speed);
            }
            pitch = speed;
        }

        // safe mode: rekor tidak disimpan
        if (speed != 1.f) static_cast<MyPlayLayer*>(play)->markBotUsed();
        CCScheduler::update(dt * speed);
    }
};
