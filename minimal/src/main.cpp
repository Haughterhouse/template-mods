#include <Geode/Geode.hpp>
#include <Geode/modify/CCTextInputNode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

using namespace geode::prelude;

static bool g_enabled = false;
static double g_targetCPS = 1000.0;
static std::string g_rawInput = "1000";

class $modify(GlobalNumericInput, CCTextInputNode) {
    void setAllowedChars(std::string filter) {
        if (!filter.empty() && filter.find_first_of("0123456789") != std::string::npos) {
            for (char c : std::string("ENAIFenaif")) {
                if (filter.find(c) == std::string::npos) {
                    filter.push_back(c);
                }
            }
        }
        CCTextInputNode::setAllowedChars(filter);
    }
};

class CPSPopup : public geode::Popup {
protected:
    TextInput* m_input = nullptr;
    Slider* m_slider = nullptr;
    CCMenuItemToggler* m_toggle = nullptr;

    bool init() override {
        if (!Popup::init(260.f, 185.f)) return false;

        this->setTitle("CPS Controller (0 - 10K)");

        auto winSize = m_mainLayer->getContentSize();

        m_input = TextInput::create(140.f, "0 - 10000");
        m_input->setFilter("0123456789.");
        m_input->setString(g_rawInput);
        m_input->setPosition({winSize.width / 2.f, winSize.height / 2.f + 35.f});
        m_mainLayer->addChild(m_input);

        m_slider = Slider::create(this, menu_selector(CPSPopup::onSlider), 0.75f);
        m_slider->setPosition({winSize.width / 2.f, winSize.height / 2.f + 2.f});
        float sliderPos = std::isfinite(g_targetCPS)
            ? std::clamp(static_cast<float>(g_targetCPS / 10000.0), 0.f, 1.f)
            : 1.f;
        m_slider->setValue(sliderPos);
        m_mainLayer->addChild(m_slider);

        m_toggle = CCMenuItemToggler::createWithStandardSprites(
            this,
            menu_selector(CPSPopup::onToggle),
            0.8f
        );
        m_toggle->toggle(g_enabled);
        m_toggle->setPosition({winSize.width / 2.f - 40.f, winSize.height / 2.f - 32.f});

        auto label = CCLabelBMFont::create("Enable", "bigFont.fnt");
        label->setScale(0.5f);
        label->setPosition({winSize.width / 2.f + 20.f, winSize.height / 2.f - 32.f});
        m_mainLayer->addChild(label);

        auto applySpr = ButtonSprite::create("Set", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        auto applyBtn = CCMenuItemSpriteExtra::create(
            applySpr,
            this,
            menu_selector(CPSPopup::onApply)
        );
        applyBtn->setPosition({winSize.width / 2.f, 26.f});

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        menu->addChild(m_toggle);
        menu->addChild(applyBtn);
        m_mainLayer->addChild(menu);

        return true;
    }

    void onSlider(CCObject*) {
        float val = std::clamp(m_slider->getValue(), 0.f, 1.f);
        g_targetCPS = std::round(static_cast<double>(val) * 10000.0);
        g_rawInput = numToString(static_cast<int>(g_targetCPS));
        m_input->setString(g_rawInput);
    }

    void onToggle(CCObject*) {
        g_enabled = !g_enabled;
    }

    void onApply(CCObject*) {
        g_rawInput = m_input->getString();
        char* endPtr = nullptr;
        double parsed = std::strtod(g_rawInput.c_str(), &endPtr);

        if (endPtr != g_rawInput.c_str()) {
            g_targetCPS = parsed;
        } else {
            g_targetCPS = 0.0;
        }

        float sliderPos = std::isfinite(g_targetCPS)
            ? std::clamp(static_cast<float>(g_targetCPS / 10000.0), 0.f, 1.f)
            : 1.f;
        m_slider->setValue(sliderPos);

        Notification::create(
            fmt::format("CPS set to {}", g_rawInput),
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

        auto spr = ButtonSprite::create("CPS", "goldFont.fnt", "GJ_button_01.png", 0.7f);
        auto btn = CCMenuItemSpriteExtra::create(
            spr,
            this,
            menu_selector(MyPauseLayer::onOpenCPS)
        );

        auto menu = CCMenu::create();
        menu->setPosition({45.f, 40.f});
        menu->addChild(btn);
        this->addChild(menu, 100);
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
        if (g_enabled && (g_targetCPS > 0.0 || std::isnan(g_targetCPS)) && !m_player1->m_isDead) {
            if (!std::isfinite(g_targetCPS)) {
                m_fields->m_accumulator = 500.0;
            } else {
                m_fields->m_accumulator += static_cast<double>(dt) * g_targetCPS;
                if (m_fields->m_accumulator > 500.0) {
                    m_fields->m_accumulator = 500.0;
                }
            }

            int clicksToDo = static_cast<int>(m_fields->m_accumulator);
            if (clicksToDo > 0) {
                m_fields->m_accumulator -= static_cast<double>(clicksToDo);
                for (int i = 0; i < clicksToDo; ++i) {
                    this->handleButton(true, 1, true);
                    this->handleButton(false, 1, true);
                }
            }
        }
        GJBaseGameLayer::update(dt);
    }
};
