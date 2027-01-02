#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/GJListLayer.hpp>
#include <Geode/binding/LevelInfoLayer.hpp>
#include <Geode/binding/LevelSelectLayer.hpp>
#include <Geode/binding/LevelTools.hpp>
#include <Geode/binding/MusicDownloadManager.hpp>
#include <Geode/binding/SongInfoObject.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/ui/General.hpp>
#include <Geode/modify/EndLevelLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/CCParticleSystemQuad.hpp>
#include <Geode/modify/CCParticleBatchNode.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/PointNode.hpp>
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
#include <Geode/ui/ColorPickPopup.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <sstream>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <chrono>
#include <thread>

using namespace geode::prelude;

// Pengaturan disimpan di memori supaya tidak dibaca ulang tiap frame
static struct Config {
     bool noTransition, noGlow, noTrail, noPulse, noDeath, noFlash, customDelay, noOrbPulse, noParticle;
     int waveSize; // ukuran wave trail x10 (10 = normal)
     bool customWave;
} cfg;

static int fpsValue() {
    return std::clamp(Mod::get()->getSavedValue<int>("fps", 120), 30, 120);
}

static bool saved(char const* key) {
    return Mod::get()->getSavedValue<bool>(key, false);
}

static void loadConfig() {
    cfg = {
        saved("no-transition"), saved("no-glow"), saved("no-trail"),
        saved("no-pulse"), saved("no-death"), saved("no-flash"), saved("custom-delay"),
        saved("no-orb-pulse"), saved("no-particle"),
        Mod::get()->getSavedValue<int>("wave-size", 10),
        saved("custom-wave")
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

// ===================== FRAME WINDOW =====================
// window = berapa lama sebuah klik boleh dilakukan tanpa mati, diukur per tick
// fisika game 240 tick per detik. Nomor frame ditentukan dari Hz (240 / tick)
static constexpr int MAX_TICKS = 24; // 10 Hz; lebih lebar dari ini dilewati
// tahap 2: geseran klik berikutnya yang dicoba (tick)
static constexpr int FIX_SHIFTS[] = { -2, 2, -4, 4, -6, 6, -8, 8 };
static constexpr int FIX_COUNT = 8;
static struct Measure {
    bool active = false;   // sedang mengukur
    bool restart = false;  // ulang level di frame berikutnya
    bool died = false;     // percobaan ini mati
    // tahap: siapkan titik ulang, cek macro dari titik itu, uji geseran
    enum Stage { Prepare, Verify, Test } stage = Prepare;
    bool fresh = false;    // pengukuran baru: buang titik ulang lama
    bool done = false;     // selesai: restart level
    bool fromStart = false; // titik ulang tidak akurat: ulang dari awal
    std::vector<MacroInput> original;
    std::vector<size_t> presses;  // posisi tiap input (tekan dan lepas) yang diukur
    // lebar window tiap klik dalam tick (1/240 detik)
    std::vector<int> result;
    size_t click = 0;
    int offset = 0, early = 0, late = 0; // dalam tick
    int fix = 0;                  // tahap 2: 0 = klik berikutnya tidak digeser
    unsigned int nextAt = 0;      // frame klik berikutnya di percobaan ini
    unsigned int target = 0;      // selamat sampai frame ini = berhasil
    unsigned int diedAt = 0;      // tick saat percobaan mati
    bool steer = false;           // klik ini di ship, wave, atau swing
    // mode pemain saat tiap input diputar: -1 belum diketahui,
    // 1 = ship/wave/swing, 2 = robot, 0 = lainnya
    std::vector<int> modes;
    // berapa angka m_currentProgress naik tiap 1 tick fisika (1 atau 2),
    // diperiksa otomatis saat macro diputar
    unsigned int step = 2;
    int singles = 0, doubles = 0; // berapa kali terlihat naik 1 atau 2
    std::vector<std::pair<unsigned int, int>> data; // frame klik, window
} fw;

// warna tiap frame window (0-10)
static int defaultColor(int slot) {
    static int const colors[11] = {
        0xFF698C, 0xFF503C, 0xFFA532, 0xFFF064, 0x6EE66E, 0x6EF0FF,
        0x6EB9FF, 0x6EB9FF, 0x7882FF, 0x7882FF, 0xB97DFF
    };
    return colors[std::clamp(slot, 0, 10)];
}

static std::string colorKey(int slot) {
    return fmt::format("color2-{}", slot);
}

static ccColor3B frameColor(int slot) {
    int value = Mod::get()->getSavedValue<int>(colorKey(slot), defaultColor(slot));
    return ccc3((value >> 16) & 255, (value >> 8) & 255, value & 255);
}

static std::string frameName(int slot) {
    return fmt::format("{}", slot);
}

// baris untuk sebuah window (tick): 0-10 frame, -1 = di bawah 10 Hz (dilewati)
static int slotOf(int ticks) {
    if (ticks <= 0 || ticks > MAX_TICKS) return -1;
    int hz = 240 / ticks; // koma dibuang: 26,7 Hz dihitung 26
    if (hz > 30) return 0;
    if (hz == 30) return 1;
    if (hz >= 26) return 2;
    if (hz >= 24) return 3;
    if (hz >= 21) return 4;
    if (hz >= 20) return 5;
    if (hz >= 17) return 6;
    if (hz >= 15) return 7;
    if (hz >= 13) return 8;
    if (hz >= 11) return 9;
    return 10;
}

// ubah tick fisika (1/240 detik) ke satuan frame game
static unsigned int tu(unsigned int ticks) {
    return ticks * fw.step;
}

static void stopMeasure() {
    if (!fw.active) return;
    fw.active = false;
    bot.inputs = fw.original;
    bot.next = 0;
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
    auto const& inputs = bot.inputs;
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

static std::string windowKey() {
    return "window4-" + bot.name; // hasil lama tidak dipakai
}

// hasil hanya dipakai kalau masih cocok dengan macro yang sedang dimuat
static void loadWindows() {
    fw.data.clear();
    auto flat = Mod::get()->getSavedValue<std::vector<int>>(windowKey(), {});
    std::vector<unsigned int> frames;
    for (auto const& input : bot.inputs) frames.push_back(input.frame);
    if (flat.size() != frames.size() * 2) return;
    for (size_t i = 0; i < frames.size(); i++) {
        if (static_cast<unsigned int>(flat[i * 2]) != frames[i]) {
            fw.data.clear();
            return;
        }
        fw.data.emplace_back(frames[i], flat[i * 2 + 1]);
    }
}

static void saveWindows() {
    std::vector<int> flat;
    for (size_t i = 0; i < fw.presses.size(); i++) {
        flat.push_back(static_cast<int>(fw.original[fw.presses[i]].frame));
        flat.push_back(fw.result[i]);
    }
    Mod::get()->setSavedValue(windowKey(), flat);
}

static unsigned int pressFrame() {
    return fw.original[fw.presses[fw.click]].frame;
}

// posisi klik (tekan) berikutnya sesudah input ke-p, ukuran macro = tidak ada
static size_t nextPressIndex(size_t p) {
    for (size_t i = p + 1; i < fw.original.size(); i++) {
        if (fw.original[i].down) return i;
    }
    return fw.original.size();
}

// aturan lolos. Di ship, wave, swing: selamat sampai klik berikutnya.
// Mode lain: harus selamat juga sesudah klik berikutnya (paling lama 0,5 detik)
static unsigned int passTarget(unsigned int press, unsigned int next, unsigned int after) {
    if (!next) return press + tu(240);           // klik terakhir
    if (next > press + tu(480)) return press + tu(480); // maksimal 2 detik
    if (fw.steer) return std::max(next, press + tu(12));
    unsigned int target = next + tu(120);
    if (after) target = std::clamp(after, next + tu(24), next + tu(120));
    return target;
}

// geser satu klik (tekan + lepas) sebanyak shift tick.
// false = geseran itu tidak mungkin (menabrak klik lain)
static bool shiftPress(size_t p, long long shift) {
    auto& press = bot.inputs[p];
    auto same = [&press](MacroInput const& other) {
        return other.button == press.button && other.player1 == press.player1;
    };
    long long frame = static_cast<long long>(press.frame) + shift;
    if (frame < 0) return false;
    for (size_t i = p; i-- > 0;) {
        if (!same(bot.inputs[i])) continue;
        if (frame <= static_cast<long long>(bot.inputs[i].frame)) return false;
        break;
    }

    // tombol dilepas ikut digeser supaya lama tahan tetap sama
    size_t release = 0, after = 0;
    for (size_t i = p + 1; i < bot.inputs.size(); i++) {
        if (!same(bot.inputs[i])) continue;
        if (!release) release = i;
        else { after = i; break; }
    }
    if (release) {
        long long up = static_cast<long long>(bot.inputs[release].frame) + shift;
        if (after) up = std::min(up, static_cast<long long>(bot.inputs[after].frame) - 1);
        if (up <= frame) return false;
        bot.inputs[release].frame = static_cast<unsigned int>(up);
    }
    press.frame = static_cast<unsigned int>(frame);
    return true;
}

// geser satu input saja (tekan atau lepas) sebanyak shift tick
static bool shiftSingle(size_t r, long long shift) {
    auto& release = bot.inputs[r];
    auto same = [&release](MacroInput const& other) {
        return other.button == release.button && other.player1 == release.player1;
    };
    long long frame = static_cast<long long>(release.frame) + shift;
    if (frame < 0) return false;
    for (size_t i = r; i-- > 0;) {
        if (!same(bot.inputs[i])) continue;
        if (frame <= static_cast<long long>(bot.inputs[i].frame)) return false;
        break;
    }
    for (size_t i = r + 1; i < bot.inputs.size(); i++) {
        if (!same(bot.inputs[i])) continue;
        if (frame >= static_cast<long long>(bot.inputs[i].frame)) return false;
        break;
    }
    release.frame = static_cast<unsigned int>(frame);
    return true;
}

// input berikutnya (tekan atau lepas) dari tombol yang sama
static size_t nextInput(size_t p) {
    for (size_t i = p + 1; i < fw.original.size(); i++) {
        if (fw.original[i].button == fw.original[p].button &&
            fw.original[i].player1 == fw.original[p].player1) return i;
    }
    return fw.original.size();
}

// wave, ship, swing: hanya input yang diukur yang digeser. Kalau mati,
// belokan berikutnya boleh disesuaikan. Lolos = selamat sampai belokan
// sesudahnya (patokannya macro asli, jadi tidak ikut bergeser)
static bool buildSteerTest(size_t p, long long shift) {
    size_t size = fw.original.size();
    size_t n = nextInput(p);
    size_t m = n < size ? nextInput(n) : size;
    if (fw.fix > 0 && (n >= size ||
        !shiftSingle(n, FIX_SHIFTS[fw.fix - 1] * static_cast<int>(fw.step)))) return false;
    if (!shiftSingle(p, shift)) return false;

    unsigned int press = fw.original[p].frame;
    unsigned int target = press + tu(240);
    if (m < size) target = fw.original[m].frame;
    else if (n < size) target = fw.original[n].frame + tu(120);
    target = std::min(target, press + tu(480));
    fw.target = std::max(target, bot.inputs[p].frame + tu(12));
    fw.nextAt = n < size ? fw.original[n].frame : 0;
    std::stable_sort(bot.inputs.begin(), bot.inputs.end(),
        [](MacroInput const& a, MacroInput const& b) { return a.frame < b.frame; });
    return true;
}

// susun macro untuk satu percobaan
static bool buildTest() {
    bot.inputs = fw.original;
    size_t p = fw.presses[fw.click];
    size_t nextIndex = nextPressIndex(p);
    bool hasNext = nextIndex < fw.original.size();
    size_t afterIndex = hasNext ? nextPressIndex(nextIndex) : fw.original.size();
    unsigned int after = afterIndex < fw.original.size() ? fw.original[afterIndex].frame : 0;
    if (fw.stage != Measure::Test) { // macro asli, tanpa geseran
        fw.target = pressFrame() + tu(240);
        if (hasNext) {
            fw.target = std::max(fw.target,
                passTarget(pressFrame(), fw.original[nextIndex].frame, after));
        }
        // wave/ship/swing diuji sampai dua belokan ke depan, jadi dicek sejauh itu juga
        size_t n = nextInput(p);
        size_t m = n < fw.original.size() ? nextInput(n) : n;
        if (m < fw.original.size()) {
            fw.target = std::max(fw.target,
                std::min(fw.original[m].frame, pressFrame() + tu(480)));
        }
        return true;
    }
    if (fw.steer) return buildSteerTest(p, static_cast<long long>(fw.offset) * fw.step);
    // tahap 2: klik berikutnya digeser dulu, baru input yang diukur
    if (fw.fix > 0 && (!hasNext || !shiftPress(nextIndex, FIX_SHIFTS[fw.fix - 1] * static_cast<int>(fw.step)))) {
        return false;
    }
    long long shift = static_cast<long long>(fw.offset) * fw.step;
    bool moved = fw.original[p].down ? shiftPress(p, shift) : shiftSingle(p, shift);
    if (!moved) return false;
    fw.nextAt = hasNext ? bot.inputs[nextIndex].frame : 0;
    fw.target = passTarget(bot.inputs[p].frame, fw.nextAt, after);
    std::stable_sort(bot.inputs.begin(), bot.inputs.end(),
        [](MacroInput const& a, MacroInput const& b) { return a.frame < b.frame; });
    return true;
}

// jumlah Hz semua klik disimpan per level, dipakai My List
static void saveLevelHz() {
    auto play = PlayLayer::get();
    if (!play || !play->m_level) return;
    int id = play->m_level->m_levelID.value();
    if (id <= 0) return; // level buatan di editor tidak punya ID
    int total = 0;
    for (auto ticks : fw.result) {
        if (ticks > 0 && ticks <= MAX_TICKS) total += 240 / static_cast<int>(ticks);
    }
    Mod::get()->setSavedValue<int>(fmt::format("hz-{}", id), total);
}

static void finishMeasure() {
    saveLevelHz();
    saveWindows();
    stopMeasure();
    loadWindows();
    fw.done = true;
    notify(fmt::format("Selesai (1 tick = {} angka)", fw.step));
}

// mulai mengukur klik berikutnya
static void beginClick() {
    // lepas klik hanya diukur di ship, wave, swing, dan robot
    while (!fw.original[fw.presses[fw.click]].down && fw.modes[fw.presses[fw.click]] == 0) {
        fw.result[fw.click] = 0; // 0 = dilewati
        fw.click++;
        if (fw.click >= fw.presses.size()) return finishMeasure();
    }
    int mode = fw.modes[fw.presses[fw.click]];
    fw.offset = -1;
    fw.early = fw.late = 0;
    fw.fromStart = false;
    fw.steer = mode > 0 && (mode & 1);
    fw.fix = 0;
    fw.stage = Measure::Prepare;
    buildTest();
    fw.restart = true;
}

// simpan hasil klik ini lalu pindah ke klik berikutnya
static void nextClick(int result) {
    fw.result[fw.click] = result;
    fw.click++;
    if (fw.click >= fw.presses.size()) return finishMeasure();
    beginClick();
}

// lanjut ke percobaan berikutnya setelah tahu selamat atau mati
static void nextTest(bool passed) {
    if (fw.offset < 0) { // menguji lebih cepat
        if (passed) fw.early++;
        if (passed && fw.early < MAX_TICKS) fw.offset--;
        else fw.offset = 1;
    }
    else { // menguji lebih lambat
        if (passed) {
            fw.late++;
            fw.offset++;
        }
        if (!passed || fw.early + fw.late >= MAX_TICKS) {
            // MAX_TICKS + 1 = lebih dari 10 frame
            return nextClick(std::min(1 + fw.early + fw.late, MAX_TICKS + 1));
        }
    }
    bool ok = buildTest();
    // wave/ship/swing: geseran bisa jadi mungkin kalau belokan berikutnya ikut digeser
    while (!ok && fw.steer && fw.fix < FIX_COUNT) {
        fw.fix++;
        ok = buildTest();
    }
    if (!ok) {
        fw.fix = 0;
        return nextTest(false);
    }
    fw.restart = true;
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
    stopMeasure();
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
    loadWindows();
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

// ===================== MY LIST =====================
// level yang sudah tamat (normal 100%) dan diukur, urut dari total Hz terbesar
struct BeatenLevel {
    Ref<GJGameLevel> level;
    int hz = 0;
    int rank = 0, attempts = 0, jumps = 0;
};

// tingkat rating level, untuk ikon dan urutan kalau total Hz sama
static int ratingRank(GJGameLevel* level) {
    if (!level->m_demon.value() && level->m_stars.value() < 10) return level->m_stars.value();
    switch (level->m_demonDifficulty) {
        case 3: return 101; // easy demon
        case 4: return 102; // medium
        case 5: return 104; // insane
        case 6: return 105; // extreme
        default: return 103; // hard
    }
}

static std::vector<BeatenLevel> beatenLevels() {
    std::vector<BeatenLevel> list;
    std::vector<int> seen;
    auto add = [&list, &seen](GJGameLevel* level) {
        if (!level || level->m_normalPercent.value() < 100) return;
        int id = level->m_levelID.value();
        if (id <= 0 || std::find(seen.begin(), seen.end(), id) != seen.end()) return;
        // data kosong (tanpa nama) dilewati, supaya data lengkapnya bisa dipakai
        if (std::string(level->m_levelName).empty()) return;
        int hz = Mod::get()->getSavedValue<int>(fmt::format("hz-{}", id), -1);
        if (hz < 0) return; // hanya level yang sudah diukur
        seen.push_back(id);
        list.push_back({
            level,
            hz,
            ratingRank(level),
            level->m_attempts.value(),
            level->m_jumps.value(),
        });
    };

    auto manager = GameLevelManager::sharedState();
    for (int id = 1; id <= 22; id++) add(manager->getMainLevel(id, true)); // level resmi
    auto addAll = [&add](CCArray* levels) {
        if (!levels) return;
        for (unsigned int i = 0; i < levels->count(); i++) {
            add(static_cast<GJGameLevel*>(levels->objectAtIndex(i)));
        }
    };
    addAll(manager->getCompletedLevels(false));
    addAll(manager->getSavedLevels(false, 0));

    std::stable_sort(list.begin(), list.end(), [](BeatenLevel const& a, BeatenLevel const& b) {
        if (a.hz != b.hz) return a.hz > b.hz;
        return a.rank > b.rank;
    });
    return list;
}

// ===================== BACKUP =====================
// isi file: total Hz per level, hasil ukur, dan macro (teks biasa)
static std::string makeBackup() {
    std::ostringstream out;
    out << "MODMENU-BACKUP 1\n";
    for (auto const& item : beatenLevels()) {
        GJGameLevel* level = item.level;
        out << "HZ " << level->m_levelID.value() << ' ' << item.hz << '\n';
    }

    auto files = utils::file::readDirectory(macroFolder());
    if (!files) return out.str(); // belum ada macro
    for (auto const& path : files.unwrap()) {
        if (path.extension().value_or("") != "txt") continue;
        auto name = std::string(path.stem().value_or(""));
        auto text = utils::file::readString(macroFolder() + "/" + name + ".txt");
        if (!text) continue;

        std::vector<std::string> lines;
        std::istringstream in(text.unwrap());
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
        out << "MACRO " << lines.size() << ' ' << name << '\n';
        for (auto const& each : lines) out << each << '\n';

        auto result = Mod::get()->getSavedValue<std::vector<int>>("window4-" + name, {});
        if (!result.empty()) {
            out << "WIN " << name << '\n';
            for (int value : result) out << value << ' ';
            out << '\n';
        }
    }
    return out.str();
}

// false = bukan file backup mod ini
static bool restoreBackup(std::string const& text) {
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line.rfind("MODMENU-BACKUP 1", 0) != 0) return false;

    (void)utils::file::createDirectoryAll(macroFolder());
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream row(line);
        std::string type;
        row >> type;
        if (type == "HZ") {
            int id = 0, hz = 0;
            if (row >> id >> hz) Mod::get()->setSavedValue<int>(fmt::format("hz-{}", id), hz);
        }
        else if (type == "MACRO") {
            size_t count = 0;
            std::string name;
            if (!(row >> count) || !std::getline(row >> std::ws, name)) continue;
            std::string body, each;
            for (size_t i = 0; i < count && std::getline(in, each); i++) body += each + '\n';
            if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) continue;
            (void)utils::file::writeString(macroFolder() + "/" + name + ".txt", body);
        }
        else if (type == "WIN") {
            std::string name, values;
            if (!std::getline(row >> std::ws, name) || !std::getline(in, values)) continue;
            std::istringstream numbers(values);
            std::vector<int> flat;
            int value = 0;
            while (numbers >> value) flat.push_back(value);
            Mod::get()->setSavedValue("window4-" + name, flat);
        }
    }
    (void)Mod::get()->saveData();
    return true;
}

static char const* difficultyFrame(GJGameLevel* level) {
    switch (ratingRank(level)) {
        case 0: return "difficulty_00_btn_001.png";
        case 1: return "difficulty_auto_btn_001.png";
        case 2: return "difficulty_01_btn_001.png"; // easy
        case 3: return "difficulty_02_btn_001.png"; // normal
        case 4:
        case 5: return "difficulty_03_btn_001.png"; // hard
        case 6:
        case 7: return "difficulty_04_btn_001.png"; // harder
        case 8:
        case 9: return "difficulty_05_btn_001.png"; // insane
        case 101: return "difficulty_07_btn2_001.png"; // easy demon
        case 102: return "difficulty_08_btn2_001.png";
        case 104: return "difficulty_09_btn2_001.png";
        case 105: return "difficulty_10_btn2_001.png"; // extreme demon
        default: return "difficulty_06_btn2_001.png"; // hard demon
    }
}

// halaman My List: 3 kolom (nomor | level | Hz), tekan baris untuk membuka level
class MyListLayer : public CCLayer {
protected:
    static constexpr int PER_PAGE = 10;
    static constexpr float WIDTH = 356.f;
    static constexpr float HEIGHT = 220.f;
    static constexpr float ROW = 80.f;

    std::vector<BeatenLevel> m_list;
    geode::ScrollLayer* m_scroll = nullptr;
    CCLabelBMFont* m_counter = nullptr;
    CCLabelBMFont* m_empty = nullptr;
    CCMenuItem* m_prev = nullptr;
    CCMenuItem* m_next = nullptr;
    CCPoint m_listPos;
    CCPoint m_touchStart;
    bool m_dragged = false;
    int m_page = 0;

    void addText(CCNode* parent, std::string const& value, char const* font,
        float x, float y, float anchor, float width, float scale, ccColor3B color = {255, 255, 255}) {
        auto text = CCLabelBMFont::create(value.c_str(), font);
        text->setAnchorPoint({anchor, 0.5f});
        text->limitLabelWidth(width, scale, 0.1f);
        text->setColor(color);
        text->setPosition({x, y});
        parent->addChild(text);
    }

    void addIcon(CCNode* parent, char const* frame, float x, float y, float scale) {
        if (auto icon = CCSprite::createWithSpriteFrameName(frame)) {
            icon->setPosition({x, y});
            icon->setScale(scale);
            parent->addChild(icon);
        }
    }

    CCNode* makeRow(BeatenLevel const& item, int number) {
        GJGameLevel* level = item.level;
        auto color = number % 2 ? ccColor4B{161, 88, 44, 255} : ccColor4B{194, 114, 62, 255};
        auto row = CCLayerColor::create(color, WIDTH, ROW);

        auto line = [row](float x, float y, float width, float height) {
            auto part = CCLayerColor::create({0, 0, 0, 120}, width, height);
            part->setPosition({x, y});
            row->addChild(part);
        };
        line(46.f, 0.f, 1.5f, ROW);   // garis kolom 1 | 2
        line(284.f, 0.f, 1.5f, ROW);  // garis kolom 2 | 3
        line(0.f, 0.f, WIDTH, 1.f);

        // kolom 1: nomor kesulitan
        this->addText(row, fmt::format("#{}", number), "bigFont.fnt",
            23.f, ROW / 2.f, 0.5f, 40.f, 0.55f);

        // kolom 2: info level
        this->addIcon(row, difficultyFrame(level), 69.f, 49.f, 0.7f);
        int stars = level->m_stars.value();
        if (stars > 0) {
            this->addText(row, fmt::format("{}", stars), "bigFont.fnt",
                70.f, 18.f, 1.f, 20.f, 0.35f);
            this->addIcon(row, "GJ_starsIcon_001.png", 78.f, 18.f, 0.6f);
        }

        std::string creator = level->m_creatorName;
        if (creator.empty() && level->m_levelID.value() <= 22) creator = "RobTop";
        std::string song;
        if (level->m_songID > 0) {
            auto info = MusicDownloadManager::sharedState()->getSongInfoObject(level->m_songID);
            song = info ? std::string(info->m_songName) : fmt::format("Song {}", level->m_songID);
        }
        else {
            song = LevelTools::getAudioTitle(level->m_audioTrack);
        }
        static char const* lengths[] = {"Tiny", "Short", "Medium", "Long", "XL", "Plat."};
        int length = std::clamp(level->m_levelLength, 0, 5);

        this->addText(row, std::string(level->m_levelName), "bigFont.fnt",
            94.f, 65.f, 0.f, 184.f, 0.6f);
        this->addText(row, fmt::format("By {}", creator), "goldFont.fnt",
            94.f, 47.f, 0.f, 184.f, 0.55f);
        this->addText(row, song, "bigFont.fnt",
            94.f, 31.f, 0.f, 184.f, 0.35f, {255, 130, 255});
        this->addText(row,
            fmt::format("{}   attempt {}   jump {}", lengths[length], item.attempts, item.jumps),
            "bigFont.fnt", 94.f, 13.f, 0.f, 184.f, 0.3f);

        // kolom 3: total Hz
        this->addText(row, fmt::format("{}Hz", item.hz), "goldFont.fnt",
            320.f, ROW / 2.f, 0.5f, 62.f, 0.75f);
        return row;
    }

    int pageCount() {
        return std::max(1, (static_cast<int>(m_list.size()) + PER_PAGE - 1) / PER_PAGE);
    }

    int rowsOnPage() {
        return std::min(PER_PAGE, static_cast<int>(m_list.size()) - m_page * PER_PAGE);
    }

    void showPage(int page) {
        m_page = std::clamp(page, 0, this->pageCount() - 1);
        auto content = m_scroll->m_contentLayer;
        content->removeAllChildren();

        int first = m_page * PER_PAGE;
        int count = this->rowsOnPage();
        float height = std::max(HEIGHT, ROW * count);
        content->setContentSize({WIDTH, height});
        for (int i = 0; i < count; i++) {
            auto row = this->makeRow(m_list[first + i], first + i + 1);
            row->setPosition({0.f, height - ROW * (i + 1)});
            content->addChild(row);
        }
        m_scroll->scrollToTop();

        // jumlah level yang sudah ditamatkan
        auto counter = fmt::format("Selesai: {}", m_list.size());
        m_counter->setString(counter.c_str());
        m_empty->setVisible(m_list.empty());
        m_prev->setVisible(m_page > 0);
        m_next->setVisible(m_page < this->pageCount() - 1);
    }

    void openLevel(GJGameLevel* level) {
        auto director = CCDirector::get();
        int id = level->m_levelID.value();
        if (id >= 1 && id <= 22) {
            // level resmi: ke halaman pilih level di level tersebut
            director->replaceScene(CCTransitionFade::create(0.5f, LevelSelectLayer::scene(id - 1)));
        }
        else {
            director->pushScene(CCTransitionFade::create(0.5f, LevelInfoLayer::scene(level, false)));
        }
    }

    void goBack() {
        CCDirector::get()->popSceneWithTransition(0.5f, PopTransition::kPopTransitionFade);
    }

    // pilih tempat menyimpan lewat pemilih file HP
    void backup() {
        utils::file::FilePickOptions options;
        options.defaultPath = asp::fs::Path("modmenu-backup.txt");
        geode::async::spawn(
            utils::file::pick(utils::file::PickMode::SaveFile, std::move(options)),
            [](utils::file::PickResult result) {
                if (!result) return notify("Gagal membuka pemilih file");
                auto path = result.unwrap();
                if (!path) return; // dibatalkan
                if (!utils::file::writeString(*path, makeBackup())) {
                    return notify("Gagal menyimpan backup");
                }
                notify("Backup tersimpan");
            }
        );
    }

    void restore() {
        geode::Ref<MyListLayer> self = this;
        geode::async::spawn(
            utils::file::pick(utils::file::PickMode::OpenFile, utils::file::FilePickOptions()),
            [self](utils::file::PickResult result) {
                if (!result) return notify("Gagal membuka pemilih file");
                auto path = result.unwrap();
                if (!path) return; // dibatalkan
                auto text = utils::file::readString(*path);
                if (!text) return notify("Gagal membaca file");
                if (!restoreBackup(text.unwrap())) return notify("Itu bukan file backup mod ini");
                self->m_list = beatenLevels();
                self->showPage(0);
                notify("Data dipulihkan");
            }
        );
    }

    bool insideList(CCPoint const& point) {
        return CCRect{m_listPos.x, m_listPos.y, WIDTH, HEIGHT}.containsPoint(point);
    }

    // sentuhan tidak ditelan supaya daftar tetap bisa digeser
    void registerWithTouchDispatcher() override {
        CCDirector::get()->m_pTouchDispatcher->addTargetedDelegate(this, -200, false);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!this->insideList(touch->getLocation())) return false;
        m_touchStart = touch->getLocation();
        m_dragged = false;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        auto now = touch->getLocation();
        if (std::abs(now.x - m_touchStart.x) > 8.f || std::abs(now.y - m_touchStart.y) > 8.f) {
            m_dragged = true;
        }
    }

    void ccTouchEnded(CCTouch* touch, CCEvent*) override {
        if (m_dragged || !this->insideList(touch->getLocation())) return;
        auto local = m_scroll->m_contentLayer->convertToNodeSpace(touch->getLocation());
        float height = m_scroll->m_contentLayer->getContentSize().height;
        int row = static_cast<int>((height - local.y) / ROW);
        if (row < 0 || row >= this->rowsOnPage()) return;
        this->openLevel(m_list[m_page * PER_PAGE + row].level);
    }

    void keyBackClicked() override {
        this->goBack();
    }

    bool init() override {
        if (!CCLayer::init()) return false;
        auto size = CCDirector::get()->getWinSize();
        m_list = beatenLevels();

        this->addChild(createLayerBG(), -1);

        auto listLayer = GJListLayer::create(nullptr, "My List", {191, 114, 62, 255}, WIDTH, HEIGHT, 0);
        m_listPos = ccp((size.width - WIDTH) / 2.f, (size.height - HEIGHT) / 2.f - 5.f);
        listLayer->setPosition(m_listPos);
        this->addChild(listLayer, 1);

        m_scroll = geode::ScrollLayer::create({WIDTH, HEIGHT});
        m_scroll->setPosition({WIDTH / 2.f, HEIGHT / 2.f});
        listLayer->addChild(m_scroll);

        m_empty = CCLabelBMFont::create("Belum ada level yang diukur", "bigFont.fnt");
        m_empty->limitLabelWidth(320.f, 0.5f, 0.1f);
        m_empty->setPosition({WIDTH / 2.f, HEIGHT / 2.f});
        listLayer->addChild(m_empty, 5);

        m_counter = CCLabelBMFont::create("0", "goldFont.fnt");
        m_counter->setAnchorPoint({1.f, 0.5f});
        m_counter->setPosition({size.width - 7.f, size.height - 10.f});
        m_counter->setScale(0.5f);
        this->addChild(m_counter, 2);

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        this->addChild(menu, 2);

        auto arrow = [menu](char const* frame, bool flip, CCPoint pos, std::function<void()> action) {
            auto sprite = CCSprite::createWithSpriteFrameName(frame);
            sprite->setFlipX(flip);
            auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
            button->setPosition(pos);
            menu->addChild(button);
            return button;
        };
        arrow("GJ_arrow_01_001.png", false, {24.f, size.height - 23.f}, [this] { this->goBack(); });
        m_prev = arrow("GJ_arrow_03_001.png", false, {24.f, size.height / 2.f},
            [this] { this->showPage(m_page - 1); });
        m_next = arrow("GJ_arrow_03_001.png", true, {size.width - 24.f, size.height / 2.f},
            [this] { this->showPage(m_page + 1); });

        // tombol Backup dan Pulihkan di kiri bawah
        auto textButton = [menu](char const* label, float x, std::function<void()> action) {
            auto sprite = ButtonSprite::create(label);
            sprite->setScale(0.55f);
            auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
            button->setPosition({x, 22.f});
            menu->addChild(button);
        };
        textButton("Backup", 40.f, [this] { this->backup(); });
        textButton("Pulihkan", 112.f, [this] { this->restore(); });

        this->showPage(0);
        this->setTouchEnabled(true);
        this->setKeypadEnabled(true);
        return true;
    }

public:
    static CCScene* scene() {
        auto layer = new MyListLayer();
        if (!layer->init()) {
            delete layer;
            return nullptr;
        }
        layer->autorelease();
        auto scene = CCScene::create();
        scene->addChild(layer);
        return scene;
    }
};

// tombol My List di pojok kiri atas menu utama
class $modify(MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto size = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        this->addChild(menu, 10);

        auto sprite = ButtonSprite::create("My List");
        sprite->setScale(0.7f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            if (auto scene = MyListLayer::scene()) {
                CCDirector::get()->pushScene(CCTransitionFade::create(0.5f, scene));
            }
        });
        button->setPosition({50.f, size.height - 30.f});
        menu->addChild(button);
        return true;
    }
};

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

// ===================== PENGATURAN WAVE TRAIL (roda gigi) =====================
class WavePopup : public geode::Popup {
protected:
    bool init() {
        if (!Popup::init(280.f, 180.f)) return false;
        this->setTitle("Wave Trail");
        loadConfig();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(menu);

        auto toggle = CCMenuItemExt::createTogglerWithStandardSprites(
            0.7f, [](CCMenuItemToggler* sender) {
                // nilai dibalik saat callback
                Mod::get()->setSavedValue<bool>("no-pulse", !sender->isToggled());
                loadConfig();
            }
        );
        toggle->toggle(cfg.noPulse);
        toggle->setPosition({70.f, 112.f});
        menu->addChild(toggle);

        auto label = CCLabelBMFont::create("No Wave Pulse", "bigFont.fnt");
        label->setAnchorPoint({0.f, 0.5f});
        label->limitLabelWidth(150.f, 0.5f, 0.1f);
        label->setPosition({90.f, 112.f});
        m_mainLayer->addChild(label);

        auto sizeText = CCLabelBMFont::create("", "bigFont.fnt");
        sizeText->setPosition({140.f, 62.f});
        m_mainLayer->addChild(sizeText);

        auto change = [sizeText](int step) {
            int size = std::clamp(cfg.waveSize + step, 1, 30); // 0.1x - 3.0x
            Mod::get()->setSavedValue<int>("wave-size", size);
            loadConfig();
            auto text = fmt::format("Ukuran: {:.1f}x", size / 10.f);
            sizeText->setString(text.c_str());
            sizeText->limitLabelWidth(130.f, 0.5f, 0.1f);
        };
        change(0);

        auto addArrow = [menu](char const* title, float x, std::function<void()> action) {
            auto sprite = ButtonSprite::create(title);
            sprite->setScale(0.8f);
            auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
            button->setPosition({x, 62.f});
            menu->addChild(button);
        };
        addArrow("<", 45.f, [change] { change(-1); });
        addArrow(">", 235.f, [change] { change(1); });

        auto note = CCLabelBMFont::create("Ukuran berlaku jika Custom Wave Trail aktif", "chatFont.fnt");
        note->limitLabelWidth(250.f, 0.7f, 0.1f);
        note->setPosition({140.f, 26.f});
        m_mainLayer->addChild(note);
        return true;
    }

public:
    static WavePopup* create() {
        auto ret = new WavePopup;
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ===================== PENGATURAN RESPAWN DELAY (roda gigi) =====================
class DelayPopup : public geode::Popup {
protected:
    bool init() {
        if (!Popup::init(280.f, 150.f)) return false;
        this->setTitle("Respawn Delay");

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(menu);

        auto valueText = CCLabelBMFont::create("", "bigFont.fnt");
        valueText->setPosition({140.f, 68.f});
        m_mainLayer->addChild(valueText);

        auto change = [valueText](int step) { // 0 - 3 detik, naik turun 0.05
            double value = Mod::get()->getSettingValue<double>("respawn-delay");
            value = std::clamp(value + step * 0.05, 0.0, 3.0);
            if (step) Mod::get()->setSettingValue<double>("respawn-delay", value);
            auto text = fmt::format("{:.2f} detik", value);
            valueText->setString(text.c_str());
            valueText->limitLabelWidth(130.f, 0.6f, 0.1f);
        };
        change(0);

        auto addArrow = [menu](char const* title, float x, std::function<void()> action) {
            auto sprite = ButtonSprite::create(title);
            sprite->setScale(0.8f);
            auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
            button->setPosition({x, 68.f});
            menu->addChild(button);
        };
        addArrow("<", 45.f, [change] { change(-1); });
        addArrow(">", 235.f, [change] { change(1); });

        auto note = CCLabelBMFont::create("Berlaku jika Atur Respawn Delay aktif", "chatFont.fnt");
        note->limitLabelWidth(250.f, 0.7f, 0.1f);
        note->setPosition({140.f, 28.f});
        m_mainLayer->addChild(note);
        return true;
    }

public:
    static DelayPopup* create() {
        auto ret = new DelayPopup;
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ===================== WARNA FRAME (roda gigi) =====================
class FramePopup : public geode::Popup {
protected:
    CCLayerColor* m_boxes[11] = {};
    CCLabelBMFont* m_names[11] = {};

    void refresh() {
        for (int i = 0; i < 11; i++) {
            auto color = frameColor(i);
            m_boxes[i]->setColor(color);
            m_names[i]->setColor(color);
        }
    }

    void pick(int slot) {
        auto popup = ColorPickPopup::create(frameColor(slot));
        popup->setCallback([this, slot](ccColor4B const& color) {
            int value = (color.r << 16) | (color.g << 8) | color.b;
            Mod::get()->setSavedValue<int>(colorKey(slot), value);
            this->refresh();
        });
        popup->show();
    }

    bool init() {
        if (!Popup::init(320.f, 250.f)) return false;
        this->setTitle("Warna Frame");

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(menu);

        for (int i = 0; i < 11; i++) {
            int slot = i;
            // kolom kiri: 0-5, kolom kanan: 6-10
            float x = i < 6 ? 30.f : 180.f;
            float y = 198.f - 28.f * (i % 6);

            auto name = CCLabelBMFont::create(
                fmt::format("{} frame", frameName(slot)).c_str(), "bigFont.fnt");
            name->setAnchorPoint({0.f, 0.5f});
            name->limitLabelWidth(75.f, 0.45f, 0.1f);
            name->setPosition({x, y});
            m_mainLayer->addChild(name);
            m_names[i] = name;

            // kotak warna, ditekan untuk memilih warna
            auto area = CCNode::create();
            area->setContentSize({34.f, 22.f});
            auto box = CCLayerColor::create({255, 255, 255, 255}, 34.f, 22.f);
            area->addChild(box);
            m_boxes[i] = box;
            auto button = CCMenuItemExt::createSpriteExtra(area, [this, slot](auto) { this->pick(slot); });
            button->setPosition({x + 100.f, y});
            menu->addChild(button);
        }

        auto reset = ButtonSprite::create("Reset");
        reset->setScale(0.7f);
        auto resetButton = CCMenuItemExt::createSpriteExtra(reset, [this](auto) {
            for (int slot = 0; slot <= 10; slot++) {
                Mod::get()->setSavedValue<int>(colorKey(slot), defaultColor(slot));
            }
            this->refresh();
        });
        resetButton->setPosition({160.f, 24.f});
        menu->addChild(resetButton);

        this->refresh();
        return true;
    }

public:
    static FramePopup* create() {
        auto ret = new FramePopup;
        if (ret->init()) {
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
    CCNode* m_windowPage = nullptr;
    CCLabelBMFont* m_windowTab = nullptr;
    CCLabelBMFont* m_playerTab = nullptr;
    CCLabelBMFont* m_botTab = nullptr;
    CCMenuItemToggler* m_cbfToggle = nullptr;
    CCMenuItemToggler* m_recordToggle = nullptr;
    CCMenuItemToggler* m_replayToggle = nullptr;
    geode::TextInput* m_nameInput = nullptr;

    CCMenuItemToggler* addRow(char const* label, bool checked, float x, float y, std::function<void(bool)> change, float width = 128.f) {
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
        text->limitLabelWidth(width, 0.4f, 0.1f);
        text->setPosition({x + 16.f, y});
        m_page->addChild(text);
        return toggle;
    }

    // tombol polos "<" / ">" di dalam kotak FPS
    void addFpsArrow(char const* title, float x, float y, std::function<void()> action) {
        auto area = CCNode::create();
        area->setContentSize({40.f, 28.f});
        auto label = CCLabelBMFont::create(title, "goldFont.fnt");
        label->setScale(0.7f);
        label->setPosition({20.f, 14.f});
        area->addChild(label);
        auto button = CCMenuItemExt::createSpriteExtra(area, [action](auto) { action(); });
        button->setPosition({x, y});
        m_list->addChild(button);
    }

    // kotak "< FPS 120 >"
    void addFpsBox(float x, float y) {
        float width = 156.f, height = 28.f;
        float l = x - width / 2.f, b = y - height / 2.f;
        auto line = [this](float px, float py, float w, float h) {
            auto layer = CCLayerColor::create({0, 255, 0, 255}, w, h); // hijau
            layer->setPosition({px, py});
            m_page->addChild(layer);
        };
        line(l, b, width, 2.f);                // bawah
        line(l, b + height - 2.f, width, 2.f); // atas
        line(l, b, 2.f, height);               // kiri
        line(l + width - 2.f, b, 2.f, height); // kanan

        auto text = CCLabelBMFont::create("", "goldFont.fnt");
        text->setPosition({x, y});
        m_page->addChild(text);
        auto change = [text](int step) { // 30 - 120, naik turun 5
            int value = std::clamp(fpsValue() + step * 5, 30, 120);
            if (step) Mod::get()->setSavedValue<int>("fps", value);
            auto label = fmt::format("FPS {}", value);
            text->setString(label.c_str());
            text->limitLabelWidth(90.f, 0.7f, 0.1f);
        };
        change(0);
        this->addFpsArrow("<", l + 18.f, y, [change] { change(-1); });
        this->addFpsArrow(">", l + width - 18.f, y, [change] { change(1); });
    }

    // tombol roda gigi di ujung kanan baris
    void addGear(float y, std::function<void()> action) {
        auto gear = CCSprite::createWithSpriteFrameName("GJ_optionsBtn_001.png");
        if (!gear) return;
        gear->setScale(20.f / gear->getContentSize().width);
        auto button = CCMenuItemExt::createSpriteExtra(gear, [action](auto) { action(); });
        button->setPosition({431.f, y});
        m_list->addChild(button);
    }

    void addSaved(char const* label, char const* key, float x, float y) {
        this->addRow(label, saved(key), x, y, [key](bool value) {
            Mod::get()->setSavedValue<bool>(key, value);
            loadConfig();
        });
    }

    void addLine(float x, float y, float width, float height) {
        auto line = CCLayerColor::create({255, 255, 255, 255}, width, height);
        line->setPosition({x, y});
        m_mainLayer->addChild(line);
    }

    // kotak besar, 3 kotak kategori di kiri, fitur di kanan
    void addFrame() {
        this->addLine(11.f, 11.f, 438.f, 4.f);   // bawah
        this->addLine(11.f, 249.f, 438.f, 4.f);  // atas
        this->addLine(11.f, 11.f, 4.f, 242.f);   // kiri
        this->addLine(445.f, 11.f, 4.f, 242.f);  // kanan
        this->addLine(116.f, 11.f, 4.f, 242.f);  // pemisah
        this->addLine(11.f, 170.f, 109.f, 4.f);
        this->addLine(11.f, 90.f, 109.f, 4.f);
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
        m_windowPage->setVisible(page == 2);
        m_windowTab->setOpacity(page == 2 ? 255 : 110);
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

    static void resumeGame() {
        auto scene = CCDirector::get()->getRunningScene();
        if (auto pause = scene->getChildByType<PauseLayer>(0)) return pause->onResume(nullptr);
        // dibuka dari layar Level Complete: tekan ulang level
        auto play = PlayLayer::get();
        if (!play) return;
        auto end = play->getChildByType<EndLevelLayer>(0);
        if (!end) end = scene->getChildByType<EndLevelLayer>(0);
        if (end) end->onReplay(nullptr);
    }

    // Record di level biasa: tutup menu, masuk Practice Mode, mulai dari awal
    static void startPracticeRecord() {
        auto play = PlayLayer::get();
        if (!play) return;
        resumeGame();
        play->togglePracticeMode(true);
        play->resetLevelFromStart();
        notify("Merekam di Practice Mode");
    }

    void setMode(BotMode mode, bool hint = true) {
        stopMeasure();
        bot.mode = mode;
        bot.next = 0;
        if (mode == BotMode::Off) return;

        // CBF tidak cocok dengan bot, jadi dimatikan
        if (auto mod = cbfMod()) {
            mod->setSettingValue<bool>("soft-toggle", true);
            m_cbfToggle->toggle(false);
        }
        if (hint) notify("Tekan Restart untuk mulai dari awal");
    }

    void addSmallButton(char const* title, float x, float y, std::function<void()> action) {
        auto sprite = ButtonSprite::create(title);
        sprite->setScale(0.7f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [action](auto) { action(); });
        button->setPosition({x, y});
        m_list->addChild(button);
    }

    void pageText(std::string const& value, float y, float scale) {
        auto text = CCLabelBMFont::create(value.c_str(), "bigFont.fnt");
        text->limitLabelWidth(300.f, scale, 0.1f);
        text->setPosition({282.f, y});
        m_page->addChild(text);
    }

    void startMeasure() {
        auto play = PlayLayer::get();
        if (!play) return notify("Buka dan mainkan level dulu (bukan editor)");
        if (fw.active) return notify("Sedang mengukur");
        if (bot.inputs.empty()) return notify("Rekam atau Load Macro dulu");
        if (play->m_isPracticeMode || play->m_startPosObject) {
            return notify("Matikan Practice Mode dan start pos dulu");
        }

        fw.original = bot.inputs;
        fw.presses.clear();
        bool hasPress = false;
        for (size_t i = 0; i < fw.original.size(); i++) {
            fw.presses.push_back(i);
            hasPress = hasPress || fw.original[i].down;
        }
        if (!hasPress) return notify("Macro tidak punya klik");
        fw.modes.assign(fw.original.size(), -1);
        fw.step = 2;
        fw.singles = fw.doubles = 0;
        fw.result.assign(fw.presses.size(), 0);

        this->setMode(BotMode::Replay, false);
        m_recordToggle->toggle(false);
        m_replayToggle->toggle(true);
        bot.stepper = false;
        fw.active = true;
        fw.fresh = true;
        fw.died = false;
        fw.done = false;
        fw.click = 0;
        beginClick(); // langsung ukur klik pertama
        // tutup menu dan lanjutkan game sendiri
        geode::queueInMainThread([menu = Ref<ModMenu>(this)] {
            menu->onClose(nullptr);
            ModMenu::resumeGame();
        });
    }

    void buildWindowPage() {
        this->startPage(m_windowPage);
        loadWindows();

        this->pageText("Frame Window", 228.f, 0.55f);

        // "Frame" + roda gigi: mengatur warna (tanpa centang)
        auto area = CCNode::create();
        area->setContentSize({120.f, 26.f});
        auto name = CCLabelBMFont::create("Frame", "bigFont.fnt");
        name->setScale(0.5f);
        name->setPosition({45.f, 13.f});
        area->addChild(name);
        if (auto gear = CCSprite::createWithSpriteFrameName("GJ_optionsBtn_001.png")) {
            gear->setScale(22.f / gear->getContentSize().width);
            gear->setPosition({100.f, 13.f});
            area->addChild(gear);
        }
        auto frameButton = CCMenuItemExt::createSpriteExtra(area, [](auto) {
            FramePopup::create()->show();
        });
        frameButton->setPosition({282.f, 200.f});
        m_list->addChild(frameButton);

        this->addRow("Tampilkan Penghitung",
            Mod::get()->getSavedValue<bool>("window-show", true), 190.f, 172.f,
            [](bool value) { Mod::get()->setSavedValue<bool>("window-show", value); },
            200.f);

        size_t clicks = 0;
        for (auto const& input : bot.inputs) clicks += input.down ? 1 : 0;
        this->pageText(fmt::format("Macro: {} ({} klik)", bot.name, clicks), 142.f, 0.45f);
        this->pageText(fw.data.empty() ? "Belum diukur" : "Sudah diukur", 118.f, 0.45f);

        this->addSmallButton("Ukur", 222.f, 80.f, [this] { this->startMeasure(); });
        this->addSmallButton("Stop", 342.f, 80.f, [] {
            if (!fw.active) return notify("Tidak sedang mengukur");
            stopMeasure();
            notify("Pengukuran dihentikan");
        });
        this->pageText("Lama. Muat macro lewat Replay Bot", 36.f, 0.35f);
    }

    void buildBotPage() {
        this->startPage(m_botPage);

        m_recordToggle = this->addRow("Record", bot.mode == BotMode::Record, 150.f, 222.f, [this](bool value) {
            if (value) {
                bot.inputs.clear();
                m_replayToggle->toggle(false);
            }
            bool practice = value && PlayLayer::get();
            this->setMode(value ? BotMode::Record : BotMode::Off, !practice);
            if (!practice) return;
            // dijalankan setelah sentuhan tombol selesai, baru menu ditutup
            geode::queueInMainThread([menu = Ref<ModMenu>(this)] {
                menu->onClose(nullptr);
                ModMenu::startPracticeRecord();
            });
        });
        m_replayToggle = this->addRow("Replay", bot.mode == BotMode::Replay, 300.f, 222.f, [this](bool value) {
            if (value) m_recordToggle->toggle(false);
            this->setMode(value ? BotMode::Replay : BotMode::Off);
        });

        m_nameInput = geode::TextInput::create(220.f, "Nama macro");
        m_nameInput->setCommonFilter(geode::CommonFilter::Alphanumeric);
        m_nameInput->setString(bot.name);
        m_nameInput->setCallback([](std::string const& value) { bot.name = value; });
        m_nameInput->setPosition({282.f, 180.f});
        m_botPage->addChild(m_nameInput);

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
        m_windowTab = this->addTab(tabs, "Window", 51.f, 2);

        this->startPage(m_playerPage);
        float left = 137.f, right = 297.f, top = 232.f, gap = 32.f;
        this->addFpsBox(203.f, top); // kiri atas

        auto cbf = cbfMod();
        m_cbfToggle = this->addRow(
            cbf ? "Click Between Frames" : "CBF (belum terpasang)",
            cbf && !cbf->getSettingValue<bool>("soft-toggle"),
            right, top,
            [](bool value) {
                if (auto mod = cbfMod()) mod->setSettingValue<bool>("soft-toggle", !value);
                else FLAlertLayer::create("CBF", "Pasang dulu mod Click Between Frames.", "OK")->show();
            }
        );
        // garis di bawah FPS dan Click Between Frames (hanya halaman Global)
        auto divider = CCLayerColor::create({255, 255, 255, 255}, 327.f, 4.f);
        divider->setPosition({119.f, 212.f});
        m_page->addChild(divider);
        top -= 4.f; // fitur di bawah garis turun sedikit

        this->addSaved("Transisi 0", "no-transition", left, top - gap);
        this->addSaved("No Object Glow", "no-glow", left, top - gap * 2);
        this->addSaved("Trail Ship & Wave Saja", "no-trail", left, top - gap * 3);

        // label dipersempit supaya muat tombol roda gigi
        this->addRow("Custom Wave Trail", cfg.customWave, right, top - gap, [](bool value) {
            Mod::get()->setSavedValue<bool>("custom-wave", value);
            loadConfig();
        }, 100.f);
        this->addGear(top - gap, [] {
            if (auto popup = WavePopup::create()) popup->show();
        });
        this->addSaved("No Death Effect", "no-death", right, top - gap * 2);
        this->addSaved("No Respawn Flash", "no-flash", right, top - gap * 3);
        this->addRow("Atur Respawn Delay", cfg.customDelay, right, top - gap * 4, [](bool value) {
            Mod::get()->setSavedValue<bool>("custom-delay", value);
            loadConfig();
        }, 100.f);
        this->addGear(top - gap * 4, [] {
            if (auto popup = DelayPopup::create()) popup->show();
        });
        this->addSaved("No Orb Pulse", "no-orb-pulse", left, top - gap * 4);
        this->addSaved("No Particle", "no-particle", left, top - gap * 5);

        // sama dengan Low Detail Mode di menu Support
        this->addRow("Low Detail Mode", GameManager::sharedState()->m_performanceMode, right, top - gap * 5, [](bool value) {
            GameManager::sharedState()->m_performanceMode = value;
            notify("Keluar lalu masuk level lagi");
        });

        this->buildBotPage();
        this->buildWindowPage();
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

// tombol Mod di layar Level Complete
class $modify(EndLevelLayer) {
    void customSetup() {
        EndLevelLayer::customSetup();
        auto size = CCDirector::get()->getWinSize();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        m_mainLayer->addChild(menu, 100);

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
        handleTouchPriority(this); // supaya tombolnya bisa ditekan
    }
};

// Trail panjang butuh tempat untuk titik 2x lebih banyak
static bool growStreak(CCMotionStreak* streak) {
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

// ===================== GAMEPLAY =====================
class $modify(MyPlayLayer, PlayLayer) {
    struct Fields {
        bool hidTrail = false;
        bool botUsed = false; // attempt ini memakai replay atau frame stepper
        CCMenu* stepMenu = nullptr;   // tombol < dan > di layar
        bool audioPaused = false;
        CCMenuItemSpriteExtra* forward = nullptr; // tombol >
        float holdTime = 0.f;   // lama tombol > ditahan
        float holdSteps = 0.f;  // frame yang menunggu dijalankan
        bool held = false;
        // keadaan game sebelum tiap langkah, dipakai untuk mundur
        std::vector<std::pair<unsigned int, Ref<CheckpointObject>>> history;

        std::unordered_map<CCMotionStreak*, float> fades; // kecepatan pudar asli
        CCLayerColor* black = nullptr;       // layar hitam saat mengukur
        CCLabelBMFont* progress = nullptr;   // "Mengukur input" di tengah
        CCLabelBMFont* rows[11] = {};        // satu baris per frame window
        CCLabelBMFont* rate = nullptr;       // ms dan Hz klik terakhir
        Ref<CCNode> marks;                   // lingkaran di tempat klik
        bool hidLevel = false;               // level disembunyikan saat mengukur
        Ref<CheckpointObject> anchor;        // titik ulang pengukuran
        unsigned int anchorFrame = 0;
    };

    // ulang dari titik ulang (tanpa mengulang seluruh level)
    void loadAnchor() {
        auto fields = m_fields.self();
        bool practice = m_isPracticeMode;
        m_isPracticeMode = true; // checkpoint hanya dipakai di practice mode
        this->storeCheckpoint(fields->anchor);
        bot.rewinding = true;
        this->resetLevel();
        bot.rewinding = false;
        this->removeCheckpoint(false);
        m_isPracticeMode = practice;
        m_gameState.m_currentProgress = fields->anchorFrame;
        seekMacro(this, fields->anchorFrame, false);
        bot.restoreHeld = true; // tekan lagi tombol yang sedang ditahan
    }

    // titik ulang harus lebih awal dari geseran klik paling cepat
    bool anchorFits() {
        auto fields = m_fields.self();
        return fields->anchor && fields->anchorFrame + tu(MAX_TICKS + 4) <= pressFrame();
    }

    void gotoStage(Measure::Stage stage) {
        fw.stage = stage;
        if (!buildTest() && stage == Measure::Test) return nextTest(false);
        fw.restart = true;
    }

    // jalankan percobaan pengukuran
    void updateMeasure() {
        if (!fw.active) return;
        auto fields = m_fields.self();
        if (fw.restart) {
            fw.restart = false;
            fw.died = false;
            if (fw.fresh) {
                fw.fresh = false;
                fields->anchor = nullptr;
            }
            if (!fw.fromStart && this->anchorFits()) {
                this->loadAnchor();
            }
            else this->resetLevel();
            return;
        }

        unsigned int frame = m_gameState.m_currentProgress;
        bool finished = this->getCurrentPercent() >= 97.f;

        if (fw.stage == Measure::Prepare) {
            if (fw.died) { // coba lagi dari awal, kalau tetap mati berhenti
                if (fields->anchor) {
                    fields->anchor = nullptr;
                    fw.restart = true;
                }
                else this->macroDied();
                return;
            }
            // simpan titik ulang 84-180 tick sebelum klik
            if (frame + tu(180) < pressFrame() && !finished) return;
            bool recent = this->anchorFits() && fields->anchorFrame + tu(180) >= pressFrame();
            if (!recent && frame + tu(MAX_TICKS + 4) <= pressFrame() && frame > tu(30)) {
                if (auto checkpoint = this->createStepCheckpoint()) {
                    fields->anchor = checkpoint;
                    fields->anchorFrame = frame;
                }
            }
            if (this->anchorFits()) this->gotoStage(Measure::Verify);
            else { // klik terlalu dekat awal level
                fw.fromStart = true;
                this->gotoStage(Measure::Verify);
            }
            return;
        }

        // mati sesudah target tetap lolos (10x: banyak tick per gambar)
        bool passed = fw.died ? fw.diedAt >= fw.target : (frame >= fw.target || finished);
        if (!passed && !fw.died) return;

        if (fw.stage == Measure::Verify) {
            if (passed) {
                size_t p = fw.presses[fw.click];
                int mode = std::max(fw.modes[p], 0);
                fw.steer = mode & 1;
                if (!fw.original[p].down && !mode) return nextClick(0);
                return this->gotoStage(Measure::Test);
            }
            if (fw.fromStart) return this->macroDied();
            // titik ulang tidak akurat: cek lagi dari awal level
            fields->anchor = nullptr;
            fw.fromStart = true;
            return this->gotoStage(Measure::Verify);
        }
        // tahap 2: lewat klik berikutnya tapi mati -> geser klik berikutnya
        // wave/ship/swing: coba juga kalau mati menjelang belokan berikutnya
        bool tryFix = fw.fix > 0 || (fw.nextAt && (fw.steer
            ? fw.diedAt + tu(8) >= fw.nextAt
            : fw.diedAt >= fw.nextAt));
        if (!passed && tryFix) {
            while (fw.fix < FIX_COUNT) {
                fw.fix++;
                if (!buildTest()) continue;
                fw.restart = true;
                return;
            }
        }
        fw.fix = 0;
        nextTest(passed);
    }

    // macro asli mati: hasilnya tidak bisa dipercaya, berhenti
    void macroDied() {
        auto percent = static_cast<int>(this->getCurrentPercent());
        stopMeasure();
        notify(fmt::format("Macro mati di {}%, rekam ulang", percent));
    }

    CheckpointObject* createStepCheckpoint() {
        bool practice = m_isPracticeMode;
        m_isPracticeMode = true;
        auto checkpoint = this->createCheckpoint();
        m_isPracticeMode = practice;
        return checkpoint;
    }

    void updateWindowText() {
        auto fields = m_fields.self();
        bool show = !fw.active && bot.mode == BotMode::Replay && !fw.data.empty() &&
            Mod::get()->getSavedValue<bool>("window-show", true);
        for (auto row : fields->rows) {
            if (row) row->setVisible(false);
        }
        if (fields->rate) fields->rate->setVisible(false);
        if (fields->marks) fields->marks->setVisible(show);
        if (!show || !m_uiLayer) return;

        {
            int passed[11] = {};
            int total[11] = {};
            for (auto const& [frame, window] : fw.data) {
                int slot = slotOf(window);
                if (slot < 0) continue;
                total[slot]++;
                if (frame <= m_gameState.m_currentProgress) passed[slot]++;
            }
            auto size = CCDirector::get()->getWinSize();
            float y = size.height - 40.f;
            // ukuran 2x; dikecilkan kalau barisnya tidak muat di layar
            int count = 0;
            for (int i = 0; i <= 10; i++) count += total[i] ? 1 : 0;
            float needed = count * 24.f + 50.f; // baris angka + ms/Hz
            float fit = std::min(1.f, (y - 6.f) / needed);
            float scale = 0.7f * fit;
            for (int i = 0; i <= 10; i++) {
                if (!total[i]) continue;
                auto& row = fields->rows[i];
                if (!row) {
                    row = CCLabelBMFont::create("", "bigFont.fnt");
                    row->setAnchorPoint({0.f, 1.f});
                    m_uiLayer->addChild(row, 100);
                }
                auto line = fmt::format("{}: {}", frameName(i), passed[i]);
                row->setScale(scale);
                row->setString(line.c_str());
                row->setColor(frameColor(i));
                row->setPosition({8.f, y});
                row->setVisible(true);
                y -= 24.f * fit;
            }

            // di bawah daftar: ketelitian yang dibutuhkan klik terakhir
            int last = 0; // lebar (tick) klik terakhir, 0 = belum ada
            for (auto const& [frame, ticks] : fw.data) {
                if (frame <= m_gameState.m_currentProgress && slotOf(ticks) >= 0) last = ticks;
            }
            if (last) {
                if (!fields->rate) {
                    auto label = CCLabelBMFont::create("", "bigFont.fnt");
                    label->setAnchorPoint({0.f, 1.f});
                    label->setColor(ccc3(220, 220, 220));
                    m_uiLayer->addChild(label, 100);
                    fields->rate = label;
                }
                double seconds = last / 240.0;
                auto line = fmt::format("{:.2f}ms\n{}Hz", seconds * 1000.0, 240 / last);
                fields->rate->setScale(scale);
                fields->rate->setString(line.c_str());
                fields->rate->setPosition({8.f, y - 2.f});
                fields->rate->setVisible(true);
            }
        }
    }

    // saat mengukur seluruh layar hitam, hanya ada tulisan di tengah
    void updateBlackScreen() {
        auto fields = m_fields.self();
        if (!fw.active) {
            if (fields->black) fields->black->setVisible(false);
            return;
        }
        if (!fields->black) {
            auto size = CCDirector::get()->getWinSize();
            auto black = CCLayerColor::create({0, 0, 0, 255}, size.width, size.height);
            this->addChild(black, 10000);
            auto label = CCLabelBMFont::create("", "bigFont.fnt");
            label->setPosition({size.width / 2.f, size.height / 2.f});
            black->addChild(label);
            fields->black = black;
            fields->progress = label;
        }
        fields->black->setVisible(true);
        auto text = fmt::format("Mengukur input {}/{}", fw.click + 1, fw.presses.size());
        fields->progress->setString(text.c_str());
        fields->progress->setScale(0.6f);
    }

    void clearMarks() {
        auto fields = m_fields.self();
        if (fields->marks) fields->marks->removeAllChildren();
    }

    // lingkaran berwarna + angka di posisi pemain saat replay menekan klik
    void addMark(size_t index, unsigned int frame, bool player1) {
        if (fw.active || fw.data.empty()) return;
        if (!Mod::get()->getSavedValue<bool>("window-show", true)) return;
        auto player = player1 ? m_player1 : m_player2;
        if (index >= fw.data.size() || fw.data[index].first != frame) return;
        int ticks = fw.data[index].second;
        int slot = slotOf(ticks);
        if (!player || slot < 0 || !m_objectLayer) return;

        auto fields = m_fields.self();
        if (!fields->marks) {
            auto node = CCNode::create();
            m_objectLayer->addChild(node, 1000);
            fields->marks = node;
        }

        auto color = frameColor(slot);
        auto position = player->m_position;

        // cincin digambar dari 24 garis pendek
        auto ring = CCDrawNode::create();
        auto fill = ccc4f(color.r / 255.f, color.g / 255.f, color.b / 255.f, 1.f);
        constexpr int parts = 24;
        constexpr float radius = 11.f;
        for (int i = 0; i < parts; i++) {
            float a = 6.2831853f * i / parts;
            float b = 6.2831853f * (i + 1) / parts;
            ring->drawSegment(
                ccp(radius * std::cos(a), radius * std::sin(a)),
                ccp(radius * std::cos(b), radius * std::sin(b)),
                1.5f, fill);
        }
        ring->setPosition(position);
        fields->marks->addChild(ring);

        // angka bulat (koma dibuang), sama dengan barisnya
        auto value = fmt::format("{}", slot);
        auto number = CCLabelBMFont::create(value.c_str(), "bigFont.fnt");
        number->setAnchorPoint({1.f, 0.5f});
        number->setScale(0.45f);
        number->setColor(color);
        number->setPosition({position.x - radius - 4.f, position.y});
        fields->marks->addChild(number);
    }

    void setTrail(PlayerObject* player, bool visible) {
        if (!player) return;
        if (player->m_regularTrail) player->m_regularTrail->setVisible(visible);
        if (player->m_shipStreak) player->m_shipStreak->setVisible(visible);
    }

    void setLength(CCMotionStreak* streak, bool doubled) {
        if (!streak) return;
        auto& fades = m_fields->fades;
        auto found = fades.find(streak);
        if (doubled) {
            if (found == fades.end()) {
                if (!growStreak(streak)) return;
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

        this->updateWindowText();
        this->updateMeasure();
        this->updateLevelVisible();
        this->updateBlackScreen();

        if (fw.done) {
            fw.done = false;
            geode::queueInMainThread([] { // ulang level sendiri
                if (auto play = PlayLayer::get()) play->resetLevel();
            });
        }
    }

    // level tidak digambar saat mengukur supaya lebih cepat
    void updateLevelVisible() {
        if (!m_objectLayer) return;
        if (fw.active) {
            m_objectLayer->setVisible(false);
            m_fields->hidLevel = true;
        }
        else if (m_fields->hidLevel) {
            m_objectLayer->setVisible(true);
            m_fields->hidLevel = false;
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        // safe mode: hasil replay tidak disimpan sebagai rekor
        bool testMode = m_isTestMode;
        if (m_fields->botUsed) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = testMode;

        if (!player || !player->m_isDead) return;

        // saat mengukur, level diulang oleh pengukur, bukan respawn otomatis
        if (fw.active) {
            if (!fw.died) fw.diedAt = m_gameState.m_currentProgress;
            fw.died = true;
            this->stopActionByTag(16);
            return;
        }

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
        if (!fw.active && bot.mode == BotMode::Replay) loadWindows();
        this->clearMarks();
        seekMacro(this, frame, m_startPosObject != nullptr);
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
    // trail ship & wave saat playtest, memakai trail asli milik game
    struct Fields {
        CCPoint last[2];                  // posisi frame sebelumnya
        float slope[2] = { 0.f, 0.f };    // arah gerak wave sebelumnya
        bool wave[2] = { false, false };  // sedang jadi wave?
        bool ship[2] = { false, false };  // sedang jadi ship?
        std::unordered_map<CCMotionStreak*, float> fades; // kecepatan pudar asli
    };

    // hapus semua trail milik satu pemain
    static void removeTrail(PlayerObject* player) {
        if (!player) return;
        if (auto trail = player->m_waveTrail) {
            if (trail->m_pointArray) trail->m_pointArray->removeAllObjects();
            trail->clear();
        }
        for (auto streak : { player->m_regularTrail, player->m_shipStreak }) {
            if (!streak) continue;
            streak->stopStroke();
            streak->reset();
        }
    }

    void clearTrail() {
        auto fields = m_fields.self();
        for (auto player : { m_player1, m_player2 }) removeTrail(player);
        fields->wave[0] = fields->wave[1] = false;
        fields->ship[0] = fields->ship[1] = false;
    }

    void updateWave(PlayerObject* player, int index, float dt) {
        auto fields = m_fields.self();
        auto trail = player->m_waveTrail;
        if (!trail || !trail->m_pointArray) return;
        CCPoint point = player->getPosition();

        if (!fields->wave[index]) { // baru jadi wave: mulai trail baru
            trail->m_pointArray->removeAllObjects();
            trail->addPoint(point);
            fields->slope[index] = 0.f;
            fields->wave[index] = true;
        }
        else {
            CCPoint last = fields->last[index];
            float dx = point.x - last.x, dy = point.y - last.y;
            if (std::abs(dx) > 0.01f) {
                float slope = dy / dx;
                if (std::abs(slope - fields->slope[index]) > 0.1f) { // wave berbelok
                    auto array = trail->m_pointArray;
                    auto node = array->count()
                        ? static_cast<PointNode*>(array->lastObject()) : nullptr;
                    // lewati kalau game sudah menambah titik di sini
                    if (!node || ccpDistance(node->m_point, last) > 6.f) trail->addPoint(last);
                    fields->slope[index] = slope;
                }
            }
        }

        if (!trail->getParent()) m_objectLayer->addChild(trail);
        trail->setVisible(true);
        trail->m_drawStreak = true;
        trail->m_currentPoint = point;
        trail->updateStroke(dt);
    }

    // trail ship 2x lebih panjang: titik 2x lebih banyak, pudar 2x lebih lambat
    void doubleLength(CCMotionStreak* streak) {
        if (!streak) return;
        auto& fades = m_fields->fades;
        auto found = fades.find(streak);
        if (found == fades.end()) {
            if (!growStreak(streak)) return;
            found = fades.emplace(streak, streak->m_fFadeDelta).first;
        }
        streak->m_fFadeDelta = found->second * 0.5f;
    }

    void updateShip(PlayerObject* player, int index) {
        auto fields = m_fields.self();
        auto trail = player->m_regularTrail;
        if (!trail) return;

        float size = player->m_vehicleSize;
        CCPoint point = player->getPosition();
        point.x -= 10.f * size; // bagian belakang ship
        point.y += (player->m_isUpsideDown ? 3.f : -3.f) * size;

        if (!trail->getParent()) m_objectLayer->addChild(trail);
        if (!fields->ship[index]) { // baru jadi ship: nyalakan trail
            trail->setPosition(point);
            trail->reset();
            player->activateStreak();
            trail->resumeStroke();
            fields->ship[index] = true;
        }
        this->doubleLength(trail);
        this->doubleLength(player->m_shipStreak);
        trail->setVisible(true);
        trail->setPosition(point);
        if (auto extra = player->m_shipStreak) extra->setPosition(point);
    }

    void updatePlayerTrail(PlayerObject* player, int index, float dt) {
        auto fields = m_fields.self();
        if (!player || player->m_isDead) return;

        if (player->m_isDart) this->updateWave(player, index, dt);
        else fields->wave[index] = false; // sisa trail wave dibiarkan

        if (player->m_isShip) this->updateShip(player, index);
        else if (fields->ship[index]) {
            fields->ship[index] = false;
            if (player->m_regularTrail) player->m_regularTrail->stopStroke();
            if (player->m_shipStreak) player->m_shipStreak->stopStroke();
        }
        fields->last[index] = player->getPosition();
    }

    void postUpdate(float dt) {
        LevelEditorLayer::postUpdate(dt);
        if (m_playbackMode != PlaybackMode::Playing || !m_objectLayer) return;
        this->updatePlayerTrail(m_player1, 0, dt);
        if (m_gameState.m_isDualMode) this->updatePlayerTrail(m_player2, 1, dt);
    }

    // playtest berhenti: trail hilang
    void onStopPlaytest() {
        LevelEditorLayer::onStopPlaytest();
        this->clearTrail();
    }

    void onPlaytest() {
        // melanjutkan dari pause tidak menghapus trail
        if (m_playbackMode == PlaybackMode::Not) this->clearTrail();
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
        // lihat kenaikan angka antar tick; kalau sering naik 1, berarti 1 tick = 1
        if (fw.active && fw.step == 2) {
            static unsigned int last = 0;
            if (bot.tick == last + 2) fw.doubles++;
            else if (bot.tick == last + 1) fw.singles++;
            if (fw.singles >= 10 && fw.singles > fw.doubles) fw.step = 1;
            last = bot.tick;
        }
        if (bot.mode == BotMode::Replay) {
            if (auto play = PlayLayer::get()) static_cast<MyPlayLayer*>(play)->markBotUsed();
            auto const& inputs = bot.inputs;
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
                size_t index = bot.next;
                auto input = inputs[bot.next++];
                // saat mengukur (macro asli), catat mode pemain di input ini
                if (fw.active && fw.stage != Measure::Test && index < fw.modes.size()) {
                    if (auto player = input.player1 ? m_player1 : m_player2) {
                        bool steer = player->m_isShip || player->m_isDart || player->m_isSwing;
                        fw.modes[index] = steer ? 1 : (player->m_isRobot ? 2 : 0);
                    }
                }
                bot.injecting = true;
                this->handleButton(input.down, input.button, input.player1);
                bot.injecting = false;
                auto play = PlayLayer::get();
                if (play && static_cast<GJBaseGameLayer*>(play) == this) {
                    static_cast<MyPlayLayer*>(play)->addMark(index, input.frame, input.player1);
                }
            }
        }

        bot.inCommands = true;
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        bot.inCommands = false;
    }
};

// No Particle: semua partikel tidak digambar (level, semua ikon, menu)
class $modify(CCParticleSystemQuad) {
    void draw() {
        if (cfg.noParticle) return;
        CCParticleSystemQuad::draw();
    }
};

class $modify(CCParticleBatchNode) {
    void draw() {
        if (cfg.noParticle) return;
        CCParticleBatchNode::draw();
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
        // ukuran custom hanya untuk gambar ini, lalu nilai asli dikembalikan
        float original = m_pulseSize;
        if (cfg.customWave) m_pulseSize *= cfg.waveSize / 10.f;
        HardStreak::updateStroke(dt);
        m_pulseSize = original;
    }
};

class $modify(CCTransitionScene) {
    bool initWithDuration(float duration, CCScene* scene) {
        if (cfg.noTransition) duration = 0.f;
        return CCTransitionScene::initWithDuration(duration, scene);
    }
};

// ===================== FPS =====================
// selalu aktif: beri jeda sebelum tiap gambar supaya FPS sesuai angka
class $modify(CCDirector) {
    void drawScene() {
        using clock = std::chrono::steady_clock;
        static auto next = clock::now();

        auto frame = std::chrono::duration_cast<clock::duration>(
            std::chrono::duration<double>(1.0 / fpsValue())
        );
        next += frame;
        auto now = clock::now();
        // kalau tertinggal jauh (misalnya habis loading), mulai hitung ulang
        if (next < now || next > now + frame) next = now;
        std::this_thread::sleep_until(next);

        CCDirector::drawScene();
    }
};

// ===================== SPEED HACK =====================
class $modify(CCScheduler) {
    void update(float dt) {
        // hanya saat bermain / playtest; menu, pause, dan frame stepper tetap normal
        auto play = PlayLayer::get();
        auto editor = LevelEditorLayer::get();
        bool playing = play && !play->m_isPaused && !bot.stepper;
        bool testing = editor && editor->m_playbackMode == PlaybackMode::Playing;
        float speed = 1.f;
        if ((playing || testing) && bot.speedOn) speed = bot.speed / 10.f;
        if (!play) stopMeasure(); // keluar dari level = batal
        if (fw.active && playing) speed = 30.f; // pengukuran dipercepat

        // musik ikut dipercepat / diperlambat
        static float pitch = 1.f;
        if (speed != pitch) {
            if (auto music = FMODAudioEngine::get()->m_backgroundMusicChannel) {
                music->setPitch(speed);
            }
            pitch = speed;
        }

        // saat mengukur semua suara game dimatikan, lalu dikembalikan
        static bool muted = false;
        if (fw.active != muted) {
            auto system = FMODAudioEngine::get()->m_system;
            FMOD::ChannelGroup* master = nullptr;
            if (system && system->getMasterChannelGroup(&master) == FMOD_OK && master) {
                master->setMute(fw.active);
                muted = fw.active;
            }
        }

        // safe mode: rekor tidak disimpan
        if (play && speed != 1.f) static_cast<MyPlayLayer*>(play)->markBotUsed();
        CCScheduler::update(dt * speed);
    }
};
