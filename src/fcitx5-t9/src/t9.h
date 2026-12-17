#ifndef _FCITX5_T9_T9_H_
#define _FCITX5_T9_T9_H_

#include <fcitx-utils/event.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

class T9Engine;

enum class T9Mode {
  Lower = 0,  // abc: lowercase first, then digit, then uppercase
  Shift = 1,  // Abc: uppercase for next character, then auto-reverts to Lower
  Upper = 2,  // ABC: uppercase first, then digit, then lowercase
  Sym = 3,    // Sym: full ASCII punctuation & symbols grouped across 1-9, 0, *
  Ctrl = 4,   // Ctl: terminal control chars (^A-^Z) & navigation/function keys
  Num = 5     // 123: instant single-tap numeric entry
};

struct T9Item {
  std::string label;
  std::string commitText;
  fcitx::KeySym sym = FcitxKey_None;
  fcitx::KeyStates states = fcitx::KeyState::NoState;
  uint32_t xkbCode = 0;
};

class T9State : public fcitx::InputContextProperty {
 public:
  T9State(T9Engine* engine, fcitx::InputContext* ic) : engine(engine), ic(ic) {}

  bool handleKeyEvent(fcitx::KeyEvent& keyEvent);
  void cancelCommit();
  void reset();
  void onFocusChange();

 private:
  std::vector<T9Item> getItemsForKey(int keyId) const;
  std::string modePrefix() const;
  void updateStatusBar() const;
  void syncLayoutConfig();
  void cycleMode();
  void toggleCurrentCase();
  void stepCandidate(int delta);
  void startLongPressTimer(int keyId);
  void cancelLongPressTimer();
  void onLongPress(int keyId);
  void scheduleKeyRelease(int keyId);
  void finalizeKeyRelease(int keyId);
  void scheduleCommit(uint64_t delayUs = 1500000);
  void commit();
  void sendItem(const T9Item& item);
  void forwardKeyTap(fcitx::KeySym sym, fcitx::KeyStates states,
                     uint32_t xkbCode);
  void resetUI();
  void showPreview(const std::vector<T9Item>& items, int index);
  void showPinyinPreview();
  bool commitPinyinCandidate();
  void stepPinyinCandidate(int delta);
  void showStatusBanner(const std::string& msg);
  void handleMultiTap(int keyId);

  T9Engine* engine;
  fcitx::InputContext* ic;
  T9Mode mode = T9Mode::Lower;
  bool latinFallback = false;
  bool ctrlLatch = false;
  int layoutIdx = -1;
  int startLayoutIdx = -1;
  T9Mode prevMode = T9Mode::Lower;
  bool prevLatinFallback = false;
  int prevLayoutIdx = -1;
  bool poundCycledMode = false;
  int lastKeyId = -1;
  int pressedKeyId = -1;
  int currentIndex = 0;
  std::vector<T9Item> activeItems;
  std::string pinyinBuf;
  std::vector<std::string> pinyinCands;
  int pinyinCandIdx = 0;
  bool pinyinComposing = false;
  std::unique_ptr<fcitx::EventSourceTime> commitTimer;
  std::unique_ptr<fcitx::EventSourceTime> longPressTimer;
  std::unique_ptr<fcitx::EventSourceTime> releaseTimer;
  std::unique_ptr<fcitx::EventSourceTime> bannerTimer;
  bool isLongPressHandled = false;
};

class T9Engine : public fcitx::InputMethodEngineV2 {
 public:
  explicit T9Engine(fcitx::Instance* instance);
  std::vector<fcitx::InputMethodEntry> listInputMethods() override;
  void activate(const fcitx::InputMethodEntry& entry,
                fcitx::InputContextEvent& event) override;
  void deactivate(const fcitx::InputMethodEntry& entry,
                  fcitx::InputContextEvent& event) override;
  void keyEvent(const fcitx::InputMethodEntry& entry,
                fcitx::KeyEvent& keyEvent) override;
  void reset(const fcitx::InputMethodEntry& entry,
             fcitx::InputContextEvent& event) override;
  fcitx::Instance* instance;
  T9Mode sharedMode = T9Mode::Lower;
  bool sharedLatinFallback = false;
  int sharedLayoutIdx = -1;
  int sharedStartLayoutIdx = -1;

 private:
  fcitx::FactoryFor<T9State> factory;
  std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> cursorWatcher;
  std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> focusOutWatcher;
  std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> destroyWatcher;
};

class T9EngineFactory : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager* manager) override {
    FCITX_UNUSED(manager);
    return new T9Engine(manager->instance());
  }
};

#endif  // _FCITX5_T9_T9_H_
