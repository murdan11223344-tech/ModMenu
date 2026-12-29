#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/binding/RingObject.hpp>
#include <Geode/modify/CCTransitionScene.hpp>
#include <Geode/modify/CCDirector.hpp>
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

// ===================== MENU =====================
class ModMenu : public geode::Popup {
protected:
    CCMenu* m_list = nullptr;

    void addRow(char const* label, bool checked, float x, float y, std::function<void(bool)> change) {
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
        m_mainLayer->addChild(text);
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

        auto name = CCLabelBMFont::create("Player", "goldFont.fnt");
        name->setScale(0.7f);
        name->setPosition({65.f, 212.f});
        m_mainLayer->addChild(name);
    }

    bool init() {
        if (!Popup::init(460.f, 290.f)) return false;
        this->setTitle("Mod Menu");
        this->addFrame();

        m_list = CCMenu::create();
        m_list->setPosition({0.f, 0.f});
        m_mainLayer->addChild(m_list);

        float left = 137.f, right = 297.f, top = 232.f, gap = 32.f;

        auto cbf = cbfMod();
        this->addRow(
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
        PlayLayer::destroyPlayer(player, object);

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
