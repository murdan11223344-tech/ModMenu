#include <Geode/Geode.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/CCTransitionScene.hpp>
#include <Geode/modify/CCDrawNode.hpp>

using namespace geode::prelude;

// Pengaturan disimpan di memori supaya tidak dibaca ulang tiap frame
static struct Config {
    bool noTransition, noGlow, hitbox, noTrail, noPulse, noDeath, noFlash, deathHitbox, customDelay;
} cfg;

static ccColor3B colorSolid, colorHazard, colorObject, colorPlayer;

static bool saved(char const* key) {
    return Mod::get()->getSavedValue<bool>(key, false);
}

static void loadConfig() {
    cfg = {
        saved("no-transition"), saved("no-glow"), saved("hitbox"), saved("no-trail"),
        saved("no-pulse"), saved("no-death"), saved("no-flash"), saved("death-hitbox"),
        saved("custom-delay")
    };
}

static void loadColors() {
    colorSolid = Mod::get()->getSettingValue<ccColor3B>("color-solid");
    colorHazard = Mod::get()->getSettingValue<ccColor3B>("color-hazard");
    colorObject = Mod::get()->getSettingValue<ccColor3B>("color-object");
    colorPlayer = Mod::get()->getSettingValue<ccColor3B>("color-player");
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
        text->limitLabelWidth(160.f, 0.4f, 0.1f);
        text->setPosition({x + 16.f, y});
        m_mainLayer->addChild(text);
    }

    void addSaved(char const* label, char const* key, float x, float y) {
        this->addRow(label, saved(key), x, y, [key](bool value) {
            Mod::get()->setSavedValue<bool>(key, value);
            loadConfig();
        });
    }

    bool init() {
        if (!Popup::init(420.f, 250.f)) return false;
        this->setTitle("Mod Menu");

        m_list = CCMenu::create();
        m_list->setPosition({0.f, 0.f});
        m_mainLayer->addChild(m_list);

        float left = 30.f, right = 225.f, top = 195.f, gap = 32.f;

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
        this->addSaved("Show Hitboxes", "hitbox", left, top - gap * 3);
        this->addSaved("Trail Ship & Wave Saja", "no-trail", left, top - gap * 4);

        this->addSaved("No Wave Pulse", "no-pulse", right, top);
        this->addSaved("No Death Effect", "no-death", right, top - gap);
        this->addSaved("No Respawn Flash", "no-flash", right, top - gap * 2);
        this->addSaved("Hitbox Saat Mati", "death-hitbox", right, top - gap * 3);
        this->addSaved("Atur Respawn Delay", "custom-delay", right, top - gap * 4);

        auto sprite = ButtonSprite::create("Warna & Delay");
        sprite->setScale(0.6f);
        auto button = CCMenuItemExt::createSpriteExtra(sprite, [](auto) {
            openSettingsPopup(Mod::get(), false);
        });
        button->setPosition({210.f, 26.f});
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
        bool drawing = false;   // hitbox sedang ditampilkan mod
        bool hidTrail = false;
        bool tainted = false;   // hitbox dipakai pada attempt ini
    };

    void showHitbox() {
        if (!m_debugDrawNode) return;
        loadColors();
        bool previous = m_isDebugDrawEnabled;
        m_isDebugDrawEnabled = true;
        m_debugDrawNode->clear();
        this->updateDebugDraw();
        m_isDebugDrawEnabled = previous;
        m_debugDrawNode->setVisible(true);
        m_fields->drawing = true;
    }

    void hideHitbox() {
        if (!m_fields->drawing) return;
        if (m_debugDrawNode) {
            m_debugDrawNode->clear();
            m_debugDrawNode->setVisible(false);
        }
        m_fields->drawing = false;
    }

    void setTrail(PlayerObject* player, bool visible) {
        if (!player) return;
        if (player->m_regularTrail) player->m_regularTrail->setVisible(visible);
        if (player->m_shipStreak) player->m_shipStreak->setVisible(visible);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (cfg.hitbox) {
            this->showHitbox();
            m_fields->tainted = true;
        }
        else if (m_player1 && !m_player1->m_isDead) {
            this->hideHitbox();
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
        // Safe mode: rekor tidak disimpan kalau hitbox dipakai
        bool testMode = m_isTestMode;
        if (m_fields->tainted) m_isTestMode = true;
        PlayLayer::destroyPlayer(player, object);
        m_isTestMode = testMode;

        if (!player || !player->m_isDead) return;

        if (cfg.deathHitbox || cfg.hitbox) this->showHitbox();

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
        this->hideHitbox();
        PlayLayer::resetLevel();
        m_fields->tainted = false;
    }

    void levelComplete() {
        bool testMode = m_isTestMode;
        if (m_fields->tainted) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = testMode;
    }

    void addObject(GameObject* object) {
        if (object && cfg.noGlow) object->m_hasNoGlow = true;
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

// ===================== WARNA HITBOX =====================
static ccColor4F recolor(ccColor4F const& original, ccColor4F const& border) {
    ccColor3B c = colorHazard;
    if (border.r > 0.5f && border.g > 0.5f && border.b < 0.5f) c = colorPlayer;
    else if (border.b > border.r && border.b > border.g) c = colorSolid;
    else if (border.g > border.r) c = colorObject;

    return { c.r / 255.f, c.g / 255.f, c.b / 255.f, original.a };
}

static bool isHitboxNode(CCDrawNode* node) {
    auto layer = PlayLayer::get();
    return layer && node == layer->m_debugDrawNode && (cfg.hitbox || cfg.deathHitbox);
}

class $modify(CCDrawNode) {
    bool drawPolygon(CCPoint* verts, unsigned int count, ccColor4F const& fill,
                     float width, ccColor4F const& border, BorderAlignment alignment) {
        if (!isHitboxNode(this)) {
            return CCDrawNode::drawPolygon(verts, count, fill, width, border, alignment);
        }
        return CCDrawNode::drawPolygon(
            verts, count, recolor(fill, border), width, recolor(border, border), alignment
        );
    }

    bool drawCircle(CCPoint const& position, float radius, ccColor4F const& color,
                    float width, ccColor4F const& border, unsigned int segments) {
        if (!isHitboxNode(this)) {
            return CCDrawNode::drawCircle(position, radius, color, width, border, segments);
        }
        return CCDrawNode::drawCircle(
            position, radius, recolor(color, border), width, recolor(border, border), segments
        );
    }
};
