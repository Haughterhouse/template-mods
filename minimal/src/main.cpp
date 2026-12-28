#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <algorithm>

using namespace geode::prelude;

static bool g_enabled = false;
static double g_targetCPS = 1000.0;

class CPSPopup : public geode::Popup {
protected:
    TextInput* m_input = nullptr;
    CCMenuItemToggler* m_toggle = nullptr;

    bool init() override {
        if (!Popup::init(240.f, 160.f)) return false;

        this->setTitle("CPS Controller (0 - 10K)");

        auto winSize = m_mainLayer->getContentSize();

        m_input = TextInput::create(140.f, "0 - 10000");
        m_input->setFilter("0123456789.");
        m_input->setString(numToString(g_targetCPS));
        m_input->setPosition({winSize.width / 2.f, winSize.height / 2.f + 15.f});
        m_mainLayer->addChild(m_input);

        m_toggle = CCMenuItemToggler::createWithStandardSprites(
            this,
            menu_selector(CPSPopup::onToggle),
            0.8f
        );
        m_toggle->toggle(g_enabled);
        m_toggle->setPosition({winSize.width / 2.f - 40.f, winSize.height / 2.f - 30.f});

        auto label = CCLabelBMFont::create("Enable", "bigFont.fnt");
        label->setScale(0.5f);
        label->setPosition({winSize.width / 2.f + 20.f, winSize.height / 2.f - 30.f});
        m_mainLayer->addChild(label);

        auto applySpr = ButtonSprite::create("Set", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        auto applyBtn = CCMenuItemSpriteExtra::create(
            applySpr,
            this,
            menu_selector(CPSPopup::onApply)
        );
        applyBtn->setPosition({winSize.width / 2.f, 28.f});

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        menu->addChild(m_toggle);
        menu->addChild(applyBtn);
        m_mainLayer->addChild(menu);

        return true;
    }

    void onToggle(CCObject*) {
        g_enabled = !g_enabled;
    }

    void onApply(CCObject*) {
        auto val = numFromString<double>(m_input->getString()).unwrapOr(0.0);
        g_targetCPS = std::clamp(val, 0.0, 10000.0);
        m_input->setString(numToString(g_targetCPS));
        Notification::create(
            fmt::format("CPS set to {}", g_targetCPS),
            NotificationIcon::Success
        )->show();
    }

public:
    static CPSPopup* create() {
        auto ret = new CPSPopup();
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

        auto menu = this->getChildByID("right-button-menu");
        if (!menu) return;

        auto spr = CircleButtonSprite::createWithSpriteFrameName(
            "GJ_playBtn2_001.png",
            1.f,
            CircleBaseColor::Green,
            CircleBaseSize::Small
        );
        auto btn = CCMenuItemSpriteExtra::create(
            spr,
            this,
            menu_selector(MyPauseLayer::onOpenCPS)
        );
        menu->addChild(btn);
        menu->updateLayout();
    }

    void onOpenCPS(CCObject*) {
        CPSPopup::create()->show();
    }
};

class $modify(MyGameLayer, GJBaseGameLayer) {
    struct Fields {
        double m_accumulator = 0.0;
    };

    void update(float dt) {
        if (g_enabled && g_targetCPS > 0.0 && !m_player1->m_isDead) {
            m_fields->m_accumulator += static_cast<double>(dt) * g_targetCPS;
            int clicksToDo = static_cast<int>(m_fields->m_accumulator);

            if (clicksToDo > 0) {
                m_fields->m_accumulator -= static_cast<double>(clicksToDo);
                int safeClicks = std::min(clicksToDo, 500);

                for (int i = 0; i < safeClicks; ++i) {
                    this->handleButton(true, 1, true);
                    this->handleButton(false, 1, true);
                }
            }
        }
        GJBaseGameLayer::update(dt);
    }
};
