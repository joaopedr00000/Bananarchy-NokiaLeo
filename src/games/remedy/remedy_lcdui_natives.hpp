// SPDX-License-Identifier: GPL-2.0-only
// ReMEdy - MIDP 2.0 LCDUI, Game API, Nokia UI & JSR-184 M3G Native Bindings
// Emulates high-level LCDUI widgets (Form, List, TextBox, Alert, ChoiceGroup,
// Gauge, TextField, StringItem, Command bar) using Bananarchy's NeoUI SDK.

#ifndef BANANARCHY_REMEDY_LCDUI_NATIVES_HPP
#define BANANARCHY_REMEDY_LCDUI_NATIVES_HPP

#include "remedy_cldc_net_media.hpp"
#include "remedy_jvm.hpp"
#include "remedy_lcdui.hpp"
#include "remedy_m3g_gl.hpp"
#include "../../neoui/neoui.h"

namespace remedy {

struct RuntimeAppContext {
  ZipArchive* jar = nullptr;
  MidletSuiteInfo* suite = nullptr;
  RmsManager* rms = nullptr;
  AlsaSoundEngine* sound = nullptr;
  M3gGlEngine* m3g = nullptr;
  bananarchy::NeoWindow* neoWin = nullptr;

  NativeImageSurface canvasFb{240, 320};
  NativeImageSurface gameCanvasBuffer{240, 320};
  uint32_t displayRef = 0;
  uint32_t currentDisplayableRef = 0;
  uint32_t midletRef = 0;
  uint32_t sharedGraphicsRef = 0;
  uint32_t graphics3dRef = 0;
  uint32_t listSelectCommandRef = 0;

  bool midletDestroyed = false;
  bool midletPaused = false;
  bool repaintPending = true;
  bool inPaint = false;
  bool paintedInStep = false;
  bool commandMenuOpen = false;
  int commandMenuSel = 0;
  int latchedKeyStates = 0;
  std::vector<uint32_t> serialRunnables;
};

inline LcduiScreenState* ensureScreenState(Jvm& vm, uint32_t ref) {
  JObject* obj = vm.getObj(ref);
  if (!obj) return nullptr;
  if (!obj->nativeData) {
    obj->nativeData = std::make_shared<LcduiScreenState>();
  }
  return static_cast<LcduiScreenState*>(obj->nativeData.get());
}

struct LcduiItemState {
  std::string label;
  std::string text;
  int maxSize = 128;
  int constraints = 0;
  int value = 0;
  int maxValue = 100;
  bool interactive = true;
  int choiceType = 1;
  int selectedIdx = 0;
  std::vector<std::string> choices;
  std::vector<uint32_t> choiceRefs;
  std::vector<bool> choiceSel;
  uint32_t imageRef = 0;
};

inline LcduiItemState* ensureItemState(Jvm& vm, uint32_t ref) {
  JObject* obj = vm.getObj(ref);
  if (!obj) return nullptr;
  if (!obj->nativeData) {
    obj->nativeData = std::make_shared<LcduiItemState>();
  }
  return static_cast<LcduiItemState*>(obj->nativeData.get());
}

struct SpriteNativeState {
  uint32_t imageRef = 0;
  int frameW = 16;
  int frameH = 16;
  int cols = 1;
  int rows = 1;
  int rawFrameCount = 1;
  std::vector<int> sequence;
  int seqIndex = 0;
  int x = 0;
  int y = 0;
  int refX = 0;
  int refY = 0;
  int transform = 0;
  bool visible = true;
};

struct TiledLayerNativeState {
  uint32_t imageRef = 0;
  int cols = 1;
  int rows = 1;
  int tileW = 16;
  int tileH = 16;
  int x = 0;
  int y = 0;
  bool visible = true;
  std::vector<int> cells;
  std::vector<int> animToStatic;
};

inline bool isCanvasDisplayable(Jvm& vm, uint32_t dispRef) {
  JObject* obj = vm.getObj(dispRef);
  if (!obj) return true;
  const std::string& cn = obj->className;
  if (cn == "javax/microedition/lcdui/Form" ||
      cn == "javax/microedition/lcdui/List" ||
      cn == "javax/microedition/lcdui/TextBox" ||
      cn == "javax/microedition/lcdui/Alert") {
    return false;
  }
  if (vm.isInstanceOf(dispRef, "javax/microedition/lcdui/Form") ||
      vm.isInstanceOf(dispRef, "javax/microedition/lcdui/List") ||
      vm.isInstanceOf(dispRef, "javax/microedition/lcdui/TextBox") ||
      vm.isInstanceOf(dispRef, "javax/microedition/lcdui/Alert")) {
    return false;
  }
  return true;
}

inline uint32_t createImageObjectFromSurface(
    Jvm& vm, const std::shared_ptr<NativeImageSurface>& surf) {
  uint32_t ref = vm.allocObject("javax/microedition/lcdui/Image");
  JObject* obj = vm.getObj(ref);
  if (obj) {
    obj->nativeData = surf;
    obj->setField("width", JValue::FromInt(surf->width));
    obj->setField("height", JValue::FromInt(surf->height));
  }
  return ref;
}

inline uint32_t createGraphicsForSurface(Jvm& vm, NativeImageSurface* surf) {
  uint32_t ref = vm.allocObject("javax/microedition/lcdui/Graphics");
  JObject* obj = vm.getObj(ref);
  if (obj) {
    auto st = std::make_shared<NativeGraphicsState>();
    st->resetTarget(surf);
    obj->nativeData = st;
  }
  return ref;
}

inline void registerLcduiAndM3gNatives(Jvm& vm, RuntimeAppContext* ctx) {
  // Register GC root and nativeData reference tracers
  vm.traceExtraRoots = [ctx](const std::function<void(uint32_t)>& mark) {
    if (!ctx) return;
    mark(ctx->displayRef);
    mark(ctx->currentDisplayableRef);
    mark(ctx->midletRef);
    mark(ctx->sharedGraphicsRef);
    mark(ctx->graphics3dRef);
    mark(ctx->listSelectCommandRef);
    for (uint32_t r : ctx->serialRunnables) mark(r);
    if (ctx->m3g) {
      mark(ctx->m3g->boundGraphicsRef);
      mark(ctx->m3g->boundTargetRef);
    }
  };
  vm.traceNativeRefs = [&vm](const JObject& obj,
                             const std::function<void(uint32_t)>& mark) {
    if (!obj.nativeData) return;
    const std::string& cn = obj.className;
    if (cn == "javax/microedition/lcdui/Form" ||
        cn == "javax/microedition/lcdui/List" ||
        cn == "javax/microedition/lcdui/TextBox" ||
        cn == "javax/microedition/lcdui/Alert" ||
        cn == "javax/microedition/lcdui/Canvas" ||
        cn == "javax/microedition/lcdui/game/GameCanvas" ||
        cn == "com/nokia/mid/ui/FullCanvas" ||
        vm.isSubclassOf(cn, "javax/microedition/lcdui/Displayable")) {
      auto* st = static_cast<LcduiScreenState*>(obj.nativeData.get());
      mark(st->listenerRef);
      mark(st->selectCommandRef);
      mark(st->alertNextDisplayableRef);
      for (const auto& c : st->commands) mark(c.cmdRef);
      for (uint32_t r : st->listItemRefs) mark(r);
      for (uint32_t r : st->listImages) mark(r);
      for (uint32_t r : st->formItemRefs) mark(r);
    } else if (cn == "javax/microedition/lcdui/StringItem" ||
               cn == "javax/microedition/lcdui/ImageItem" ||
               cn == "javax/microedition/lcdui/TextField" ||
               cn == "javax/microedition/lcdui/ChoiceGroup" ||
               cn == "javax/microedition/lcdui/Gauge" ||
               vm.isSubclassOf(cn, "javax/microedition/lcdui/Item")) {
      auto* is = static_cast<LcduiItemState*>(obj.nativeData.get());
      mark(is->imageRef);
      for (uint32_t r : is->choiceRefs) mark(r);
    } else if (cn == "javax/microedition/lcdui/game/Sprite" ||
               vm.isSubclassOf(cn, "javax/microedition/lcdui/game/Sprite")) {
      auto* sp = static_cast<SpriteNativeState*>(obj.nativeData.get());
      mark(sp->imageRef);
    } else if (cn == "javax/microedition/lcdui/game/TiledLayer" ||
               vm.isSubclassOf(cn, "javax/microedition/lcdui/game/TiledLayer")) {
      auto* tl = static_cast<TiledLayerNativeState*>(obj.nativeData.get());
      mark(tl->imageRef);
    } else if (cn == "javax/microedition/m3g/VertexBuffer") {
      auto* vb = static_cast<M3gVertexBufferData*>(obj.nativeData.get());
      mark(vb->positionsRef);
      mark(vb->normalsRef);
      mark(vb->colorsRef);
      mark(vb->texCoordsRef);
    } else if (cn == "javax/microedition/m3g/Mesh" ||
               cn == "javax/microedition/m3g/MorphingMesh" ||
               cn == "javax/microedition/m3g/SkinnedMesh") {
      auto* md = static_cast<M3gMeshData*>(obj.nativeData.get());
      mark(md->vertexBufferRef);
      for (uint32_t r : md->submeshRefs) mark(r);
      for (uint32_t r : md->appearanceRefs) mark(r);
      for (uint32_t r : md->childrenRefs) mark(r);
    }
  };

  // Initialize List.SELECT_COMMAND and AlertType.* static constants
  uint32_t selCmd = vm.allocObject("javax/microedition/lcdui/Command");
  if (JObject* co = vm.getObj(selCmd)) {
    co->setField("label", JValue::FromRef(vm.internString("")));
    co->setField("type", JValue::FromInt(1));  // SCREEN
    co->setField("priority", JValue::FromInt(0));
  }
  ctx->listSelectCommandRef = selCmd;
  vm.setStaticFieldVal("javax/microedition/lcdui/List", "SELECT_COMMAND",
                       "Ljavax/microedition/lcdui/Command;",
                       JValue::FromRef(selCmd));
  for (const char* atName :
       {"INFO", "WARNING", "ERROR", "ALARM", "CONFIRMATION"}) {
    uint32_t atRef = vm.allocObject("javax/microedition/lcdui/AlertType");
    vm.setStaticFieldVal("javax/microedition/lcdui/AlertType", atName,
                         "Ljavax/microedition/lcdui/AlertType;",
                         JValue::FromRef(atRef));
  }
  // -------------------------------------------------------------------------
  // javax.microedition.midlet.MIDlet
  // -------------------------------------------------------------------------
  vm.registerWildcardNative("javax/microedition/midlet/MIDlet", "<init>",
                            [ctx](Jvm&, JThread&, JValue* a) -> JValue {
                              ctx->midletRef = a[0].ref;
                              return JValue::Null();
                            });
  vm.registerNative("javax/microedition/midlet/MIDlet", "getAppProperty",
                    "(Ljava/lang/String;)Ljava/lang/String;",
                    [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
                      std::string key = v.readString(a[1].ref);
                      if (!ctx->suite) return JValue::Null();
                      std::string val = ctx->suite->getProperty(key);
                      if (val.empty()) return JValue::Null();
                      return JValue::FromRef(v.internString(val));
                    });
  vm.registerWildcardNative("javax/microedition/midlet/MIDlet", "notifyDestroyed",
                            [ctx](Jvm&, JThread&, JValue*) -> JValue {
                              ctx->midletDestroyed = true;
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/midlet/MIDlet", "notifyPaused",
                            [ctx](Jvm&, JThread&, JValue*) -> JValue {
                              ctx->midletPaused = true;
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/midlet/MIDlet", "resumeRequest",
                            [ctx](Jvm&, JThread&, JValue*) -> JValue {
                              ctx->midletPaused = false;
                              ctx->repaintPending = true;
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/midlet/MIDlet", "platformRequest",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromInt(0);
                            });
  vm.registerWildcardNative("javax/microedition/midlet/MIDlet", "checkPermission",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromInt(1);
                            });

  // -------------------------------------------------------------------------
  // javax.microedition.lcdui.Display
  // -------------------------------------------------------------------------
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "getDisplay",
                            [ctx](Jvm& v, JThread&, JValue*) -> JValue {
                              if (ctx->displayRef == 0) {
                                ctx->displayRef = v.allocObject(
                                    "javax/microedition/lcdui/Display");
                              }
                              return JValue::FromRef(ctx->displayRef);
                            });
  vm.registerNative(
      "javax/microedition/lcdui/Display", "setCurrent",
      "(Ljavax/microedition/lcdui/Displayable;)V",
      [ctx](Jvm& v, JThread& th, JValue* a) -> JValue {
        uint32_t nextRef = a[1].ref;
        if (nextRef == 0) return JValue::Null();
        uint32_t prevRef = ctx->currentDisplayableRef;
        if (prevRef != 0 && prevRef != nextRef &&
            isCanvasDisplayable(v, prevRef)) {
          JObject* po = v.getObj(prevRef);
          if (po) {
            auto [rc, rm] = v.resolveMethod(po->className, "hideNotify", "()V", false);
            if (rm && !rm->code.empty()) {
              v.invokeManagedSync(th, rc, rm, {JValue::FromRef(prevRef)});
            }
          }
        }
        JObject* no = v.getObj(nextRef);
        if (no && (no->className == "javax/microedition/lcdui/Alert" ||
                   v.isInstanceOf(nextRef, "javax/microedition/lcdui/Alert"))) {
          LcduiScreenState* st = ensureScreenState(v, nextRef);
          if (st) {
            if (st->alertNextDisplayableRef == 0 && prevRef != 0) {
              st->alertNextDisplayableRef = prevRef;
            }
            st->alertShownAtMs = Jvm::NowMs();
          }
        }
        ctx->currentDisplayableRef = nextRef;
        ctx->commandMenuOpen = false;
        ctx->repaintPending = true;
        if (isCanvasDisplayable(v, nextRef) && no) {
          auto [rc, rm] = v.resolveMethod(no->className, "showNotify", "()V", false);
          if (rm && !rm->code.empty()) {
            v.invokeManagedSync(th, rc, rm, {JValue::FromRef(nextRef)});
          }
        } else if (no && (no->className == "javax/microedition/lcdui/TextBox" ||
                          v.isInstanceOf(nextRef, "javax/microedition/lcdui/TextBox"))) {
          LcduiScreenState* st = ensureScreenState(v, nextRef);
          if (st) neoui_input_reset(st->textContent.c_str());
        }
        return JValue::Null();
      });
  vm.registerNative(
      "javax/microedition/lcdui/Display", "setCurrent",
      "(Ljavax/microedition/lcdui/Alert;Ljavax/microedition/lcdui/Displayable;)V",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        uint32_t alertRef = a[1].ref;
        uint32_t nextRef = a[2].ref;
        if (alertRef != 0) {
          LcduiScreenState* st = ensureScreenState(v, alertRef);
          if (st) {
            st->alertNextDisplayableRef = nextRef;
            st->alertShownAtMs = Jvm::NowMs();
          }
          ctx->currentDisplayableRef = alertRef;
        } else if (nextRef != 0) {
          ctx->currentDisplayableRef = nextRef;
        }
        ctx->commandMenuOpen = false;
        ctx->repaintPending = true;
        return JValue::Null();
      });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "setCurrentItem",
                            [ctx](Jvm&, JThread&, JValue*) -> JValue {
                              ctx->repaintPending = true;
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "getCurrent",
                            [ctx](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromRef(ctx->currentDisplayableRef);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "isColor",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromInt(1);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "numColors",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromInt(16777216);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "numAlphaLevels",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromInt(256);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "vibrate",
                            [](Jvm&, JThread&, JValue* a) -> JValue {
                              int ms = std::clamp(a[1].i, 0, 1500);
                              if (ms > 0) neoui_vibrate(ms);
                              return JValue::FromInt(1);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "flashBacklight",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::FromInt(1);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "callSerially",
                            [ctx](Jvm&, JThread&, JValue* a) -> JValue {
                              if (a[1].ref != 0) {
                                ctx->serialRunnables.push_back(a[1].ref);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Display", "getColor",
                            [ctx](Jvm&, JThread&, JValue* a) -> JValue {
                              if (!ctx->neoWin) return JValue::FromInt(0x222222);
                              const auto& sp = ctx->neoWin->theme.spec;
                              switch (a[1].i) {
                                case 0: return JValue::FromInt(static_cast<int32_t>(sp.bgMain));
                                case 1: return JValue::FromInt(static_cast<int32_t>(sp.fgMain));
                                case 2: return JValue::FromInt(static_cast<int32_t>(sp.selBg));
                                case 3: return JValue::FromInt(static_cast<int32_t>(sp.selFg));
                                case 4: return JValue::FromInt(static_cast<int32_t>(sp.border));
                                case 5: return JValue::FromInt(static_cast<int32_t>(sp.accent));
                                default: return JValue::FromInt(static_cast<int32_t>(sp.fgMain));
                              }
                            });

  // -------------------------------------------------------------------------
  // Displayable / Canvas / FullCanvas / GameCanvas
  // -------------------------------------------------------------------------
  auto registerDisplayableMethods = [ctx](Jvm& v, const std::string& cls) {
    v.registerWildcardNative(cls, "<init>",
                             [](Jvm& vmRef, JThread&, JValue* a) -> JValue {
                               ensureScreenState(vmRef, a[0].ref);
                               return JValue::Null();
                             });
    v.registerWildcardNative(cls, "getWidth",
                             [ctx](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::FromInt(ctx->canvasFb.width);
                             });
    v.registerWildcardNative(cls, "getHeight",
                             [ctx](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::FromInt(ctx->canvasFb.height);
                             });
    v.registerWildcardNative(cls, "isDoubleBuffered",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::FromInt(1);
                             });
    v.registerWildcardNative(cls, "hasPointerEvents",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::FromInt(0);
                             });
    v.registerWildcardNative(cls, "hasPointerMotionEvents",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::FromInt(0);
                             });
    v.registerWildcardNative(cls, "hasRepeatEvents",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::FromInt(1);
                             });
    v.registerWildcardNative(cls, "isShown",
                             [ctx](Jvm&, JThread&, JValue* a) -> JValue {
                               return JValue::FromInt(
                                   a[0].ref == ctx->currentDisplayableRef ? 1 : 0);
                             });
    v.registerWildcardNative(cls, "setFullScreenMode",
                             [ctx](Jvm& vmRef, JThread&, JValue* a) -> JValue {
                               LcduiScreenState* st = ensureScreenState(vmRef, a[0].ref);
                               if (st) st->fullScreen = (a[1].i != 0);
                               ctx->repaintPending = true;
                               return JValue::Null();
                             });
    v.registerWildcardNative(cls, "repaint",
                             [ctx](Jvm&, JThread&, JValue*) -> JValue {
                               ctx->repaintPending = true;
                               return JValue::Null();
                             });
    v.registerWildcardNative(
        cls, "serviceRepaints",
        [ctx](Jvm& vmRef, JThread&, JValue*) -> JValue {
          uint32_t dispRef = ctx->currentDisplayableRef;
          if (!ctx->inPaint && dispRef != 0 &&
              isCanvasDisplayable(vmRef, dispRef)) {
            JObject* dispObj = vmRef.getObj(dispRef);
            if (dispObj) {
              ctx->inPaint = true;
              ctx->repaintPending = false;
              JObject* gObj = vmRef.getObj(ctx->sharedGraphicsRef);
              if (gObj && gObj->nativeData) {
                auto* gs =
                    static_cast<NativeGraphicsState*>(gObj->nativeData.get());
                gs->resetTarget(&ctx->canvasFb);
              }
              auto [rc, rm] = vmRef.resolveMethod(
                  dispObj->className, "paint",
                  "(Ljavax/microedition/lcdui/Graphics;)V", false);
              if (rm && !rm->code.empty()) {
                JThread paintTh;
                vmRef.invokeManagedSync(
                    paintTh, rc, rm,
                    {JValue::FromRef(dispRef),
                     JValue::FromRef(ctx->sharedGraphicsRef)},
                    25000000);
              }
              ctx->inPaint = false;
              ctx->paintedInStep = true;
              return JValue::Null();
            }
          }
          ctx->repaintPending = true;
          return JValue::Null();
        });
    v.registerWildcardNative(cls, "setTitle",
                             [ctx](Jvm& vmRef, JThread&, JValue* a) -> JValue {
                               LcduiScreenState* st = ensureScreenState(vmRef, a[0].ref);
                               if (st) st->title = vmRef.readString(a[1].ref);
                               ctx->repaintPending = true;
                               return JValue::Null();
                             });
    v.registerWildcardNative(cls, "getTitle",
                             [](Jvm& vmRef, JThread&, JValue* a) -> JValue {
                               LcduiScreenState* st = ensureScreenState(vmRef, a[0].ref);
                               return JValue::FromRef(
                                   vmRef.internString(st ? st->title : ""));
                             });
    v.registerWildcardNative(cls, "setTicker",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::Null();
                             });
    v.registerWildcardNative(cls, "getTicker",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::Null();
                             });
    v.registerWildcardNative(
        cls, "addCommand",
        [ctx](Jvm& vmRef, JThread&, JValue* a) -> JValue {
          LcduiScreenState* st = ensureScreenState(vmRef, a[0].ref);
          JObject* cmdObj = vmRef.getObj(a[1].ref);
          if (st && cmdObj) {
            for (const auto& c : st->commands) {
              if (c.cmdRef == a[1].ref) return JValue::Null();
            }
            LcduiCommandInfo ci;
            ci.cmdRef = a[1].ref;
            ci.label = vmRef.readString(cmdObj->getField("label").ref);
            ci.type = cmdObj->getField("type").i;
            ci.priority = cmdObj->getField("priority").i;
            st->commands.push_back(ci);
            ctx->repaintPending = true;
          }
          return JValue::Null();
        });
    v.registerWildcardNative(
        cls, "removeCommand",
        [ctx](Jvm& vmRef, JThread&, JValue* a) -> JValue {
          LcduiScreenState* st = ensureScreenState(vmRef, a[0].ref);
          if (st) {
            std::erase_if(st->commands, [&](const LcduiCommandInfo& ci) {
              return ci.cmdRef == a[1].ref;
            });
            ctx->repaintPending = true;
          }
          return JValue::Null();
        });
    v.registerWildcardNative(
        cls, "setCommandListener",
        [](Jvm& vmRef, JThread&, JValue* a) -> JValue {
          LcduiScreenState* st = ensureScreenState(vmRef, a[0].ref);
          if (st) st->listenerRef = a[1].ref;
          return JValue::Null();
        });
    v.registerWildcardNative(
        cls, "getGameAction",
        [](Jvm&, JThread&, JValue* a) -> JValue {
          int kc = a[1].i;
          switch (kc) {
            case -1: case 50: /* '2' */ return JValue::FromInt(1);  // UP
            case -2: case 56: /* '8' */ return JValue::FromInt(6);  // DOWN
            case -3: case 52: /* '4' */ return JValue::FromInt(2);  // LEFT
            case -4: case 54: /* '6' */ return JValue::FromInt(5);  // RIGHT
            case -5: case 53: /* '5' */ return JValue::FromInt(8);  // FIRE
            case 49: /* '1' */ return JValue::FromInt(9);           // GAME_A
            case 51: /* '3' */ return JValue::FromInt(10);          // GAME_B
            case 55: /* '7' */ return JValue::FromInt(11);          // GAME_C
            case 57: /* '9' */ return JValue::FromInt(12);          // GAME_D
            default: return JValue::FromInt(0);
          }
        });
    v.registerWildcardNative(
        cls, "getKeyCode",
        [](Jvm&, JThread&, JValue* a) -> JValue {
          switch (a[1].i) {
            case 1: return JValue::FromInt(-1);
            case 6: return JValue::FromInt(-2);
            case 2: return JValue::FromInt(-3);
            case 5: return JValue::FromInt(-4);
            case 8: return JValue::FromInt(-5);
            case 9: return JValue::FromInt(49);
            case 10: return JValue::FromInt(51);
            case 11: return JValue::FromInt(55);
            case 12: return JValue::FromInt(57);
            default: return JValue::FromInt(0);
          }
        });
    v.registerWildcardNative(
        cls, "getKeyName",
        [](Jvm& vmRef, JThread&, JValue* a) -> JValue {
          int kc = a[1].i;
          if (kc >= 48 && kc <= 57) {
            char b[2] = {static_cast<char>(kc), 0};
            return JValue::FromRef(vmRef.internString(b));
          }
          switch (kc) {
            case -1: return JValue::FromRef(vmRef.internString("UP"));
            case -2: return JValue::FromRef(vmRef.internString("DOWN"));
            case -3: return JValue::FromRef(vmRef.internString("LEFT"));
            case -4: return JValue::FromRef(vmRef.internString("RIGHT"));
            case -5: return JValue::FromRef(vmRef.internString("SELECT"));
            case -6: return JValue::FromRef(vmRef.internString("SOFT1"));
            case -7: return JValue::FromRef(vmRef.internString("SOFT2"));
            case 42: return JValue::FromRef(vmRef.internString("STAR"));
            case 35: return JValue::FromRef(vmRef.internString("POUND"));
            default: return JValue::FromRef(vmRef.internString("KEY"));
          }
        });
    v.registerWildcardNative(cls, "showNotify",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::Null();
                             });
    v.registerWildcardNative(cls, "hideNotify",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::Null();
                             });
    v.registerWildcardNative(cls, "sizeChanged",
                             [](Jvm&, JThread&, JValue*) -> JValue {
                               return JValue::Null();
                             });
  };

  registerDisplayableMethods(vm, "javax/microedition/lcdui/Displayable");
  registerDisplayableMethods(vm, "javax/microedition/lcdui/Canvas");
  registerDisplayableMethods(vm, "com/nokia/mid/ui/FullCanvas");
  registerDisplayableMethods(vm, "javax/microedition/lcdui/game/GameCanvas");
  registerDisplayableMethods(vm, "javax/microedition/lcdui/Screen");

  // GameCanvas specific methods
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/GameCanvas", "getGraphics",
      [ctx](Jvm& v, JThread&, JValue*) -> JValue {
        return JValue::FromRef(
            createGraphicsForSurface(v, &ctx->gameCanvasBuffer));
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/GameCanvas", "getKeyStates",
      [ctx](Jvm&, JThread&, JValue*) -> JValue {
        return JValue::FromInt(ctx->latchedKeyStates);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/GameCanvas", "flushGraphics",
      [ctx](Jvm&, JThread&, JValue*) -> JValue {
        ctx->canvasFb.maxDrawnX = ctx->gameCanvasBuffer.maxDrawnX;
        ctx->canvasFb.maxDrawnY = ctx->gameCanvasBuffer.maxDrawnY;
        ctx->canvasFb.pixels = ctx->gameCanvasBuffer.pixels;
        ctx->repaintPending = true;
        return JValue::Null();
      });

  // -------------------------------------------------------------------------
  // javax.microedition.lcdui.Command
  // -------------------------------------------------------------------------
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Command", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* obj = v.getObj(a[0].ref);
        if (obj) {
          obj->setField("label", a[1]);
          // (String label, int type, int priority) or (String short, String long, int type, int priority)
          if (a[2].ref != 0 && a[2].i > 16) {
            obj->setField("longLabel", a[2]);
            obj->setField("type", a[3]);
            obj->setField("priority", a[4]);
          } else {
            obj->setField("type", a[2]);
            obj->setField("priority", a[3]);
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Command", "getLabel",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* obj = v.getObj(a[0].ref);
        return obj ? obj->getField("label") : JValue::FromRef(v.internString(""));
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Command", "getLongLabel",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* obj = v.getObj(a[0].ref);
        return obj ? obj->getField("label") : JValue::FromRef(v.internString(""));
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Command", "getCommandType",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* obj = v.getObj(a[0].ref);
        return obj ? obj->getField("type") : JValue::FromInt(1);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Command", "getPriority",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* obj = v.getObj(a[0].ref);
        return obj ? obj->getField("priority") : JValue::FromInt(1);
      });

  // -------------------------------------------------------------------------
  // javax.microedition.lcdui.Font
  // -------------------------------------------------------------------------
  auto makeFontObj = [](Jvm& v, int face, int style, int size) -> uint32_t {
    uint32_t ref = v.allocObject("javax/microedition/lcdui/Font");
    JObject* fo = v.getObj(ref);
    if (fo) {
      fo->setField("face", JValue::FromInt(face));
      fo->setField("style", JValue::FromInt(style));
      fo->setField("size", JValue::FromInt(size));
    }
    return ref;
  };
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getDefaultFont",
                            [makeFontObj](Jvm& v, JThread&, JValue*) -> JValue {
                              return JValue::FromRef(makeFontObj(v, 0, 0, 0));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getFont",
                            [makeFontObj](Jvm& v, JThread&, JValue* a) -> JValue {
                              // getFont(int fontSpecifier) or getFont(int face, int style, int size)
                              return JValue::FromRef(
                                  makeFontObj(v, a[0].i, a[1].i, a[2].i));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getHeight",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              int sz = fo ? fo->getField("size").i : 0;
                              return JValue::FromInt(
                                  NativeGraphicsState::FontPixelHeight(sz));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getBaselinePosition",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              int sz = fo ? fo->getField("size").i : 0;
                              return JValue::FromInt(
                                  NativeGraphicsState::FontPixelHeight(sz) - 2);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "stringWidth",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              int sz = fo ? fo->getField("size").i : 0;
                              int st = fo ? fo->getField("style").i : 0;
                              std::string s = v.readString(a[1].ref);
                              return JValue::FromInt(
                                  NativeGraphicsState::MeasureTextWidth(s, sz, st));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "substringWidth",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              int sz = fo ? fo->getField("size").i : 0;
                              int st = fo ? fo->getField("style").i : 0;
                              std::string s = v.readString(a[1].ref);
                              int off = std::clamp(a[2].i, 0, static_cast<int>(s.size()));
                              int len = std::clamp(a[3].i, 0, static_cast<int>(s.size()) - off);
                              return JValue::FromInt(
                                  NativeGraphicsState::MeasureTextWidth(
                                      s.substr(off, len), sz, st));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "charWidth",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              int sz = fo ? fo->getField("size").i : 0;
                              int st = fo ? fo->getField("style").i : 0;
                              std::string s(1, static_cast<char>(a[1].i));
                              return JValue::FromInt(
                                  NativeGraphicsState::MeasureTextWidth(s, sz, st));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "charsWidth",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              int sz = fo ? fo->getField("size").i : 0;
                              int st = fo ? fo->getField("style").i : 0;
                              JObject* chArr = v.getObj(a[1].ref);
                              if (!chArr) return JValue::FromInt(0);
                              int off = std::clamp(a[2].i, 0, static_cast<int>(chArr->charArr.size()));
                              int len = std::clamp(a[3].i, 0, static_cast<int>(chArr->charArr.size()) - off);
                              std::string s;
                              for (int i = 0; i < len; ++i) {
                                s.push_back(static_cast<char>(chArr->charArr[off + i] & 0xFF));
                              }
                              return JValue::FromInt(
                                  NativeGraphicsState::MeasureTextWidth(s, sz, st));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getSize",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              return JValue::FromInt(fo ? fo->getField("size").i : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getStyle",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              return JValue::FromInt(fo ? fo->getField("style").i : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Font", "getFace",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* fo = v.getObj(a[0].ref);
                              return JValue::FromInt(fo ? fo->getField("face").i : 0);
                            });

  // -------------------------------------------------------------------------
  // javax.microedition.lcdui.Image
  // -------------------------------------------------------------------------
  vm.registerNative("javax/microedition/lcdui/Image", "createImage",
                    "(II)Ljavax/microedition/lcdui/Image;",
                    [](Jvm& v, JThread&, JValue* a) -> JValue {
                      int w = std::max(1, a[0].i);
                      int h = std::max(1, a[1].i);
                      auto surf = std::make_shared<NativeImageSurface>(
                          w, h, true, 0xFFFFFFFFu);
                      return JValue::FromRef(createImageObjectFromSurface(v, surf));
                    });
  vm.registerNative(
      "javax/microedition/lcdui/Image", "createImage",
      "(Ljava/lang/String;)Ljavax/microedition/lcdui/Image;",
      [ctx](Jvm& v, JThread& th, JValue* a) -> JValue {
        std::string name = v.readString(a[0].ref);
        std::vector<uint8_t> bytes;
        if (!ctx->jar || !ctx->jar->extractEntry(name, &bytes)) {
          th.pendingExceptionRef =
              v.allocObject("java/io/IOException", "Image not found: " + name);
          return JValue::Null();
        }
        auto surf = std::make_shared<NativeImageSurface>();
        if (!NativeImageSurface::DecodeFromMemory(bytes.data(), bytes.size(),
                                                  surf.get())) {
          surf = std::make_shared<NativeImageSurface>(16, 16, false, 0xFFFF00FFu);
        }
        return JValue::FromRef(createImageObjectFromSurface(v, surf));
      });
  vm.registerNative(
      "javax/microedition/lcdui/Image", "createImage",
      "([BII)Ljavax/microedition/lcdui/Image;",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* arr = v.getObj(a[0].ref);
        auto surf = std::make_shared<NativeImageSurface>(16, 16, false, 0xFFFFFFFFu);
        if (arr && a[1].i >= 0 && a[2].i > 0 &&
            static_cast<size_t>(a[1].i + a[2].i) <= arr->byteArr.size()) {
          NativeImageSurface::DecodeFromMemory(
              reinterpret_cast<const uint8_t*>(arr->byteArr.data() + a[1].i),
              static_cast<size_t>(a[2].i), surf.get());
        }
        return JValue::FromRef(createImageObjectFromSurface(v, surf));
      });
  vm.registerNative(
      "javax/microedition/lcdui/Image", "createImage",
      "(Ljava/io/InputStream;)Ljavax/microedition/lcdui/Image;",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* isObj = v.getObj(a[0].ref);
        auto surf = std::make_shared<NativeImageSurface>(16, 16, false, 0xFFFFFFFFu);
        if (isObj && isObj->nativeData) {
          auto* st = static_cast<NativeInputStream*>(isObj->nativeData.get());
          if (st->pos < st->data.size()) {
            NativeImageSurface::DecodeFromMemory(
                st->data.data() + st->pos, st->data.size() - st->pos, surf.get());
            st->pos = st->data.size();
          }
        }
        return JValue::FromRef(createImageObjectFromSurface(v, surf));
      });
  vm.registerNative(
      "javax/microedition/lcdui/Image", "createImage",
      "(Ljavax/microedition/lcdui/Image;IIIII)Ljavax/microedition/lcdui/Image;",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* srcObj = v.getObj(a[0].ref);
        int x = a[1].i, y = a[2].i, w = std::max(1, a[3].i),
            h = std::max(1, a[4].i), transform = a[5].i;
        bool swapWH = (transform >= 4 && transform <= 7);
        int outW = swapWH ? h : w;
        int outH = swapWH ? w : h;
        auto dst = std::make_shared<NativeImageSurface>(outW, outH, false, 0x00000000u);
        if (srcObj && srcObj->nativeData) {
          auto* src = static_cast<NativeImageSurface*>(srcObj->nativeData.get());
          NativeGraphicsState g;
          g.resetTarget(dst.get());
          g.drawRegion(*src, x, y, w, h, transform, 0, 0, 20);
        }
        return JValue::FromRef(createImageObjectFromSurface(v, dst));
      });
  vm.registerNative(
      "javax/microedition/lcdui/Image", "createRGBImage",
      "([IIIZ)Ljavax/microedition/lcdui/Image;",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* arr = v.getObj(a[0].ref);
        int w = std::max(1, a[1].i);
        int h = std::max(1, a[2].i);
        bool alpha = (a[3].i != 0);
        auto surf = std::make_shared<NativeImageSurface>(w, h, false, 0x00000000u);
        if (arr) {
          size_t count = std::min(surf->pixels.size(), arr->intArr.size());
          for (size_t i = 0; i < count; ++i) {
            uint32_t px = static_cast<uint32_t>(arr->intArr[i]);
            if (!alpha) px |= 0xFF000000u;
            surf->pixels[i] = px;
          }
        }
        return JValue::FromRef(createImageObjectFromSurface(v, surf));
      });
  vm.registerWildcardNative("javax/microedition/lcdui/Image", "getWidth",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* io = v.getObj(a[0].ref);
                              if (io && io->nativeData) {
                                return JValue::FromInt(
                                    static_cast<NativeImageSurface*>(io->nativeData.get())->width);
                              }
                              return JValue::FromInt(16);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Image", "getHeight",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* io = v.getObj(a[0].ref);
                              if (io && io->nativeData) {
                                return JValue::FromInt(
                                    static_cast<NativeImageSurface*>(io->nativeData.get())->height);
                              }
                              return JValue::FromInt(16);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Image", "isMutable",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              JObject* io = v.getObj(a[0].ref);
                              if (io && io->nativeData) {
                                return JValue::FromInt(
                                    static_cast<NativeImageSurface*>(io->nativeData.get())->isMutable ? 1 : 0);
                              }
                              return JValue::FromInt(0);
                            });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Image", "getGraphics",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* io = v.getObj(a[0].ref);
        if (!io || !io->nativeData) return JValue::Null();
        auto* surf = static_cast<NativeImageSurface*>(io->nativeData.get());
        return JValue::FromRef(createGraphicsForSurface(v, surf));
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Image", "getRGB",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        // getRGB(int[] rgbData, int offset, int scanlength, int x, int y, int width, int height)
        JObject* io = v.getObj(a[0].ref);
        JObject* outArr = v.getObj(a[1].ref);
        if (!io || !io->nativeData || !outArr) return JValue::Null();
        auto* surf = static_cast<NativeImageSurface*>(io->nativeData.get());
        int offset = a[2].i, scanlen = a[3].i, x = a[4].i, y = a[5].i,
            w = a[6].i, h = a[7].i;
        for (int row = 0; row < h; ++row) {
          for (int col = 0; col < w; ++col) {
            int sx = x + col, sy = y + row;
            int dstIdx = offset + row * scanlen + col;
            if (sx >= 0 && sy >= 0 && sx < surf->width && sy < surf->height &&
                dstIdx >= 0 &&
                static_cast<size_t>(dstIdx) < outArr->intArr.size()) {
              outArr->intArr[dstIdx] = static_cast<int32_t>(
                  surf->pixels[static_cast<size_t>(sy) * surf->width + sx]);
            }
          }
        }
        return JValue::Null();
      });

  // -------------------------------------------------------------------------
  // javax.microedition.lcdui.Graphics & Nokia DirectGraphics
  // -------------------------------------------------------------------------
  auto getGraphicsState = [ctx](Jvm& v, uint32_t ref) -> NativeGraphicsState* {
    JObject* go = v.getObj(ref);
    if (!go) return nullptr;
    if (!go->nativeData) {
      auto st = std::make_shared<NativeGraphicsState>();
      st->resetTarget(&ctx->canvasFb);
      go->nativeData = st;
    }
    return static_cast<NativeGraphicsState*>(go->nativeData.get());
  };

  vm.registerNative("javax/microedition/lcdui/Graphics", "setColor", "(I)V",
                    [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                      if (auto* g = getGraphicsState(v, a[0].ref)) {
                        g->colorArgb = 0xFF000000u | (static_cast<uint32_t>(a[1].i) & 0xFFFFFFu);
                      }
                      return JValue::Null();
                    });
  vm.registerNative("javax/microedition/lcdui/Graphics", "setColor", "(III)V",
                    [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                      if (auto* g = getGraphicsState(v, a[0].ref)) {
                        uint32_t r = static_cast<uint32_t>(std::clamp(a[1].i, 0, 255));
                        uint32_t gr = static_cast<uint32_t>(std::clamp(a[2].i, 0, 255));
                        uint32_t b = static_cast<uint32_t>(std::clamp(a[3].i, 0, 255));
                        g->colorArgb = 0xFF000000u | (r << 16) | (gr << 8) | b;
                      }
                      return JValue::Null();
                    });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getColor",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(
                                  g ? static_cast<int32_t>(g->colorArgb & 0xFFFFFFu) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getRedComponent",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? ((g->colorArgb >> 16) & 0xFF) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getGreenComponent",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? ((g->colorArgb >> 8) & 0xFF) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getBlueComponent",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? (g->colorArgb & 0xFF) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "setGrayScale",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                uint32_t gr = static_cast<uint32_t>(std::clamp(a[1].i, 0, 255));
                                g->colorArgb = 0xFF000000u | (gr << 16) | (gr << 8) | gr;
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "setFont",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->fontRef = a[1].ref;
                                JObject* fo = v.getObj(a[1].ref);
                                if (fo) {
                                  g->fontSize = fo->getField("size").i;
                                  g->fontStyle = fo->getField("style").i;
                                }
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getFont",
                            [getGraphicsState, makeFontObj](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              if (g && g->fontRef != 0) return JValue::FromRef(g->fontRef);
                              return JValue::FromRef(makeFontObj(v, 0, 0, 0));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "setStrokeStyle",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->strokeStyle = a[1].i;
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getStrokeStyle",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? g->strokeStyle : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "translate",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->transX += a[1].i;
                                g->transY += a[2].i;
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getTranslateX",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? g->transX : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getTranslateY",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? g->transY : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "setClip",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->clipX = a[1].i + g->transX;
                                g->clipY = a[2].i + g->transY;
                                g->clipW = std::max(0, a[3].i);
                                g->clipH = std::max(0, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "clipRect",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                int nx1 = std::max(g->clipX, a[1].i + g->transX);
                                int ny1 = std::max(g->clipY, a[2].i + g->transY);
                                int nx2 = std::min(g->clipX + g->clipW,
                                                   a[1].i + g->transX + a[3].i);
                                int ny2 = std::min(g->clipY + g->clipH,
                                                   a[2].i + g->transY + a[4].i);
                                g->clipX = nx1;
                                g->clipY = ny1;
                                g->clipW = std::max(0, nx2 - nx1);
                                g->clipH = std::max(0, ny2 - ny1);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getClipX",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? (g->clipX - g->transX) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getClipY",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? (g->clipY - g->transY) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getClipWidth",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? g->clipW : 240);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "getClipHeight",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              return JValue::FromInt(g ? g->clipH : 320);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "fillRect",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->fillRect(a[1].i, a[2].i, a[3].i, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawRect",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->drawRect(a[1].i, a[2].i, a[3].i, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawRoundRect",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->drawRoundRect(a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "fillRoundRect",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->fillRoundRect(a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawArc",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->drawArc(a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "fillArc",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->fillArc(a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawLine",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->drawLine(a[1].i, a[2].i, a[3].i, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "fillTriangle",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->fillTriangle(a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawString",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                g->drawString(v.readString(a[1].ref), a[2].i, a[3].i, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawSubstring",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                std::string s = v.readString(a[1].ref);
                                int off = std::clamp(a[2].i, 0, static_cast<int>(s.size()));
                                int len = std::clamp(a[3].i, 0, static_cast<int>(s.size()) - off);
                                g->drawString(s.substr(off, len), a[4].i, a[5].i, a[6].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawChar",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                std::string s(1, static_cast<char>(a[1].i & 0xFF));
                                g->drawString(s, a[2].i, a[3].i, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawChars",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              if (auto* g = getGraphicsState(v, a[0].ref)) {
                                JObject* arr = v.getObj(a[1].ref);
                                if (arr) {
                                  int off = std::clamp(a[2].i, 0, static_cast<int>(arr->charArr.size()));
                                  int len = std::clamp(a[3].i, 0, static_cast<int>(arr->charArr.size()) - off);
                                  std::string s;
                                  for (int i = 0; i < len; ++i) {
                                    s.push_back(static_cast<char>(arr->charArr[off + i] & 0xFF));
                                  }
                                  g->drawString(s, a[4].i, a[5].i, a[6].i);
                                }
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawImage",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              JObject* io = v.getObj(a[1].ref);
                              if (g && io && io->nativeData) {
                                auto* surf = static_cast<NativeImageSurface*>(io->nativeData.get());
                                g->drawImage(*surf, a[2].i, a[3].i, a[4].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Graphics", "drawRegion",
                            [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
                              auto* g = getGraphicsState(v, a[0].ref);
                              JObject* io = v.getObj(a[1].ref);
                              if (g && io && io->nativeData) {
                                auto* surf = static_cast<NativeImageSurface*>(io->nativeData.get());
                                g->drawRegion(*surf, a[2].i, a[3].i, a[4].i, a[5].i,
                                              a[6].i, a[7].i, a[8].i, a[9].i);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Graphics", "drawRGB",
      [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
        // drawRGB(int[] rgbData, int offset, int scanlength, int x, int y, int width, int height, boolean processAlpha)
        auto* g = getGraphicsState(v, a[0].ref);
        JObject* arr = v.getObj(a[1].ref);
        if (!g || !arr) return JValue::Null();
        int offset = a[2].i, scanlen = a[3].i, x = a[4].i, y = a[5].i,
            w = a[6].i, h = a[7].i;
        bool alpha = (a[8].i != 0);
        for (int row = 0; row < h; ++row) {
          for (int col = 0; col < w; ++col) {
            int idx = offset + row * scanlen + col;
            if (idx >= 0 && static_cast<size_t>(idx) < arr->intArr.size()) {
              uint32_t px = static_cast<uint32_t>(arr->intArr[idx]);
              if (!alpha) px |= 0xFF000000u;
              g->putClipped(x + g->transX + col, y + g->transY + row, px);
            }
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Graphics", "copyArea",
      [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
        auto* g = getGraphicsState(v, a[0].ref);
        if (g && g->target) {
          NativeImageSurface copy = *g->target;
          g->drawRegion(copy, a[1].i, a[2].i, a[3].i, a[4].i, 0,
                        a[5].i, a[6].i, a[7].i);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Graphics", "getDisplayColor",
      [](Jvm&, JThread&, JValue* a) -> JValue {
        return JValue::FromInt(a[1].i & 0x00FFFFFF);
      });

  // com.nokia.mid.ui.DirectUtils / DirectGraphics
  vm.registerWildcardNative(
      "com/nokia/mid/ui/DirectUtils", "getDirectGraphics",
      [](Jvm&, JThread&, JValue* a) -> JValue { return a[0]; });
  vm.registerWildcardNative(
      "com/nokia/mid/ui/DirectUtils", "createImage",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        if (a[0].ref != 0 && v.getObj(a[0].ref)) {
          // createImage(byte[] imageData, int imageOffset, int imageLength)
          JObject* arr = v.getObj(a[0].ref);
          auto surf = std::make_shared<NativeImageSurface>(16, 16, true, 0xFFFFFFFFu);
          if (arr && a[1].i >= 0 && a[2].i > 0 &&
              static_cast<size_t>(a[1].i + a[2].i) <= arr->byteArr.size()) {
            NativeImageSurface::DecodeFromMemory(
                reinterpret_cast<const uint8_t*>(arr->byteArr.data() + a[1].i),
                static_cast<size_t>(a[2].i), surf.get());
          }
          return JValue::FromRef(createImageObjectFromSurface(v, surf));
        }
        int w = std::max(1, a[0].i), h = std::max(1, a[1].i);
        uint32_t col = static_cast<uint32_t>(a[2].i);
        auto surf = std::make_shared<NativeImageSurface>(w, h, true, col);
        return JValue::FromRef(createImageObjectFromSurface(v, surf));
      });
  for (const char* dgCls :
       {"com/nokia/mid/ui/DirectGraphics",
        "javax/microedition/lcdui/Graphics"}) {
    vm.registerWildcardNative(
        dgCls, "setARGBColor",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          if (auto* g = getGraphicsState(v, a[0].ref)) {
            g->colorArgb = static_cast<uint32_t>(a[1].i);
          }
          return JValue::Null();
        });
    vm.registerWildcardNative(
        dgCls, "getAlphaComponent",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          auto* g = getGraphicsState(v, a[0].ref);
          return JValue::FromInt(
              g ? static_cast<int32_t>((g->colorArgb >> 24) & 0xFFu) : 255);
        });
    vm.registerWildcardNative(
        dgCls, "getNativePixelFormat",
        [](Jvm&, JThread&, JValue*) -> JValue {
          return JValue::FromInt(8888);  // TYPE_INT_8888_ARGB
        });
    vm.registerWildcardNative(
        dgCls, "drawTriangle",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          if (auto* g = getGraphicsState(v, a[0].ref)) {
            if (a[7].i != 0) g->colorArgb = static_cast<uint32_t>(a[7].i);
            g->drawLine(a[1].i, a[2].i, a[3].i, a[4].i);
            g->drawLine(a[3].i, a[4].i, a[5].i, a[6].i);
            g->drawLine(a[5].i, a[6].i, a[1].i, a[2].i);
          }
          return JValue::Null();
        });
    vm.registerWildcardNative(
        dgCls, "fillTriangle",
        [getGraphicsState, dgCls](Jvm& v, JThread&, JValue* a) -> JValue {
          if (auto* g = getGraphicsState(v, a[0].ref)) {
            if (a[7].i != 0 && dgCls[0] == 'c') {
              g->colorArgb = static_cast<uint32_t>(a[7].i);
            }
            g->fillTriangle(a[1].i, a[2].i, a[3].i, a[4].i, a[5].i, a[6].i);
          }
          return JValue::Null();
        });
    vm.registerWildcardNative(
        dgCls, "drawPolygon",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          auto* g = getGraphicsState(v, a[0].ref);
          JObject* xArr = v.getObj(a[1].ref);
          JObject* yArr = v.getObj(a[3].ref);
          if (!g || !xArr || !yArr) return JValue::Null();
          int xOff = a[2].i, yOff = a[4].i, n = a[5].i;
          g->colorArgb = static_cast<uint32_t>(a[6].i);
          for (int i = 0; i < n; ++i) {
            int j = (i + 1) % n;
            if (xOff + i >= 0 && yOff + i >= 0 && xOff + j >= 0 &&
                yOff + j >= 0 &&
                static_cast<size_t>(xOff + i) < xArr->intArr.size() &&
                static_cast<size_t>(yOff + i) < yArr->intArr.size() &&
                static_cast<size_t>(xOff + j) < xArr->intArr.size() &&
                static_cast<size_t>(yOff + j) < yArr->intArr.size()) {
              g->drawLine(xArr->intArr[xOff + i], yArr->intArr[yOff + i],
                          xArr->intArr[xOff + j], yArr->intArr[yOff + j]);
            }
          }
          return JValue::Null();
        });
    vm.registerWildcardNative(
        dgCls, "fillPolygon",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          auto* g = getGraphicsState(v, a[0].ref);
          JObject* xArr = v.getObj(a[1].ref);
          JObject* yArr = v.getObj(a[3].ref);
          if (!g || !xArr || !yArr) return JValue::Null();
          int xOff = a[2].i, yOff = a[4].i, n = a[5].i;
          g->colorArgb = static_cast<uint32_t>(a[6].i);
          for (int i = 1; i + 1 < n; ++i) {
            if (xOff + i + 1 < static_cast<int>(xArr->intArr.size()) &&
                yOff + i + 1 < static_cast<int>(yArr->intArr.size())) {
              g->fillTriangle(xArr->intArr[xOff], yArr->intArr[yOff],
                              xArr->intArr[xOff + i], yArr->intArr[yOff + i],
                              xArr->intArr[xOff + i + 1],
                              yArr->intArr[yOff + i + 1]);
            }
          }
          return JValue::Null();
        });
    vm.registerWildcardNative(
        dgCls, "drawPixels",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          auto* g = getGraphicsState(v, a[0].ref);
          JObject* arr = v.getObj(a[1].ref);
          if (!g || !arr) return JValue::Null();
          bool trans = (a[2].i != 0);
          int offset = a[3].i, scanlen = a[4].i, x = a[5].i, y = a[6].i;
          int w = a[7].i, h = a[8].i, manip = a[9].i, fmt = a[10].i;
          bool flipX = (manip & 8192) != 0;
          bool flipY = (manip & 16384) != 0;
          int rot = manip & 0x1FFF;
          if (rot == 180) {
            flipX = !flipX;
            flipY = !flipY;
          }
          for (int row = 0; row < h; ++row) {
            int sRow = flipY ? (h - 1 - row) : row;
            for (int col = 0; col < w; ++col) {
              int sCol = flipX ? (w - 1 - col) : col;
              int idx = offset + sRow * scanlen + sCol;
              if (idx < 0) continue;
              uint32_t argb = 0;
              if (arr->arrayKind == ArrayKind::Int &&
                  static_cast<size_t>(idx) < arr->intArr.size()) {
                argb = static_cast<uint32_t>(arr->intArr[idx]);
                if (!trans || fmt == 888) argb |= 0xFF000000u;
              } else if (arr->arrayKind == ArrayKind::Short &&
                         static_cast<size_t>(idx) < arr->shortArr.size()) {
                uint16_t spx = static_cast<uint16_t>(arr->shortArr[idx]);
                if (fmt == 565) {
                  uint32_t r = ((spx >> 11) & 0x1Fu) * 255u / 31u;
                  uint32_t gr = ((spx >> 5) & 0x3Fu) * 255u / 63u;
                  uint32_t b = (spx & 0x1Fu) * 255u / 31u;
                  argb = 0xFF000000u | (r << 16) | (gr << 8) | b;
                } else if (fmt == 1555) {
                  uint32_t al = (!trans || (spx & 0x8000u)) ? 255u : 0u;
                  uint32_t r = ((spx >> 10) & 0x1Fu) * 255u / 31u;
                  uint32_t gr = ((spx >> 5) & 0x1Fu) * 255u / 31u;
                  uint32_t b = (spx & 0x1Fu) * 255u / 31u;
                  argb = (al << 24) | (r << 16) | (gr << 8) | b;
                } else {
                  // 4444 or 444
                  uint32_t al = (!trans || fmt == 444)
                                    ? 255u
                                    : (((spx >> 12) & 0xFu) * 17u);
                  uint32_t r = ((spx >> 8) & 0xFu) * 17u;
                  uint32_t gr = ((spx >> 4) & 0xFu) * 17u;
                  uint32_t b = (spx & 0xFu) * 17u;
                  argb = (al << 24) | (r << 16) | (gr << 8) | b;
                }
              } else {
                continue;
              }
              if ((argb >> 24) == 0) continue;
              g->putClipped(x + g->transX + col, y + g->transY + row, argb);
            }
          }
          return JValue::Null();
        });
    vm.registerWildcardNative(
        dgCls, "getPixels",
        [getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
          auto* g = getGraphicsState(v, a[0].ref);
          JObject* arr = v.getObj(a[1].ref);
          if (!g || !g->target || !arr) return JValue::Null();
          int offset = a[3].i, scanlen = a[4].i, x = a[5].i, y = a[6].i;
          int w = a[7].i, h = a[8].i, fmt = a[9].i;
          for (int row = 0; row < h; ++row) {
            for (int col = 0; col < w; ++col) {
              int idx = offset + row * scanlen + col;
              if (idx < 0) continue;
              uint32_t argb = g->target->getPixel(x + g->transX + col,
                                                  y + g->transY + row);
              if (arr->arrayKind == ArrayKind::Int &&
                  static_cast<size_t>(idx) < arr->intArr.size()) {
                arr->intArr[idx] = static_cast<int32_t>(argb);
              } else if (arr->arrayKind == ArrayKind::Short &&
                         static_cast<size_t>(idx) < arr->shortArr.size()) {
                uint32_t al = (argb >> 24) & 0xFFu;
                uint32_t r = (argb >> 16) & 0xFFu;
                uint32_t gr = (argb >> 8) & 0xFFu;
                uint32_t b = argb & 0xFFu;
                uint16_t spx = 0;
                if (fmt == 565) {
                  spx = static_cast<uint16_t>(((r >> 3) << 11) |
                                              ((gr >> 2) << 5) | (b >> 3));
                } else {
                  spx = static_cast<uint16_t>(((al >> 4) << 12) |
                                              ((r >> 4) << 8) |
                                              ((gr >> 4) << 4) | (b >> 4));
                }
                arr->shortArr[idx] = static_cast<int16_t>(spx);
              }
            }
          }
          return JValue::Null();
        });
  }
  vm.registerWildcardNative("com/nokia/mid/ui/DeviceControl", "setLights",
                            [](Jvm&, JThread&, JValue*) -> JValue { return JValue::Null(); });
  vm.registerWildcardNative("com/nokia/mid/ui/DeviceControl", "startVibra",
                            [](Jvm&, JThread&, JValue* a) -> JValue {
                              if (a[0].i > 0) neoui_vibrate(std::clamp(a[1].i, 0, 1000));
                              return JValue::Null();
                            });
  vm.registerWildcardNative("com/nokia/mid/ui/DeviceControl", "stopVibra",
                            [](Jvm&, JThread&, JValue*) -> JValue { return JValue::Null(); });

  // -------------------------------------------------------------------------
  // High-Level LCDUI Classes (Form, List, TextBox, Alert, Items)
  // -------------------------------------------------------------------------
  // Form
  vm.registerWildcardNative("javax/microedition/lcdui/Form", "<init>",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st && a[1].ref != 0) {
                                st->title = v.readString(a[1].ref);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Form", "append",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (!st) return JValue::FromInt(0);
        JObject* argObj = v.getObj(a[1].ref);
        if (argObj && argObj->className == "java/lang/String") {
          uint32_t itemRef = v.allocObject("javax/microedition/lcdui/StringItem");
          LcduiItemState* is = ensureItemState(v, itemRef);
          if (is) is->text = argObj->strUtf8;
          st->formItemRefs.push_back(itemRef);
        } else if (argObj && argObj->className == "javax/microedition/lcdui/Image") {
          uint32_t itemRef = v.allocObject("javax/microedition/lcdui/ImageItem");
          LcduiItemState* is = ensureItemState(v, itemRef);
          if (is) is->imageRef = a[1].ref;
          st->formItemRefs.push_back(itemRef);
        } else if (a[1].ref != 0) {
          st->formItemRefs.push_back(a[1].ref);
        }
        ctx->repaintPending = true;
        return JValue::FromInt(static_cast<int32_t>(st->formItemRefs.size()) - 1);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Form", "delete",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st && a[1].i >= 0 &&
            static_cast<size_t>(a[1].i) < st->formItemRefs.size()) {
          st->formItemRefs.erase(st->formItemRefs.begin() + a[1].i);
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Form", "deleteAll",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st) {
          st->formItemRefs.clear();
          st->selectedIdx = 0;
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative("javax/microedition/lcdui/Form", "size",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              return JValue::FromInt(
                                  st ? static_cast<int32_t>(st->formItemRefs.size()) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Form", "get",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st && a[1].i >= 0 &&
                                  static_cast<size_t>(a[1].i) < st->formItemRefs.size()) {
                                return JValue::FromRef(st->formItemRefs[a[1].i]);
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Form", "setItemStateListener",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::Null();
                            });

  // List
  vm.registerWildcardNative(
      "javax/microedition/lcdui/List", "<init>",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st) {
          st->title = v.readString(a[1].ref);
          st->choiceType = a[2].i;
          if (st->choiceType == 3) {
            st->selectCommandRef = ctx->listSelectCommandRef;
          }
          JObject* strArr = v.getObj(a[3].ref);
          if (strArr) {
            for (uint32_t sref : strArr->refArr) {
              st->listItems.push_back(v.readString(sref));
              st->listItemRefs.push_back(sref);
              st->listImages.push_back(0);
              st->listSelected.push_back(false);
            }
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/List", "append",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (!st) return JValue::FromInt(0);
        st->listItems.push_back(v.readString(a[1].ref));
        st->listItemRefs.push_back(a[1].ref);
        st->listImages.push_back(a[2].ref);
        st->listSelected.push_back(false);
        ctx->repaintPending = true;
        return JValue::FromInt(static_cast<int32_t>(st->listItems.size()) - 1);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/List", "insert",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st) {
          int idx = std::clamp(
              a[1].i, 0, static_cast<int>(st->listItems.size()));
          st->listItems.insert(st->listItems.begin() + idx,
                               v.readString(a[2].ref));
          st->listItemRefs.insert(st->listItemRefs.begin() + idx, a[2].ref);
          st->listImages.insert(st->listImages.begin() + idx, a[3].ref);
          st->listSelected.insert(st->listSelected.begin() + idx, false);
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/List", "set",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st && a[1].i >= 0 &&
            static_cast<size_t>(a[1].i) < st->listItems.size()) {
          st->listItems[a[1].i] = v.readString(a[2].ref);
          st->listItemRefs[a[1].i] = a[2].ref;
          st->listImages[a[1].i] = a[3].ref;
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/List", "delete",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st && a[1].i >= 0 &&
            static_cast<size_t>(a[1].i) < st->listItems.size()) {
          st->listItems.erase(st->listItems.begin() + a[1].i);
          st->listItemRefs.erase(st->listItemRefs.begin() + a[1].i);
          st->listImages.erase(st->listImages.begin() + a[1].i);
          st->listSelected.erase(st->listSelected.begin() + a[1].i);
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/List", "deleteAll",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st) {
          st->listItems.clear();
          st->listItemRefs.clear();
          st->listImages.clear();
          st->listSelected.clear();
          st->selectedIdx = 0;
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative("javax/microedition/lcdui/List", "size",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              return JValue::FromInt(
                                  st ? static_cast<int32_t>(st->listItems.size()) : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/List", "getString",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st && a[1].i >= 0 &&
                                  static_cast<size_t>(a[1].i) < st->listItems.size()) {
                                if (static_cast<size_t>(a[1].i) <
                                        st->listItemRefs.size() &&
                                    st->listItemRefs[a[1].i] != 0) {
                                  return JValue::FromRef(st->listItemRefs[a[1].i]);
                                }
                                return JValue::FromRef(
                                    v.internString(st->listItems[a[1].i]));
                              }
                              return JValue::FromRef(v.internString(""));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/List", "getSelectedIndex",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              return JValue::FromInt(st ? st->selectedIdx : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/List", "setSelectedIndex",
                            [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st && a[1].i >= 0 &&
                                  static_cast<size_t>(a[1].i) < st->listItems.size()) {
                                if (a[2].i != 0) st->selectedIdx = a[1].i;
                                st->listSelected[a[1].i] = (a[2].i != 0);
                                ctx->repaintPending = true;
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/List", "isSelected",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (!st) return JValue::FromInt(0);
                              if (st->choiceType == 2 && a[1].i >= 0 &&
                                  static_cast<size_t>(a[1].i) < st->listSelected.size()) {
                                return JValue::FromInt(st->listSelected[a[1].i] ? 1 : 0);
                              }
                              return JValue::FromInt(st->selectedIdx == a[1].i ? 1 : 0);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/List", "setSelectCommand",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st) st->selectCommandRef = a[1].ref;
                              return JValue::Null();
                            });

  // TextBox & Alert
  vm.registerWildcardNative(
      "javax/microedition/lcdui/TextBox", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st) {
          st->title = v.readString(a[1].ref);
          st->textContent = v.readString(a[2].ref);
          st->maxSize = std::max(1, a[3].i);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative("javax/microedition/lcdui/TextBox", "getString",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              return JValue::FromRef(
                                  v.internString(st ? st->textContent : ""));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/TextBox", "setString",
                            [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st) {
                                st->textContent = v.readString(a[1].ref);
                                if (a[0].ref == ctx->currentDisplayableRef) {
                                  neoui_input_set_text(st->textContent.c_str());
                                }
                                ctx->repaintPending = true;
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Alert", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiScreenState* st = ensureScreenState(v, a[0].ref);
        if (st) {
          st->title = v.readString(a[1].ref);
          if (a[2].ref != 0) st->textContent = v.readString(a[2].ref);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative("javax/microedition/lcdui/Alert", "setString",
                            [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st) {
                                st->textContent = v.readString(a[1].ref);
                                ctx->repaintPending = true;
                              }
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Alert", "getString",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              return JValue::FromRef(
                                  v.internString(st ? st->textContent : ""));
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Alert", "setTimeout",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              if (st) st->alertTimeoutMs = a[1].i;
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Alert", "getTimeout",
                            [](Jvm& v, JThread&, JValue* a) -> JValue {
                              LcduiScreenState* st = ensureScreenState(v, a[0].ref);
                              return JValue::FromInt(st ? st->alertTimeoutMs : 3000);
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/Alert", "setType",
                            [](Jvm&, JThread&, JValue*) -> JValue {
                              return JValue::Null();
                            });
  vm.registerWildcardNative("javax/microedition/lcdui/AlertType", "playSound",
                            [ctx](Jvm&, JThread&, JValue*) -> JValue {
                              if (ctx->sound) ctx->sound->playTone(72, 120, 80);
                              return JValue::FromInt(1);
                            });

  // Items: Item, StringItem, TextField, ChoiceGroup, Gauge, ImageItem, Spacer
  for (const char* icls :
       {"javax/microedition/lcdui/Item",
        "javax/microedition/lcdui/StringItem",
        "javax/microedition/lcdui/TextField",
        "javax/microedition/lcdui/ChoiceGroup",
        "javax/microedition/lcdui/Gauge",
        "javax/microedition/lcdui/ImageItem",
        "javax/microedition/lcdui/DateField",
        "javax/microedition/lcdui/Spacer"}) {
    vm.registerWildcardNative(icls, "setLabel",
                              [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
                                LcduiItemState* is = ensureItemState(v, a[0].ref);
                                if (is) is->label = v.readString(a[1].ref);
                                ctx->repaintPending = true;
                                return JValue::Null();
                              });
    vm.registerWildcardNative(icls, "getLabel",
                              [](Jvm& v, JThread&, JValue* a) -> JValue {
                                LcduiItemState* is = ensureItemState(v, a[0].ref);
                                return JValue::FromRef(
                                    v.internString(is ? is->label : ""));
                              });
    vm.registerWildcardNative(icls, "setLayout",
                              [](Jvm&, JThread&, JValue*) -> JValue {
                                return JValue::Null();
                              });
    vm.registerWildcardNative(icls, "setDefaultCommand",
                              [](Jvm&, JThread&, JValue*) -> JValue {
                                return JValue::Null();
                              });
    vm.registerWildcardNative(icls, "setItemCommandListener",
                              [](Jvm&, JThread&, JValue*) -> JValue {
                                return JValue::Null();
                              });
  }

  vm.registerWildcardNative(
      "javax/microedition/lcdui/StringItem", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) {
          is->label = v.readString(a[1].ref);
          is->text = v.readString(a[2].ref);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/StringItem", "setText",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) is->text = v.readString(a[1].ref);
        ctx->repaintPending = true;
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/StringItem", "getText",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        return JValue::FromRef(v.internString(is ? is->text : ""));
      });

  vm.registerWildcardNative(
      "javax/microedition/lcdui/TextField", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) {
          is->label = v.readString(a[1].ref);
          is->text = v.readString(a[2].ref);
          is->maxSize = std::max(1, a[3].i);
          is->constraints = a[4].i;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/TextField", "getString",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        return JValue::FromRef(v.internString(is ? is->text : ""));
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/TextField", "setString",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) is->text = v.readString(a[1].ref);
        ctx->repaintPending = true;
        return JValue::Null();
      });

  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) {
          is->label = v.readString(a[1].ref);
          is->choiceType = a[2].i;
          JObject* arr = v.getObj(a[3].ref);
          if (arr) {
            for (uint32_t sref : arr->refArr) {
              is->choices.push_back(v.readString(sref));
              is->choiceRefs.push_back(sref);
              is->choiceSel.push_back(false);
            }
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "append",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (!is) return JValue::FromInt(0);
        is->choices.push_back(v.readString(a[1].ref));
        is->choiceRefs.push_back(a[1].ref);
        is->choiceSel.push_back(false);
        ctx->repaintPending = true;
        return JValue::FromInt(static_cast<int32_t>(is->choices.size()) - 1);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "getSelectedIndex",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        return JValue::FromInt(is ? is->selectedIdx : 0);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "setSelectedIndex",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is && a[1].i >= 0 &&
            static_cast<size_t>(a[1].i) < is->choices.size()) {
          if (a[2].i != 0) is->selectedIdx = a[1].i;
          is->choiceSel[a[1].i] = (a[2].i != 0);
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "getString",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is && a[1].i >= 0 &&
            static_cast<size_t>(a[1].i) < is->choices.size()) {
          if (static_cast<size_t>(a[1].i) < is->choiceRefs.size() &&
              is->choiceRefs[a[1].i] != 0) {
            return JValue::FromRef(is->choiceRefs[a[1].i]);
          }
          return JValue::FromRef(v.internString(is->choices[a[1].i]));
        }
        return JValue::FromRef(v.internString(""));
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "isSelected",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (!is) return JValue::FromInt(0);
        if (is->choiceType == 2 && a[1].i >= 0 &&
            static_cast<size_t>(a[1].i) < is->choiceSel.size()) {
          return JValue::FromInt(is->choiceSel[a[1].i] ? 1 : 0);
        }
        return JValue::FromInt(is->selectedIdx == a[1].i ? 1 : 0);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/ChoiceGroup", "size",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        return JValue::FromInt(
            is ? static_cast<int32_t>(is->choices.size()) : 0);
      });

  vm.registerWildcardNative(
      "javax/microedition/lcdui/Gauge", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) {
          is->label = v.readString(a[1].ref);
          is->interactive = (a[2].i != 0);
          is->maxValue = std::max(1, a[3].i);
          is->value = std::clamp(a[4].i, 0, is->maxValue);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Gauge", "setValue",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) {
          is->value = std::clamp(a[1].i, 0, std::max(1, is->maxValue));
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Gauge", "getValue",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        return JValue::FromInt(is ? is->value : 0);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Gauge", "getMaxValue",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        return JValue::FromInt(is ? is->maxValue : 100);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/Gauge", "setMaxValue",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        LcduiItemState* is = ensureItemState(v, a[0].ref);
        if (is) {
          is->maxValue = std::max(1, a[1].i);
          is->value = std::clamp(is->value, 0, is->maxValue);
          ctx->repaintPending = true;
        }
        return JValue::Null();
      });

  // -------------------------------------------------------------------------
  // javax.microedition.lcdui.game.Sprite / TiledLayer / LayerManager
  // -------------------------------------------------------------------------
  auto ensureSprite = [](Jvm& v, uint32_t ref) -> SpriteNativeState* {
    JObject* o = v.getObj(ref);
    if (!o) return nullptr;
    if (!o->nativeData) o->nativeData = std::make_shared<SpriteNativeState>();
    return static_cast<SpriteNativeState*>(o->nativeData.get());
  };
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "<init>",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        SpriteNativeState* sp = ensureSprite(v, a[0].ref);
        if (!sp) return JValue::Null();
        JObject* imgObj = v.getObj(a[1].ref);
        int imgW = 16, imgH = 16;
        if (imgObj && imgObj->nativeData) {
          auto* s = static_cast<NativeImageSurface*>(imgObj->nativeData.get());
          imgW = s->width;
          imgH = s->height;
        }
        sp->imageRef = a[1].ref;
        sp->frameW = (a[2].i > 0) ? a[2].i : imgW;
        sp->frameH = (a[3].i > 0) ? a[3].i : imgH;
        sp->cols = std::max(1, imgW / std::max(1, sp->frameW));
        sp->rows = std::max(1, imgH / std::max(1, sp->frameH));
        sp->rawFrameCount = sp->cols * sp->rows;
        sp->sequence.resize(sp->rawFrameCount);
        for (int i = 0; i < sp->rawFrameCount; ++i) sp->sequence[i] = i;
        return JValue::Null();
      });
  for (const char* lcls :
       {"javax/microedition/lcdui/game/Layer",
        "javax/microedition/lcdui/game/Sprite"}) {
    vm.registerWildcardNative(lcls, "setPosition",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                if (auto* sp = ensureSprite(v, a[0].ref)) {
                                  sp->x = a[1].i;
                                  sp->y = a[2].i;
                                }
                                return JValue::Null();
                              });
    vm.registerWildcardNative(lcls, "move",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                if (auto* sp = ensureSprite(v, a[0].ref)) {
                                  sp->x += a[1].i;
                                  sp->y += a[2].i;
                                }
                                return JValue::Null();
                              });
    vm.registerWildcardNative(lcls, "getX",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                auto* sp = ensureSprite(v, a[0].ref);
                                return JValue::FromInt(sp ? sp->x : 0);
                              });
    vm.registerWildcardNative(lcls, "getY",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                auto* sp = ensureSprite(v, a[0].ref);
                                return JValue::FromInt(sp ? sp->y : 0);
                              });
    vm.registerWildcardNative(lcls, "getWidth",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                auto* sp = ensureSprite(v, a[0].ref);
                                return JValue::FromInt(sp ? sp->frameW : 16);
                              });
    vm.registerWildcardNative(lcls, "getHeight",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                auto* sp = ensureSprite(v, a[0].ref);
                                return JValue::FromInt(sp ? sp->frameH : 16);
                              });
    vm.registerWildcardNative(lcls, "setVisible",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                if (auto* sp = ensureSprite(v, a[0].ref)) {
                                  sp->visible = (a[1].i != 0);
                                }
                                return JValue::Null();
                              });
    vm.registerWildcardNative(lcls, "isVisible",
                              [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
                                auto* sp = ensureSprite(v, a[0].ref);
                                return JValue::FromInt((sp && sp->visible) ? 1 : 0);
                              });
  }
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "setFrame",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        if (auto* sp = ensureSprite(v, a[0].ref)) {
          if (!sp->sequence.empty()) {
            sp->seqIndex = std::clamp(
                a[1].i, 0, static_cast<int>(sp->sequence.size()) - 1);
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "getFrame",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        auto* sp = ensureSprite(v, a[0].ref);
        return JValue::FromInt(sp ? sp->seqIndex : 0);
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "nextFrame",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        if (auto* sp = ensureSprite(v, a[0].ref)) {
          if (!sp->sequence.empty()) {
            sp->seqIndex = (sp->seqIndex + 1) % static_cast<int>(sp->sequence.size());
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "prevFrame",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        if (auto* sp = ensureSprite(v, a[0].ref)) {
          if (!sp->sequence.empty()) {
            int n = static_cast<int>(sp->sequence.size());
            sp->seqIndex = (sp->seqIndex + n - 1) % n;
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "setTransform",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        if (auto* sp = ensureSprite(v, a[0].ref)) sp->transform = a[1].i;
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "defineReferencePixel",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        if (auto* sp = ensureSprite(v, a[0].ref)) {
          sp->refX = a[1].i;
          sp->refY = a[2].i;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "paint",
      [ensureSprite, getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
        auto* sp = ensureSprite(v, a[0].ref);
        auto* g = getGraphicsState(v, a[1].ref);
        if (!sp || !sp->visible || !g) return JValue::Null();
        JObject* io = v.getObj(sp->imageRef);
        if (!io || !io->nativeData) return JValue::Null();
        auto* surf = static_cast<NativeImageSurface*>(io->nativeData.get());
        int rawFrame = sp->sequence.empty() ? 0 : sp->sequence[sp->seqIndex];
        int col = rawFrame % std::max(1, sp->cols);
        int row = rawFrame / std::max(1, sp->cols);
        g->drawRegion(*surf, col * sp->frameW, row * sp->frameH,
                      sp->frameW, sp->frameH, sp->transform, sp->x, sp->y, 20);
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/lcdui/game/Sprite", "collidesWith",
      [ensureSprite](Jvm& v, JThread&, JValue* a) -> JValue {
        auto* s1 = ensureSprite(v, a[0].ref);
        auto* s2 = ensureSprite(v, a[1].ref);
        if (!s1 || !s2 || !s1->visible || !s2->visible) return JValue::FromInt(0);
        bool overlap = !(s1->x + s1->frameW <= s2->x ||
                         s2->x + s2->frameW <= s1->x ||
                         s1->y + s1->frameH <= s2->y ||
                         s2->y + s2->frameH <= s1->y);
        return JValue::FromInt(overlap ? 1 : 0);
      });

  // -------------------------------------------------------------------------
  // JSR-184 M3G (javax.microedition.m3g.*) Hardware-Accelerated 3D Bindings
  // -------------------------------------------------------------------------
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "getInstance",
      [ctx](Jvm& v, JThread&, JValue*) -> JValue {
        if (ctx->graphics3dRef == 0) {
          ctx->graphics3dRef = v.allocObject("javax/microedition/m3g/Graphics3D");
        }
        return JValue::FromRef(ctx->graphics3dRef);
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "bindTarget",
      [ctx, getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
        if (ctx->m3g) {
          ctx->m3g->boundTargetRef = a[1].ref;
          if (auto* g = getGraphicsState(v, a[1].ref)) {
            ctx->m3g->vpX = g->clipX;
            ctx->m3g->vpY = g->clipY;
            ctx->m3g->vpW = g->clipW;
            ctx->m3g->vpH = g->clipH;
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "releaseTarget",
      [ctx, getGraphicsState](Jvm& v, JThread&, JValue*) -> JValue {
        if (ctx->m3g) {
          NativeImageSurface* surf = &ctx->canvasFb;
          if (auto* g = getGraphicsState(v, ctx->m3g->boundTargetRef)) {
            if (g->target) surf = g->target.get();
          }
          ctx->m3g->finishTarget(surf);
          ctx->m3g->boundTargetRef = 0;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "setViewport",
      [ctx](Jvm&, JThread&, JValue* a) -> JValue {
        if (ctx->m3g) {
          ctx->m3g->vpX = a[1].i;
          ctx->m3g->vpY = a[2].i;
          ctx->m3g->vpW = std::max(1, a[3].i);
          ctx->m3g->vpH = std::max(1, a[4].i);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "clear",
      [ctx, getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
        if (!ctx->m3g) return JValue::Null();
        uint32_t bgColor = 0xFF0A101Cu;
        bool clearCol = true, clearDep = true;
        JObject* bgObj = v.getObj(a[1].ref);
        if (bgObj && bgObj->nativeData) {
          auto* bg = static_cast<M3gBackgroundData*>(bgObj->nativeData.get());
          bgColor = bg->color;
          clearCol = bg->colorClearEnabled;
          clearDep = bg->depthClearEnabled;
        }
        NativeImageSurface* surf = &ctx->canvasFb;
        if (auto* g = getGraphicsState(v, ctx->m3g->boundTargetRef)) {
          if (g->target) surf = g->target.get();
        }
        ctx->m3g->clearTarget(surf, bgColor, clearCol, clearDep);
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "setCamera",
      [ctx](Jvm& v, JThread&, JValue* a) -> JValue {
        if (!ctx->m3g) return JValue::Null();
        JObject* camObj = v.getObj(a[1].ref);
        if (camObj && camObj->nativeData) {
          auto* cam = static_cast<M3gCameraData*>(camObj->nativeData.get());
          ctx->m3g->projMat = cam->proj;
        }
        JObject* trObj = v.getObj(a[2].ref);
        if (trObj && trObj->nativeData) {
          auto* tr = static_cast<M3gTransformData*>(trObj->nativeData.get());
          // Invert camera translation/rotation for view matrix
          Mat4 inv = tr->mat;
          inv.m[12] = -tr->mat.m[12];
          inv.m[13] = -tr->mat.m[13];
          inv.m[14] = -tr->mat.m[14];
          ctx->m3g->viewMat = inv;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Graphics3D", "render",
      [ctx, getGraphicsState](Jvm& v, JThread&, JValue* a) -> JValue {
        if (!ctx->m3g) return JValue::Null();
        NativeImageSurface* surf = &ctx->canvasFb;
        if (auto* g = getGraphicsState(v, ctx->m3g->boundTargetRef)) {
          if (g->target) surf = g->target.get();
        }
        JObject* firstObj = v.getObj(a[1].ref);
        if (!firstObj) return JValue::Null();
        if (firstObj->className == "javax/microedition/m3g/VertexBuffer") {
          // render(VertexBuffer vertices, IndexBuffer triangles, Appearance appearance, Transform transform)
          Mat4 model = Mat4::Identity();
          JObject* trObj = v.getObj(a[4].ref);
          if (trObj && trObj->nativeData) {
            model = static_cast<M3gTransformData*>(trObj->nativeData.get())->mat;
          }
          ctx->m3g->renderVertexBuffer(v, surf, a[1].ref, a[2].ref, a[3].ref, model);
        } else if (firstObj->nativeData) {
          // render(Node node, Transform transform) or render(World world)
          Mat4 model = Mat4::Identity();
          JObject* trObj = v.getObj(a[2].ref);
          if (trObj && trObj->nativeData) {
            model = static_cast<M3gTransformData*>(trObj->nativeData.get())->mat;
          }
          if (firstObj->className == "javax/microedition/m3g/Mesh") {
            auto* md = static_cast<M3gMeshData*>(firstObj->nativeData.get());
            for (size_t i = 0; i < md->submeshRefs.size(); ++i) {
              uint32_t appRef =
                  (i < md->appearanceRefs.size()) ? md->appearanceRefs[i] : 0;
              ctx->m3g->renderVertexBuffer(v, surf, md->vertexBufferRef,
                                           md->submeshRefs[i], appRef, model);
            }
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative("javax/microedition/m3g/Graphics3D", "resetLights",
                            [](Jvm&, JThread&, JValue*) -> JValue { return JValue::Null(); });
  vm.registerWildcardNative("javax/microedition/m3g/Graphics3D", "addLight",
                            [](Jvm&, JThread&, JValue*) -> JValue { return JValue::FromInt(0); });
  vm.registerWildcardNative("javax/microedition/m3g/Graphics3D", "getProperties",
                            [](Jvm& v, JThread&, JValue*) -> JValue {
                              return JValue::FromRef(
                                  v.allocObject("java/util/Hashtable"));
                            });

  // VertexArray
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexArray", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          auto va = std::make_shared<M3gVertexArrayData>();
          va->numVertices = std::max(0, a[1].i);
          va->numComponents = std::clamp(a[2].i, 1, 4);
          va->componentSize = std::clamp(a[3].i, 1, 2);
          va->values.assign(
              static_cast<size_t>(va->numVertices * va->numComponents), 0.0f);
          o->nativeData = va;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexArray", "set",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        JObject* arr = v.getObj(a[3].ref);
        if (!o || !o->nativeData || !arr) return JValue::Null();
        auto* va = static_cast<M3gVertexArrayData*>(o->nativeData.get());
        int firstV = a[1].i;
        int numV = a[2].i;
        int totalComp = numV * va->numComponents;
        int dstBase = firstV * va->numComponents;
        for (int i = 0; i < totalComp; ++i) {
          if (dstBase + i < 0 ||
              static_cast<size_t>(dstBase + i) >= va->values.size()) {
            break;
          }
          if (arr->arrayKind == ArrayKind::Short &&
              static_cast<size_t>(i) < arr->shortArr.size()) {
            va->values[dstBase + i] = static_cast<float>(arr->shortArr[i]);
          } else if (arr->arrayKind == ArrayKind::Byte &&
                     static_cast<size_t>(i) < arr->byteArr.size()) {
            va->values[dstBase + i] = static_cast<float>(arr->byteArr[i]);
          }
        }
        return JValue::Null();
      });

  // VertexBuffer
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexBuffer", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) o->nativeData = std::make_shared<M3gVertexBufferData>();
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexBuffer", "setPositions",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gVertexBufferData>();
          auto* vb = static_cast<M3gVertexBufferData*>(o->nativeData.get());
          vb->positionsRef = a[1].ref;
          vb->posScale = (a[2].f != 0.0f) ? a[2].f : 1.0f;
          JObject* biasArr = v.getObj(a[3].ref);
          if (biasArr && biasArr->floatArr.size() >= 3) {
            vb->posBias[0] = biasArr->floatArr[0];
            vb->posBias[1] = biasArr->floatArr[1];
            vb->posBias[2] = biasArr->floatArr[2];
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexBuffer", "setNormals",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gVertexBufferData>();
          static_cast<M3gVertexBufferData*>(o->nativeData.get())->normalsRef = a[1].ref;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexBuffer", "setColors",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gVertexBufferData>();
          static_cast<M3gVertexBufferData*>(o->nativeData.get())->colorsRef = a[1].ref;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexBuffer", "setTexCoords",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gVertexBufferData>();
          auto* vb = static_cast<M3gVertexBufferData*>(o->nativeData.get());
          vb->texCoordsRef = a[2].ref;
          vb->texScale = (a[3].f != 0.0f) ? a[3].f : 1.0f;
          JObject* biasArr = v.getObj(a[4].ref);
          if (biasArr && biasArr->floatArr.size() >= 2) {
            vb->texBias[0] = biasArr->floatArr[0];
            vb->texBias[1] = biasArr->floatArr[1];
            if (biasArr->floatArr.size() >= 3) {
              vb->texBias[2] = biasArr->floatArr[2];
            }
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/VertexBuffer", "setDefaultColor",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gVertexBufferData>();
          static_cast<M3gVertexBufferData*>(o->nativeData.get())->defaultColor =
              static_cast<uint32_t>(a[1].i);
        }
        return JValue::Null();
      });

  // TriangleStripArray
  vm.registerWildcardNative(
      "javax/microedition/m3g/TriangleStripArray", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (!o) return JValue::Null();
        auto ib = std::make_shared<M3gIndexBufferData>();
        JObject* firstArgObj = v.getObj(a[1].ref);
        if (firstArgObj && firstArgObj->arrayKind == ArrayKind::Int) {
          // TriangleStripArray(int[] indices, int[] stripLengths)
          JObject* stripObj = v.getObj(a[2].ref);
          if (stripObj) {
            size_t idxPos = 0;
            for (int32_t slen : stripObj->intArr) {
              for (int j = 0; j + 2 < slen; ++j) {
                if (idxPos + j + 2 >= firstArgObj->intArr.size()) break;
                uint16_t i0 = static_cast<uint16_t>(firstArgObj->intArr[idxPos + j]);
                uint16_t i1 = static_cast<uint16_t>(firstArgObj->intArr[idxPos + j + 1]);
                uint16_t i2 = static_cast<uint16_t>(firstArgObj->intArr[idxPos + j + 2]);
                if (j & 1) {
                  ib->triangles.push_back(i1);
                  ib->triangles.push_back(i0);
                  ib->triangles.push_back(i2);
                } else {
                  ib->triangles.push_back(i0);
                  ib->triangles.push_back(i1);
                  ib->triangles.push_back(i2);
                }
              }
              idxPos += slen;
            }
          }
        } else {
          // TriangleStripArray(int firstIndex, int[] stripLengths)
          int curIdx = a[1].i;
          JObject* stripObj = v.getObj(a[2].ref);
          if (stripObj) {
            for (int32_t slen : stripObj->intArr) {
              for (int j = 0; j + 2 < slen; ++j) {
                uint16_t i0 = static_cast<uint16_t>(curIdx + j);
                uint16_t i1 = static_cast<uint16_t>(curIdx + j + 1);
                uint16_t i2 = static_cast<uint16_t>(curIdx + j + 2);
                if (j & 1) {
                  ib->triangles.push_back(i1);
                  ib->triangles.push_back(i0);
                  ib->triangles.push_back(i2);
                } else {
                  ib->triangles.push_back(i0);
                  ib->triangles.push_back(i1);
                  ib->triangles.push_back(i2);
                }
              }
              curIdx += slen;
            }
          }
        }
        o->nativeData = ib;
        return JValue::Null();
      });

  // Transform
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          auto td = std::make_shared<M3gTransformData>();
          JObject* src = v.getObj(a[1].ref);
          if (src && src->nativeData) {
            td->mat = static_cast<M3gTransformData*>(src->nativeData.get())->mat;
          }
          o->nativeData = td;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "setIdentity",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gTransformData>();
          static_cast<M3gTransformData*>(o->nativeData.get())->mat = Mat4::Identity();
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "set",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        JObject* arg = v.getObj(a[1].ref);
        if (!o || !arg) return JValue::Null();
        if (!o->nativeData) o->nativeData = std::make_shared<M3gTransformData>();
        auto* tr = static_cast<M3gTransformData*>(o->nativeData.get());
        if (arg->arrayKind == ArrayKind::Float && arg->floatArr.size() >= 16) {
          // M3G float[16] is row-major; convert to column-major Mat4
          for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
              tr->mat.m[col * 4 + row] = arg->floatArr[row * 4 + col];
            }
          }
        } else if (arg->nativeData) {
          tr->mat = static_cast<M3gTransformData*>(arg->nativeData.get())->mat;
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "get",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        JObject* arg = v.getObj(a[1].ref);
        if (o && o->nativeData && arg && arg->arrayKind == ArrayKind::Float &&
            arg->floatArr.size() >= 16) {
          auto* tr = static_cast<M3gTransformData*>(o->nativeData.get());
          for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
              arg->floatArr[row * 4 + col] = tr->mat.m[col * 4 + row];
            }
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "postTranslate",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gTransformData>();
          auto* tr = static_cast<M3gTransformData*>(o->nativeData.get());
          tr->mat.postTranslate(a[1].f, a[2].f, a[3].f);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "postRotate",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gTransformData>();
          auto* tr = static_cast<M3gTransformData*>(o->nativeData.get());
          tr->mat.postRotate(a[1].f, a[2].f, a[3].f, a[4].f);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "postScale",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gTransformData>();
          auto* tr = static_cast<M3gTransformData*>(o->nativeData.get());
          tr->mat.postScale(a[1].f, a[2].f, a[3].f);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "postMultiply",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        JObject* other = v.getObj(a[1].ref);
        if (o && other && other->nativeData) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gTransformData>();
          auto* tr = static_cast<M3gTransformData*>(o->nativeData.get());
          auto* otr = static_cast<M3gTransformData*>(other->nativeData.get());
          tr->mat = Mat4::Multiply(tr->mat, otr->mat);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Transform", "invert",
      [](Jvm&, JThread&, JValue*) -> JValue { return JValue::Null(); });

  // Camera
  vm.registerWildcardNative(
      "javax/microedition/m3g/Camera", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) o->nativeData = std::make_shared<M3gCameraData>();
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Camera", "setPerspective",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gCameraData>();
          auto* cam = static_cast<M3gCameraData*>(o->nativeData.get());
          cam->proj = Mat4::Perspective(a[1].f, a[2].f, a[3].f, a[4].f);
        }
        return JValue::Null();
      });

  // Background, Mesh, Image2D, Texture2D, Appearance, PolygonMode, CompositingMode, Material
  vm.registerWildcardNative(
      "javax/microedition/m3g/Background", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) o->nativeData = std::make_shared<M3gBackgroundData>();
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Background", "setColor",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gBackgroundData>();
          static_cast<M3gBackgroundData*>(o->nativeData.get())->color =
              static_cast<uint32_t>(a[1].i);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Background", "setColorClearEnable",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gBackgroundData>();
          static_cast<M3gBackgroundData*>(o->nativeData.get())->colorClearEnabled =
              (a[1].i != 0);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Background", "setDepthClearEnable",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o) {
          if (!o->nativeData) o->nativeData = std::make_shared<M3gBackgroundData>();
          static_cast<M3gBackgroundData*>(o->nativeData.get())->depthClearEnabled =
              (a[1].i != 0);
        }
        return JValue::Null();
      });

  vm.registerWildcardNative(
      "javax/microedition/m3g/Mesh", "<init>",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (!o) return JValue::Null();
        auto md = std::make_shared<M3gMeshData>();
        md->vertexBufferRef = a[1].ref;
        JObject* subArg = v.getObj(a[2].ref);
        JObject* appArg = v.getObj(a[3].ref);
        if (subArg && subArg->arrayKind == ArrayKind::Ref) {
          md->submeshRefs = subArg->refArr;
        } else if (a[2].ref != 0) {
          md->submeshRefs.push_back(a[2].ref);
        }
        if (appArg && appArg->arrayKind == ArrayKind::Ref) {
          md->appearanceRefs = appArg->refArr;
        } else if (a[3].ref != 0) {
          md->appearanceRefs.push_back(a[3].ref);
        }
        o->nativeData = md;
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Mesh", "getVertexBuffer",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o && o->nativeData) {
          return JValue::FromRef(
              static_cast<M3gMeshData*>(o->nativeData.get())->vertexBufferRef);
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Mesh", "getIndexBuffer",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o && o->nativeData) {
          auto* md = static_cast<M3gMeshData*>(o->nativeData.get());
          if (a[1].i >= 0 &&
              static_cast<size_t>(a[1].i) < md->submeshRefs.size()) {
            return JValue::FromRef(md->submeshRefs[a[1].i]);
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Mesh", "getAppearance",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o && o->nativeData) {
          auto* md = static_cast<M3gMeshData*>(o->nativeData.get());
          if (a[1].i >= 0 &&
              static_cast<size_t>(a[1].i) < md->appearanceRefs.size()) {
            return JValue::FromRef(md->appearanceRefs[a[1].i]);
          }
        }
        return JValue::Null();
      });
  vm.registerWildcardNative(
      "javax/microedition/m3g/Mesh", "setAppearance",
      [](Jvm& v, JThread&, JValue* a) -> JValue {
        JObject* o = v.getObj(a[0].ref);
        if (o && o->nativeData) {
          auto* md = static_cast<M3gMeshData*>(o->nativeData.get());
          int idx = a[1].i;
          if (idx >= 0) {
            if (static_cast<size_t>(idx) >= md->appearanceRefs.size()) {
              md->appearanceRefs.resize(idx + 1, 0);
            }
            md->appearanceRefs[idx] = a[2].ref;
          }
        }
        return JValue::Null();
      });

  for (const char* m3gCls :
       {"javax/microedition/m3g/Object3D",
        "javax/microedition/m3g/Transformable",
        "javax/microedition/m3g/Node",
        "javax/microedition/m3g/Group",
        "javax/microedition/m3g/World",
        "javax/microedition/m3g/Light",
        "javax/microedition/m3g/Image2D",
        "javax/microedition/m3g/Texture2D",
        "javax/microedition/m3g/Appearance",
        "javax/microedition/m3g/PolygonMode",
        "javax/microedition/m3g/CompositingMode",
        "javax/microedition/m3g/Material",
        "javax/microedition/m3g/Fog"}) {
    vm.registerWildcardNative(
        m3gCls, "<init>",
        [](Jvm&, JThread&, JValue*) -> JValue { return JValue::Null(); });
    for (const char* noOpMethod :
         {"set", "setBlending", "setFiltering", "setWrapping", "setTexture",
          "setPolygonMode", "setCompositingMode", "setMaterial", "setFog",
          "setCulling", "setShading", "setWinding",
          "setPerspectiveCorrectionEnable", "setTwoSidedLightingEnable",
          "setLocalCameraLightingEnable", "setAlphaThreshold",
          "setAlphaWriteEnable", "setColorWriteEnable", "setDepthTestEnable",
          "setDepthWriteEnable", "setDepthOffset", "setColor",
          "setVertexColorTrackingEnable", "setTranslation", "setOrientation",
          "setScale", "setTransform", "setRenderingEnable", "setPickingEnable",
          "setScope", "addChild", "removeChild", "setActiveCamera",
          "setBackground", "setIntensity", "setMode", "setAttenuation",
          "setSpotAngle", "setSpotExponent", "setUserID", "setUserObject"}) {
      vm.registerWildcardNative(
          m3gCls, noOpMethod,
          [](Jvm&, JThread&, JValue*) -> JValue { return JValue::Null(); });
    }
    vm.registerWildcardNative(
        m3gCls, "animate",
        [](Jvm&, JThread&, JValue*) -> JValue { return JValue::FromInt(0); });
    vm.registerWildcardNative(
        m3gCls, "find",
        [](Jvm&, JThread&, JValue* a) -> JValue {
          return JValue::FromRef(a[0].ref);
        });
  }

  vm.registerWildcardNative(
      "javax/microedition/m3g/Loader", "load",
      [](Jvm& v, JThread&, JValue*) -> JValue {
        uint32_t arr = v.allocRefArray("javax/microedition/m3g/Object3D", 1);
        uint32_t wref = v.allocObject("javax/microedition/m3g/World");
        v.getObj(arr)->refArr[0] = wref;
        return JValue::FromRef(arr);
      });
}

// ---------------------------------------------------------------------------
// High-Level LCDUI Rendering & Navigation via Bananarchy's NeoUI Library
// ---------------------------------------------------------------------------

inline void invokeCommandOnDisplayable(Jvm& vm, JThread& th, uint32_t dispRef,
                                       uint32_t cmdRef) {
  LcduiScreenState* st = ensureScreenState(vm, dispRef);
  if (!st || st->listenerRef == 0 || cmdRef == 0) return;
  JObject* listenerObj = vm.getObj(st->listenerRef);
  if (!listenerObj) return;
  auto [rc, rm] = vm.resolveMethod(
      listenerObj->className, "commandAction",
      "(Ljavax/microedition/lcdui/Command;Ljavax/microedition/lcdui/Displayable;)V",
      false);
  if (rm && !rm->code.empty()) {
    vm.invokeManagedSync(th, rc, rm,
                         {JValue::FromRef(st->listenerRef),
                          JValue::FromRef(cmdRef),
                          JValue::FromRef(dispRef)});
  }
}

inline void resolveSoftkeyLabels(const LcduiScreenState* st,
                                 std::string* leftOut,
                                 std::string* centerOut,
                                 std::string* rightOut,
                                 uint32_t* leftCmdOut,
                                 uint32_t* rightCmdOut) {
  *leftOut = "";
  *centerOut = "Select";
  *rightOut = "Menu";
  *leftCmdOut = 0;
  *rightCmdOut = 0;
  if (!st || st->commands.empty()) return;

  std::vector<LcduiCommandInfo> posCmds;
  std::vector<LcduiCommandInfo> negCmds;
  for (const auto& c : st->commands) {
    // BACK=2, CANCEL=3, STOP=6, EXIT=7 -> negative (right softkey)
    if (c.type == 2 || c.type == 3 || c.type == 6 || c.type == 7) {
      negCmds.push_back(c);
    } else {
      posCmds.push_back(c);
    }
  }
  if (!posCmds.empty()) {
    *leftCmdOut = posCmds[0].cmdRef;
    *leftOut = (posCmds.size() > 1) ? "Options" : posCmds[0].label;
  } else if (negCmds.size() > 1) {
    *leftCmdOut = negCmds[1].cmdRef;
    *leftOut = negCmds[1].label;
  }
  if (!negCmds.empty()) {
    *rightCmdOut = negCmds[0].cmdRef;
    *rightOut = negCmds[0].label;
  }
}

inline void renderHighLevelScreenWithNeoUi(RuntimeAppContext& ctx, Jvm& vm,
                                           uint32_t dispRef) {
  if (!ctx.neoWin) return;
  JObject* dispObj = vm.getObj(dispRef);
  LcduiScreenState* st = ensureScreenState(vm, dispRef);
  if (!dispObj || !st) return;

  ctx.neoWin->bindAsActiveContext();
  neoui_clear(neoui_color(NEO_COLOR_BG_MAIN));

  std::string title = st->title.empty() ? "ReMEdy J2ME" : st->title;
  neoui_draw_header(neoui_icon("gamepad"), NEO_TEXT_YELLOW, title.c_str(), "MIDP2");

  std::string leftLbl, centerLbl, rightLbl;
  uint32_t leftCmd = 0, rightCmd = 0;
  resolveSoftkeyLabels(st, &leftLbl, &centerLbl, &rightLbl, &leftCmd, &rightCmd);

  const std::string& cn = dispObj->className;
  if (cn == "javax/microedition/lcdui/List" ||
      vm.isInstanceOf(dispRef, "javax/microedition/lcdui/List")) {
    int total = static_cast<int>(st->listItems.size());
    int visibleRows = 7;
    int rowH = 34;
    if (st->selectedIdx < st->scrollOffset) st->scrollOffset = st->selectedIdx;
    if (st->selectedIdx >= st->scrollOffset + visibleRows) {
      st->scrollOffset = st->selectedIdx - visibleRows + 1;
    }
    for (int i = 0; i < visibleRows; ++i) {
      int idx = st->scrollOffset + i;
      if (idx >= total) break;
      int ry = NEO_HEADER_H + i * rowH;
      bool sel = (idx == st->selectedIdx);
      const char* icon = (st->choiceType == 2)
                             ? (st->listSelected[idx] ? "[x]" : "[ ]")
                             : "\xef\x81\x94";
      neoui_draw_list_row(idx, ry, rowH, sel ? 1 : 0, icon,
                          sel ? NEO_TEXT_YELLOW : NEO_TEXT_BLUE,
                          st->listItems[idx].c_str(), "", "");
    }
    if (total > visibleRows) {
      neoui_draw_scrollbar(235, NEO_HEADER_H + 2, visibleRows * rowH - 4, total,
                           visibleRows, st->scrollOffset);
    }
  } else if (cn == "javax/microedition/lcdui/Form" ||
             vm.isInstanceOf(dispRef, "javax/microedition/lcdui/Form")) {
    int total = static_cast<int>(st->formItemRefs.size());
    int y = NEO_HEADER_H + 6;
    if (st->selectedIdx < st->scrollOffset) st->scrollOffset = st->selectedIdx;
    if (st->selectedIdx >= st->scrollOffset + 5) {
      st->scrollOffset = st->selectedIdx - 4;
    }
    for (int idx = st->scrollOffset; idx < total && y < 282; ++idx) {
      uint32_t itemRef = st->formItemRefs[idx];
      JObject* io = vm.getObj(itemRef);
      LcduiItemState* is = ensureItemState(vm, itemRef);
      if (!io || !is) continue;
      bool focused = (idx == st->selectedIdx);
      if (io->className == "javax/microedition/lcdui/TextField") {
        std::string val = focused ? neoui_input_get_text() : is->text;
        neoui_draw_input_box(8, y, 224, 42, focused ? 1 : 0, is->label.c_str(),
                             val.c_str(), "", (is->constraints & 0x10000) ? 1 : 0);
        y += 46;
      } else if (io->className == "javax/microedition/lcdui/Gauge") {
        int pct = (is->maxValue > 0) ? (is->value * 100) / is->maxValue : 0;
        std::string valStr =
            std::to_string(is->value) + "/" + std::to_string(is->maxValue);
        neoui_draw_slider_row(idx, y, 36, focused ? 1 : 0,
                              neoui_icon("sliders"), NEO_TEXT_BLUE,
                              is->label.c_str(), pct, valStr.c_str());
        y += 38;
      } else if (io->className == "javax/microedition/lcdui/ChoiceGroup") {
        std::string curVal =
            (!is->choices.empty() && is->selectedIdx >= 0 &&
             static_cast<size_t>(is->selectedIdx) < is->choices.size())
                ? ("< " + is->choices[is->selectedIdx] + " >")
                : "< - >";
        neoui_draw_list_row(idx, y, 36, focused ? 1 : 0, neoui_icon("check"),
                            NEO_TEXT_GREEN, is->label.c_str(), curVal.c_str(), "");
        y += 38;
      } else {
        // StringItem / generic Item
        if (!is->label.empty()) {
          neoui_draw_text(NEO_FONT_SMALL, focused ? NEO_TEXT_YELLOW : NEO_TEXT_BLUE,
                          10, y, 16, is->label.c_str(), 220);
          y += 16;
        }
        int usedH = neoui_draw_text_wrapped(
            NEO_FONT_SMALL, NEO_TEXT_WHITE, 10, y, 220, 286 - y,
            is->text.c_str(), 0);
        y += std::max(18, usedH + 6);
      }
    }
  } else if (cn == "javax/microedition/lcdui/TextBox" ||
             vm.isInstanceOf(dispRef, "javax/microedition/lcdui/TextBox")) {
    st->textContent = neoui_input_get_text();
    neoui_draw_input_box(8, NEO_HEADER_H + 8, 224, 196, 1,
                         title.c_str(), st->textContent.c_str(),
                         "Type with T9 keypad...", 0);
    neoui_draw_multitap_bar(0, 266, 240, 26, "* Mode | Backspace Del");
  } else if (cn == "javax/microedition/lcdui/Alert" ||
             vm.isInstanceOf(dispRef, "javax/microedition/lcdui/Alert")) {
    neoui_draw_modal_box(12, 54, 216, 210, neoui_icon("bell"),
                         NEO_TEXT_YELLOW, title.c_str());
    neoui_draw_text_wrapped(NEO_FONT_SMALL, NEO_TEXT_WHITE, 22, 94, 196, 158,
                            st->textContent.c_str(), st->scrollOffset);
    centerLbl = "Dismiss";
  }

  // Draw bottom softkey bar at Y = 320 - 26 = 294
  neoDrawSoftbar(ctx.neoWin->dpy, ctx.neoWin->pix, ctx.neoWin->gc,
                 ctx.neoWin->xftDraw, ctx.neoWin->theme, 240, 320, 26,
                 leftLbl, centerLbl, rightLbl);
}

}  // namespace remedy

#endif  // BANANARCHY_REMEDY_LCDUI_NATIVES_HPP
