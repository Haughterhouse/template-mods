#include <Geode/Geode.hpp>
#include <Geode/modify/CCTextInputNode.hpp>
#include <Geode/modify/CCTextureCache.hpp>
#include <Geode/modify/CCSpriteFrameCache.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GameLevelManager.hpp>
#include <Geode/modify/GameManager.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/LevelSearchLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/TextGameObject.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

using namespace geode::prelude;

static bool g_enabled = false;
static double g_targetCPS = 1000.0;
static std::string g_rawInput = "1000";
static CCTextInputNode* g_activeNumericInput = nullptr;
static constexpr int kHelperBarTag = 987654;

// Настройки подмены шрифта (.fnt) и текстуры (.png)
static bool g_fontOverrideEnabled = false;
static int g_customSystemFont = 61;
static std::string g_customPngName = "";

// Глобальный взаимный свап двух атласов (Atlas A <-> Atlas B)
static bool g_atlasSwapEnabled = false;
static std::string g_atlasA = "GJ_GameSheet.png";
static std::string g_atlasB = "GJ_GameSheet02.png";
static bool g_inAtlasHook = false;

// Настройки выкладывания уровня
static bool g_overrideUpload = false;
static int g_customGameVersion = 22;
static int g_customPassword = 1; // 0 = запрет, 1 = без пароля, 1XXXXXX = пароль XXXXXX

static std::string replaceSubstr(std::string str, const std::string& from, const std::string& to) {
    if (from.empty()) return str;
    size_t pos = str.find(from);
    if (pos != std::string::npos) {
        str.replace(pos, from.length(), to);
    }
    return str;
}

static std::string stripExtension(const std::string& name) {
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        return name.substr(0, dot);
    }
    return name;
}

static bool matchesAtlasName(const std::string& fullPath, const std::string& base) {
    if (base.empty()) return false;
    size_t pos = fullPath.find(base);
    if (pos == std::string::npos) return false;
    size_t after = pos + base.length();
    if (after >= fullPath.length()) return true;
    char nextChar = fullPath[after];
    return (nextChar == '.' || nextChar == '-');
}

// Хук CCTextureCache для подмены имени файла при загрузке текстуры
class $modify(GlobalAtlasSwapper, CCTextureCache) {
    CCTexture2D* addImage(const char* fileimage, bool bLightmap) {
        if (!g_atlasSwapEnabled || g_inAtlasHook || !fileimage || g_atlasA.empty() || g_atlasB.empty()) {
            return CCTextureCache::addImage(fileimage, bLightmap);
        }

        std::string path(fileimage);
        std::string baseA = stripExtension(g_atlasA);
        std::string baseB = stripExtension(g_atlasB);

        std::string swappedPath = path;
        if (matchesAtlasName(path, baseA)) {
            swappedPath = replaceSubstr(path, baseA, baseB);
        } else if (matchesAtlasName(path, baseB)) {
            swappedPath = replaceSubstr(path, baseB, baseA);
        }

        if (swappedPath != path) {
            g_inAtlasHook = true;
            auto* tex = CCTextureCache::addImage(swappedPath.c_str(), bLightmap);
            g_inAtlasHook = false;
            if (tex) return tex;
        }

        return CCTextureCache::addImage(fileimage, bLightmap);
    }
};

// Хук CCSpriteFrameCache для подмены текстуры при загрузке .plist атласов
class $modify(GlobalFrameSwapper, CCSpriteFrameCache) {
    void addSpriteFramesWithFile(const char* pszPlist) {
        if (!g_atlasSwapEnabled || g_inAtlasHook || !pszPlist || g_atlasA.empty() || g_atlasB.empty()) {
            CCSpriteFrameCache::addSpriteFramesWithFile(pszPlist);
            return;
        }

        std::string plistPath(pszPlist);
        std::string baseA = stripExtension(g_atlasA);
        std::string baseB = stripExtension(g_atlasB);

        if (matchesAtlasName(plistPath, baseA)) {
            g_inAtlasHook = true;
            auto* texB = CCTextureCache::sharedTextureCache()->addImage(g_atlasB.c_str(), false);
            if (texB) {
                CCSpriteFrameCache::addSpriteFramesWithFile(pszPlist, texB);
                g_inAtlasHook = false;
                return;
            }
            g_inAtlasHook = false;
        } else if (matchesAtlasName(plistPath, baseB)) {
            g_inAtlasHook = true;
            auto* texA = CCTextureCache::sharedTextureCache()->addImage(g_atlasA.c_str(), false);
            if (texA) {
                CCSpriteFrameCache::addSpriteFramesWithFile(pszPlist, texA);
                g_inAtlasHook = false;
                return;
            }
            g_inAtlasHook = false;
        }

        CCSpriteFrameCache::addSpriteFramesWithFile(pszPlist);
    }
};

// Рекурсивный обход всех узлов сцены для мгновенной замены текстур в CCSpriteBatchNode и CCSprite
static void swapNodeTexturesRecursive(CCNode* node, CCTexture2D* texA, CCTexture2D* texB) {
    if (!node) return;

    if (auto* batch = typeinfo_cast<CCSpriteBatchNode*>(node)) {
        if (batch->getTexture() == texA) {
            batch->setTexture(texB);
        } else if (batch->getTexture() == texB) {
            batch->setTexture(texA);
        }
    } else if (auto* sprite = typeinfo_cast<CCSprite*>(node)) {
        if (!sprite->getBatchNode()) {
            if (sprite->getTexture() == texA) {
                sprite->setTexture(texB);
            } else if (sprite->getTexture() == texB) {
                sprite->setTexture(texA);
            }
        }
    }

    if (auto* children = node->getChildren()) {
        for (auto* child : CCArrayExt<CCNode*>(children)) {
            swapNodeTexturesRecursive(child, texA, texB);
        }
    }
}

// Живая перезагрузка атласов, кадров в CCSpriteFrameCache и батчей на текущей сцене
static bool applyAtlasSwapLive() {
    auto* texCache = CCTextureCache::sharedTextureCache();
    auto* frameCache = CCSpriteFrameCache::sharedSpriteFrameCache();
    if (!texCache || !frameCache) return false;

    g_inAtlasHook = true;
    CCTexture2D* realTexA = texCache->addImage(g_atlasA.c_str(), false);
    CCTexture2D* realTexB = texCache->addImage(g_atlasB.c_str(), false);
    g_inAtlasHook = false;

    if (!realTexA || !realTexB) {
        return false;
    }

    std::string plistA = stripExtension(g_atlasA) + ".plist";
    std::string plistB = stripExtension(g_atlasB) + ".plist";

    g_inAtlasHook = true;
    if (g_atlasSwapEnabled) {
        frameCache->addSpriteFramesWithFile(plistA.c_str(), realTexB);
        frameCache->addSpriteFramesWithFile(plistB.c_str(), realTexA);
    } else {
        frameCache->addSpriteFramesWithFile(plistA.c_str(), realTexA);
        frameCache->addSpriteFramesWithFile(plistB.c_str(), realTexB);
    }
    g_inAtlasHook = false;

    if (auto* scene = CCDirector::sharedDirector()->getRunningScene()) {
        swapNodeTexturesRecursive(scene, realTexA, realTexB);
    }

    return true;
}

class InputHelperHandler : public CCObject {
public:
    void onInsertE(CCObject*) {
        if (!g_activeNumericInput) return;
        std::string cur = g_activeNumericInput->getString();
        g_activeNumericInput->setString(cur + "e");
    }

    void onInsertINF(CCObject*) {
        if (!g_activeNumericInput) return;
        g_activeNumericInput->setString("inf");
    }

    void onInsertNaN(CCObject*) {
        if (!g_activeNumericInput) return;
        g_activeNumericInput->setString("nan");
    }

    void onHideBar(CCObject*) {
        if (auto scene = CCScene::get()) {
            scene->removeChildByTag(kHelperBarTag);
        }
    }
};

static InputHelperHandler* getHelperHandler() {
    static auto* handler = new InputHelperHandler();
    return handler;
}

static void showHelperBar() {
    auto scene = CCScene::get();
    if (!scene) return;

    scene->removeChildByTag(kHelperBarTag);

    auto winSize = CCDirector::sharedDirector()->getWinSize();
    auto menu = CCMenu::create();
    menu->setPosition({winSize.width / 2.f, winSize.height - 22.f});
    menu->setTag(kHelperBarTag);

    auto handler = getHelperHandler();

    auto sprE = ButtonSprite::create("E", "goldFont.fnt", "GJ_button_01.png", 0.55f);
    auto btnE = CCMenuItemSpriteExtra::create(sprE, handler, menu_selector(InputHelperHandler::onInsertE));
    btnE->setPosition({-48.f, 0.f});

    auto sprInf = ButtonSprite::create("INF", "goldFont.fnt", "GJ_button_01.png", 0.55f);
    auto btnInf = CCMenuItemSpriteExtra::create(sprInf, handler, menu_selector(InputHelperHandler::onInsertINF));
    btnInf->setPosition({0.f, 0.f});

    auto sprNan = ButtonSprite::create("NaN", "goldFont.fnt", "GJ_button_01.png", 0.55f);
    auto btnNan = CCMenuItemSpriteExtra::create(sprNan, handler, menu_selector(InputHelperHandler::onInsertNaN));
    btnNan->setPosition({48.f, 0.f});

    menu->addChild(btnE);
    menu->addChild(btnInf);
    menu->addChild(btnNan);

    scene->addChild(menu, 10000);
}

static void scheduleHideHelperBar() {
    auto scene = CCScene::get();
    if (!scene) return;
    if (auto bar = scene->getChildByTag(kHelperBarTag)) {
        bar->stopAllActions();
        bar->runAction(CCSequence::create(
            CCDelayTime::create(0.15f),
            CCCallFunc::create(getHelperHandler(), callfunc_selector(InputHelperHandler::onHideBar)),
            nullptr
        ));
    }
}

class $modify(GlobalNumericInput, CCTextInputNode) {
    struct Fields {
        bool m_isNumeric = false;
        CCTextInputNode* m_self = nullptr;

        ~Fields() {
            if (g_activeNumericInput == m_self) {
                g_activeNumericInput = nullptr;
                scheduleHideHelperBar();
            }
        }
    };

    void setAllowedChars(std::string filter) {
        m_fields->m_self = this;
        if (!filter.empty() && filter.find_first_of("0123456789") != std::string::npos) {
            m_fields->m_isNumeric = true;
            for (char c : std::string("ENAIFenaif+-")) {
                if (filter.find(c) == std::string::npos) {
                    filter.push_back(c);
                }
            }
        }
        CCTextInputNode::setAllowedChars(filter);
    }

    void onClickTrackNode(bool selected) {
        m_fields->m_self = this;
        CCTextInputNode::onClickTrackNode(selected);

        if (m_fields->m_isNumeric) {
            if (selected) {
                g_activeNumericInput = this;
                showHelperBar();
            } else if (g_activeNumericInput == this) {
                scheduleHideHelperBar();
            }
        }
    }
};

class $modify(SystemEditorLayer, LevelEditorLayer) {
    void updateLevelFont(int index) {
        if (g_fontOverrideEnabled) {
            index = g_customSystemFont;
        }
        if (g_fontOverrideEnabled || !g_customPngName.empty() || index < 0 || index > 59) {
            if (m_levelSettings) {
                m_levelSettings->m_fontIndex = index;
            }
            if (m_objectLayer) {
                for (auto* child : CCArrayExt<CCNode*>(m_objectLayer->getChildren())) {
                    if (auto* textObj = typeinfo_cast<TextGameObject*>(child)) {
                        textObj->updateTextObject(textObj->m_text, false);
                    }
                }
            }
            return;
        }
        LevelEditorLayer::updateLevelFont(index);
    }
};

class $modify(SystemFontManager, GameManager) {
    char const* getFontFile(int index) {
        int effective = g_fontOverrideEnabled ? g_customSystemFont : index;
        switch (effective) {
            case 61: return "goldFont.fnt";
            case 62: return "bigFont.fnt";
            case 63: return "chatFont.fnt";
            default: return GameManager::getFontFile(effective);
        }
    }
};

class $modify(SystemTextObject, TextGameObject) {
    void updateTextObject(std::string text, bool p1) {
        TextGameObject::updateTextObject(text, p1);
        auto* label = this->getChildByType<CCLabelBMFont>(0);
        if (!label) return;

        if (g_fontOverrideEnabled) {
            const char* fnt = GameManager::get()->getFontFile(g_customSystemFont);
            if (fnt && fnt[0] != '\0') {
                label->setFntFile(fnt);
            }
            if (g_customSystemFont == 62) {
                this->setColor({90, 255, 90});
            }
        }

        if (!g_customPngName.empty()) {
            if (auto* tex = CCTextureCache::sharedTextureCache()->addImage(g_customPngName.c_str(), false)) {
                label->setTexture(tex);
            }
        }
    }
};

// Окно глобального свапа двух атласов (Atlas 1 <-> Atlas 2)
class AtlasSwapPopup : public geode::Popup {
protected:
    TextInput* m_atlasAInput = nullptr;
    TextInput* m_atlasBInput = nullptr;
    CCMenuItemToggler* m_toggle = nullptr;

    bool init() override {
        if (!Popup::init(310.f, 220.f)) return false;

        this->setTitle("2-Atlas Swapper (A <-> B)");
        auto winSize = m_mainLayer->getContentSize();

        auto labelA = CCLabelBMFont::create("Atlas 1:", "bigFont.fnt");
        labelA->setScale(0.4f);
        labelA->setPosition({winSize.width / 2.f - 95.f, winSize.height / 2.f + 48.f});
        m_mainLayer->addChild(labelA);

        m_atlasAInput = TextInput::create(170.f, "GJ_GameSheet.png");
        m_atlasAInput->setString(g_atlasA);
        m_atlasAInput->setPosition({winSize.width / 2.f + 35.f, winSize.height / 2.f + 48.f});
        m_mainLayer->addChild(m_atlasAInput);

        auto labelB = CCLabelBMFont::create("Atlas 2:", "bigFont.fnt");
        labelB->setScale(0.4f);
        labelB->setPosition({winSize.width / 2.f - 95.f, winSize.height / 2.f + 10.f});
        m_mainLayer->addChild(labelB);

        m_atlasBInput = TextInput::create(170.f, "GJ_GameSheet02.png");
        m_atlasBInput->setString(g_atlasB);
        m_atlasBInput->setPosition({winSize.width / 2.f + 35.f, winSize.height / 2.f + 10.f});
        m_mainLayer->addChild(m_atlasBInput);

        auto presetSpr = ButtonSprite::create("GS1 <-> GS2", "bigFont.fnt", "GJ_button_04.png", 0.45f);
        auto presetBtn = CCMenuItemSpriteExtra::create(presetSpr, this, menu_selector(AtlasSwapPopup::onPresetGS12));
        presetBtn->setPosition({winSize.width / 2.f - 75.f, winSize.height / 2.f - 30.f});

        m_toggle = CCMenuItemToggler::createWithStandardSprites(
            this,
            menu_selector(AtlasSwapPopup::onToggle),
            0.75f
        );
        m_toggle->toggle(g_atlasSwapEnabled);
        m_toggle->setPosition({winSize.width / 2.f + 25.f, winSize.height / 2.f - 30.f});

        auto toggleLabel = CCLabelBMFont::create("Swap Active", "bigFont.fnt");
        toggleLabel->setScale(0.38f);
        toggleLabel->setPosition({winSize.width / 2.f + 85.f, winSize.height / 2.f - 30.f});
        m_mainLayer->addChild(toggleLabel);

        auto applySpr = ButtonSprite::create("Apply & Reload", "goldFont.fnt", "GJ_button_01.png", 0.65f);
        auto applyBtn = CCMenuItemSpriteExtra::create(applySpr, this, menu_selector(AtlasSwapPopup::onApply));
        applyBtn->setPosition({winSize.width / 2.f, 26.f});

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        menu->addChild(presetBtn);
        menu->addChild(m_toggle);
        menu->addChild(applyBtn);
        m_mainLayer->addChild(menu);

        return true;
    }

    void onPresetGS12(CCObject*) {
        m_atlasAInput->setString("GJ_GameSheet.png");
        m_atlasBInput->setString("GJ_GameSheet02.png");
    }

    void onToggle(CCObject*) {
        g_atlasSwapEnabled = !g_atlasSwapEnabled;
    }

    void onApply(CCObject*) {
        g_atlasA = m_atlasAInput->getString();
        g_atlasB = m_atlasBInput->getString();

        bool ok = applyAtlasSwapLive();
        if (!ok) {
            Notification::create(
                "One of the atlases was not found!",
                NotificationIcon::Error
            )->show();
            return;
        }

        Notification::create(
            g_atlasSwapEnabled
                ? fmt::format("Swapped {} <-> {}", g_atlasA, g_atlasB)
                : "Atlas swap restored / OFF",
            NotificationIcon::Success
        )->show();

        this->onClose(nullptr);
    }

public:
    static AtlasSwapPopup* create() {
        auto ret = new AtlasSwapPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class CustomFontPopup : public geode::Popup {
protected:
    TextInput* m_fontInput = nullptr;
    TextInput* m_pngInput = nullptr;

    bool init() override {
        if (!Popup::init(310.f, 235.f)) return false;

        this->setTitle("Font & PNG Glitcher");
        auto winSize = m_mainLayer->getContentSize();

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});

        auto spr61 = ButtonSprite::create("61: Gold", "goldFont.fnt", "GJ_button_01.png", 0.52f);
        auto btn61 = CCMenuItemSpriteExtra::create(spr61, this, menu_selector(CustomFontPopup::onPickFont));
        btn61->setTag(61);
        btn61->setPosition({winSize.width / 2.f - 90.f, winSize.height / 2.f + 55.f});

        auto spr62 = ButtonSprite::create("62: Green", "bigFont.fnt", "GJ_button_01.png", 0.52f);
        spr62->setColor({90, 255, 90});
        auto btn62 = CCMenuItemSpriteExtra::create(spr62, this, menu_selector(CustomFontPopup::onPickFont));
        btn62->setTag(62);
        btn62->setPosition({winSize.width / 2.f, winSize.height / 2.f + 55.f});

        auto spr63 = ButtonSprite::create("63: Chat", "chatFont.fnt", "GJ_button_01.png", 0.62f);
        auto btn63 = CCMenuItemSpriteExtra::create(spr63, this, menu_selector(CustomFontPopup::onPickFont));
        btn63->setTag(63);
        btn63->setPosition({winSize.width / 2.f + 90.f, winSize.height / 2.f + 55.f});

        m_fontInput = TextInput::create(145.f, "Font ID (-3, 61...)");
        m_fontInput->setFilter("0123456789-");
        m_fontInput->setString(numToString(g_customSystemFont));
        m_fontInput->setPosition({winSize.width / 2.f - 45.f, winSize.height / 2.f + 12.f});
        m_mainLayer->addChild(m_fontInput);

        auto applySpr = ButtonSprite::create("Set ID", "goldFont.fnt", "GJ_button_01.png", 0.58f);
        auto applyBtn = CCMenuItemSpriteExtra::create(applySpr, this, menu_selector(CustomFontPopup::onApplyCustomID));
        applyBtn->setPosition({winSize.width / 2.f + 75.f, winSize.height / 2.f + 12.f});

        m_pngInput = TextInput::create(145.f, "PNG (e.g. GJ_GameSheet.png)");
        m_pngInput->setString(g_customPngName);
        m_pngInput->setPosition({winSize.width / 2.f - 45.f, winSize.height / 2.f - 28.f});
        m_mainLayer->addChild(m_pngInput);

        auto pngSpr = ButtonSprite::create("Set PNG", "goldFont.fnt", "GJ_button_01.png", 0.55f);
        auto pngBtn = CCMenuItemSpriteExtra::create(pngSpr, this, menu_selector(CustomFontPopup::onApplyPng));
        pngBtn->setPosition({winSize.width / 2.f + 75.f, winSize.height / 2.f - 28.f});

        auto sheet1Spr = ButtonSprite::create("GameSheet", "bigFont.fnt", "GJ_button_04.png", 0.42f);
        auto sheet1Btn = CCMenuItemSpriteExtra::create(sheet1Spr, this, menu_selector(CustomFontPopup::onPresetGameSheet));
        sheet1Btn->setPosition({winSize.width / 2.f - 95.f, winSize.height / 2.f - 66.f});

        auto goldPngSpr = ButtonSprite::create("goldFont.png", "bigFont.fnt", "GJ_button_04.png", 0.42f);
        auto goldPngBtn = CCMenuItemSpriteExtra::create(goldPngSpr, this, menu_selector(CustomFontPopup::onPresetGoldPng));
        goldPngBtn->setPosition({winSize.width / 2.f, winSize.height / 2.f - 66.f});

        auto chatPngSpr = ButtonSprite::create("chatFont.png", "bigFont.fnt", "GJ_button_04.png", 0.42f);
        auto chatPngBtn = CCMenuItemSpriteExtra::create(chatPngSpr, this, menu_selector(CustomFontPopup::onPresetChatPng));
        chatPngBtn->setPosition({winSize.width / 2.f + 95.f, winSize.height / 2.f - 66.f});

        auto resetSpr = ButtonSprite::create("Reset All", "bigFont.fnt", "GJ_button_06.png", 0.5f);
        auto resetBtn = CCMenuItemSpriteExtra::create(resetSpr, this, menu_selector(CustomFontPopup::onResetFont));
        resetBtn->setPosition({winSize.width / 2.f, 22.f});

        menu->addChild(btn61);
        menu->addChild(btn62);
        menu->addChild(btn63);
        menu->addChild(applyBtn);
        menu->addChild(pngBtn);
        menu->addChild(sheet1Btn);
        menu->addChild(goldPngBtn);
        menu->addChild(chatPngBtn);
        menu->addChild(resetBtn);
        m_mainLayer->addChild(menu);

        return true;
    }

    void refreshEditorTexts() {
        if (auto* editor = LevelEditorLayer::get()) {
            int idx = g_fontOverrideEnabled ? g_customSystemFont : (editor->m_levelSettings ? editor->m_levelSettings->m_fontIndex : 0);
            editor->updateLevelFont(idx);
        }
    }

    void applyFontID(int fontID) {
        g_fontOverrideEnabled = true;
        g_customSystemFont = fontID;
        refreshEditorTexts();

        const char* resolved = GameManager::get()->getFontFile(fontID);
        std::string fntName = (resolved && resolved[0] != '\0') ? resolved : "NULL/EMPTY";

        Notification::create(
            fmt::format("Font {} -> {}", fontID, fntName),
            NotificationIcon::Success
        )->show();

        this->onClose(nullptr);
    }

    void applyPngTexture(std::string pngName) {
        g_customPngName = pngName;
        if (pngName.empty()) {
            refreshEditorTexts();
            Notification::create("PNG override cleared", NotificationIcon::Info)->show();
            this->onClose(nullptr);
            return;
        }

        auto* tex = CCTextureCache::sharedTextureCache()->addImage(pngName.c_str(), false);
        if (!tex) {
            Notification::create(
                fmt::format("Texture not found: {}", pngName),
                NotificationIcon::Error
            )->show();
            return;
        }

        refreshEditorTexts();
        Notification::create(
            fmt::format("Applied PNG: {}", pngName),
            NotificationIcon::Success
        )->show();

        this->onClose(nullptr);
    }

    void onPickFont(CCObject* sender) {
        int fontID = sender ? sender->getTag() : 61;
        applyFontID(fontID);
    }

    void onApplyCustomID(CCObject*) {
        std::string idStr = m_fontInput->getString();
        char* endPtr = nullptr;
        long parsed = std::strtol(idStr.c_str(), &endPtr, 10);

        if (endPtr == idStr.c_str()) {
            Notification::create("Enter a valid number!", NotificationIcon::Error)->show();
            return;
        }

        applyFontID(static_cast<int>(parsed));
    }

    void onApplyPng(CCObject*) {
        applyPngTexture(m_pngInput->getString());
    }

    void onPresetGameSheet(CCObject*) {
        m_pngInput->setString("GJ_GameSheet.png");
        applyPngTexture("GJ_GameSheet.png");
    }

    void onPresetGoldPng(CCObject*) {
        m_pngInput->setString("goldFont.png");
        applyPngTexture("goldFont.png");
    }

    void onPresetChatPng(CCObject*) {
        m_pngInput->setString("chatFont.png");
        applyPngTexture("chatFont.png");
    }

    void onResetFont(CCObject*) {
        g_fontOverrideEnabled = false;
        g_customSystemFont = 0;
        g_customPngName = "";
        if (auto* editor = LevelEditorLayer::get()) {
            editor->updateLevelFont(0);
        }
        Notification::create("Font & PNG reset", NotificationIcon::Info)->show();
        this->onClose(nullptr);
    }

public:
    static CustomFontPopup* create() {
        auto ret = new CustomFontPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class PublishSettingsPopup : public geode::Popup {
protected:
    TextInput* m_versionInput = nullptr;
    TextInput* m_passInput = nullptr;
    CCMenuItemToggler* m_toggle = nullptr;

    bool init() override {
        if (!Popup::init(300.f, 200.f)) return false;

        this->setTitle("Publish Override");
        auto winSize = m_mainLayer->getContentSize();

        auto verLabel = CCLabelBMFont::create("Game Ver (e.g. 21, 22):", "bigFont.fnt");
        verLabel->setScale(0.35f);
        verLabel->setPosition({winSize.width / 2.f - 55.f, winSize.height / 2.f + 42.f});
        m_mainLayer->addChild(verLabel);

        m_versionInput = TextInput::create(95.f, "22");
        m_versionInput->setFilter("0123456789-");
        m_versionInput->setString(numToString(g_customGameVersion));
        m_versionInput->setPosition({winSize.width / 2.f + 75.f, winSize.height / 2.f + 42.f});
        m_mainLayer->addChild(m_versionInput);

        auto passLabel = CCLabelBMFont::create("Pass (0=No, 1=Free):", "bigFont.fnt");
        passLabel->setScale(0.35f);
        passLabel->setPosition({winSize.width / 2.f - 55.f, winSize.height / 2.f + 6.f});
        m_mainLayer->addChild(passLabel);

        m_passInput = TextInput::create(95.f, "0 / 1 / 123456");
        m_passInput->setFilter("0123456789");

        if (g_customPassword > 1000000) {
            m_passInput->setString(numToString(g_customPassword - 1000000));
        } else {
            m_passInput->setString(numToString(g_customPassword));
        }
        m_passInput->setPosition({winSize.width / 2.f + 75.f, winSize.height / 2.f + 6.f});
        m_mainLayer->addChild(m_passInput);

        m_toggle = CCMenuItemToggler::createWithStandardSprites(
            this,
            menu_selector(PublishSettingsPopup::onToggle),
            0.75f
        );
        m_toggle->toggle(g_overrideUpload);
        m_toggle->setPosition({winSize.width / 2.f - 45.f, winSize.height / 2.f - 32.f});

        auto toggleLabel = CCLabelBMFont::create("Enable", "bigFont.fnt");
        toggleLabel->setScale(0.45f);
        toggleLabel->setPosition({winSize.width / 2.f + 15.f, winSize.height / 2.f - 32.f});
        m_mainLayer->addChild(toggleLabel);

        auto saveSpr = ButtonSprite::create("Save", "goldFont.fnt", "GJ_button_01.png", 0.75f);
        auto saveBtn = CCMenuItemSpriteExtra::create(
            saveSpr,
            this,
            menu_selector(PublishSettingsPopup::onSave)
        );
        saveBtn->setPosition({winSize.width / 2.f, 26.f});

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        menu->addChild(m_toggle);
        menu->addChild(saveBtn);
        m_mainLayer->addChild(menu);

        return true;
    }

    void onToggle(CCObject*) {
        g_overrideUpload = !g_overrideUpload;
    }

    void onSave(CCObject*) {
        std::string verStr = m_versionInput->getString();
        std::string passStr = m_passInput->getString();

        char* endPtr = nullptr;
        long ver = std::strtol(verStr.c_str(), &endPtr, 10);
        if (endPtr != verStr.c_str()) {
            g_customGameVersion = static_cast<int>(ver);
        }

        long pass = std::strtol(passStr.c_str(), &endPtr, 10);
        if (endPtr != passStr.c_str()) {
            if (pass == 0 || pass == 1) {
                g_customPassword = static_cast<int>(pass);
            } else if (pass >= 1000 && pass <= 999999) {
                g_customPassword = 1000000 + static_cast<int>(pass);
            } else {
                g_customPassword = static_cast<int>(pass);
            }
        }

        if (auto* editor = LevelEditorLayer::get()) {
            if (editor->m_level && g_overrideUpload) {
                editor->m_level->m_gameVersion = g_customGameVersion;
                editor->m_level->m_password = g_customPassword;
            }
        }

        Notification::create(
            fmt::format("Ver: {}, RawPass: {}", g_customGameVersion, g_customPassword),
            NotificationIcon::Success
        )->show();

        this->onClose(nullptr);
    }

public:
    static PublishSettingsPopup* create() {
        auto ret = new PublishSettingsPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(CustomUploadManager, GameLevelManager) {
    void uploadLevel(GJGameLevel* level) {
        if (g_overrideUpload && level) {
            level->m_gameVersion = g_customGameVersion;
            level->m_password = g_customPassword;
        }
        GameLevelManager::uploadLevel(level);
    }
};

class $modify(MyEditorPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorPauseLayer::init(editor)) return false;

        auto spr = ButtonSprite::create("Fonts 61+", "goldFont.fnt", "GJ_button_01.png", 0.6f);
        auto btn = CCMenuItemSpriteExtra::create(
            spr,
            this,
            menu_selector(MyEditorPauseLayer::onOpenFonts)
        );
        btn->setPosition({0.f, 0.f});

        auto pubSpr = ButtonSprite::create("Publish", "goldFont.fnt", "GJ_button_01.png", 0.6f);
        auto pubBtn = CCMenuItemSpriteExtra::create(
            pubSpr,
            this,
            menu_selector(MyEditorPauseLayer::onOpenPublish)
        );
        pubBtn->setPosition({0.f, 32.f});

        auto atlasSpr = ButtonSprite::create("Atlases", "goldFont.fnt", "GJ_button_01.png", 0.6f);
        auto atlasBtn = CCMenuItemSpriteExtra::create(
            atlasSpr,
            this,
            menu_selector(MyEditorPauseLayer::onOpenAtlases)
        );
        atlasBtn->setPosition({0.f, 64.f});

        auto menu = CCMenu::create();
        menu->setPosition({55.f, 35.f});
        menu->addChild(btn);
        menu->addChild(pubBtn);
        menu->addChild(atlasBtn);
        this->addChild(menu, 100);

        return true;
    }

    void onOpenFonts(CCObject*) {
        CustomFontPopup::create()->show();
    }

    void onOpenPublish(CCObject*) {
        PublishSettingsPopup::create()->show();
    }

    void onOpenAtlases(CCObject*) {
        AtlasSwapPopup::create()->show();
    }
};

class AnyIDCommentPopup : public geode::Popup {
protected:
    TextInput* m_idInput = nullptr;
    TextInput* m_commentInput = nullptr;

    bool init() override {
        if (!Popup::init(300.f, 190.f)) return false;

        this->setTitle("Comment on Any ID");
        auto winSize = m_mainLayer->getContentSize();

        m_idInput = TextInput::create(160.f, "Level ID (e.g. 23, -1)");
        m_idInput->setFilter("0123456789-");
        m_idInput->setString("23");
        m_idInput->setPosition({winSize.width / 2.f, winSize.height / 2.f + 35.f});
        m_mainLayer->addChild(m_idInput);

        m_commentInput = TextInput::create(250.f, "Comment text...");
        m_commentInput->setMaxCharCount(100);
        m_commentInput->setPosition({winSize.width / 2.f, winSize.height / 2.f - 5.f});
        m_mainLayer->addChild(m_commentInput);

        auto sendSpr = ButtonSprite::create("Post", "goldFont.fnt", "GJ_button_01.png", 0.8f);
        auto sendBtn = CCMenuItemSpriteExtra::create(
            sendSpr,
            this,
            menu_selector(AnyIDCommentPopup::onPostComment)
        );
        sendBtn->setPosition({winSize.width / 2.f, 28.f});

        auto menu = CCMenu::create();
        menu->setPosition({0.f, 0.f});
        menu->addChild(sendBtn);
        m_mainLayer->addChild(menu);

        return true;
    }

    void onPostComment(CCObject*) {
        std::string idStr = m_idInput->getString();
        std::string text = m_commentInput->getString();

        if (idStr.empty() || text.empty()) {
            Notification::create("Enter both ID and text!", NotificationIcon::Error)->show();
            return;
        }

        char* endPtr = nullptr;
        long parsedID = std::strtol(idStr.c_str(), &endPtr, 10);
        if (endPtr == idStr.c_str()) {
            Notification::create("Invalid Level ID!", NotificationIcon::Error)->show();
            return;
        }

        int levelID = static_cast<int>(parsedID);

        if (auto* glm = GameLevelManager::sharedState()) {
            glm->uploadLevelComment(levelID, text, 0);
            Notification::create(
                fmt::format("Sent comment to ID {}", levelID),
                NotificationIcon::Success
            )->show();
        }
    }

public:
    static AnyIDCommentPopup* create() {
        auto ret = new AnyIDCommentPopup();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

class $modify(MySearchLayer, LevelSearchLayer) {
    bool init(int type) {
        if (!LevelSearchLayer::init(type)) return false;

        auto commentSpr = ButtonSprite::create("Comment", "goldFont.fnt", "GJ_button_01.png", 0.6f);
        auto commentBtn = CCMenuItemSpriteExtra::create(
            commentSpr,
            this,
            menu_selector(MySearchLayer::onOpenComment)
        );

        auto menu = CCMenu::create();
        menu->setPosition({60.f, 28.f});
        menu->addChild(commentBtn);
        this->addChild(menu, 100);

        return true;
    }

    void onOpenComment(CCObject*) {
        AnyIDCommentPopup::create()->show();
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
