// SPDX-License-Identifier: GPL-2.0-only
// ReMEdy J2ME (MIDP 2.0 / CLDC 1.1) Emulator for Bananarchy Linux
// Part 2: Complete CLDC 1.1 Java Virtual Machine, ClassLoader, Heap, and Scheduler

#ifndef BANANARCHY_REMEDY_JVM_HPP
#define BANANARCHY_REMEDY_JVM_HPP

#include "remedy_zip_rms.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace remedy {

class Jvm;
struct JThread;

// ---------------------------------------------------------------------------
// JVM Value Representation (32-bit & 64-bit computational types)
// ---------------------------------------------------------------------------
enum class JType : uint8_t {
  Void = 0,
  Int = 1,
  Long = 2,
  Float = 3,
  Double = 4,
  Ref = 5
};

struct JVal {
  JType type = JType::Int;
  union {
    int32_t i;
    int64_t l;
    float f;
    double d;
    uint32_t ref;
  };

  JVal() : type(JType::Int), l(0) {}

  static JVal MakeInt(int32_t v) {
    JVal x;
    x.type = JType::Int;
    x.l = 0;
    x.i = v;
    return x;
  }
  static JVal MakeLong(int64_t v) {
    JVal x;
    x.type = JType::Long;
    x.l = v;
    return x;
  }
  static JVal MakeFloat(float v) {
    JVal x;
    x.type = JType::Float;
    x.l = 0;
    x.f = v;
    return x;
  }
  static JVal MakeDouble(double v) {
    JVal x;
    x.type = JType::Double;
    x.d = v;
    return x;
  }
  static JVal MakeRef(uint32_t r) {
    JVal x;
    x.type = JType::Ref;
    x.l = 0;
    x.ref = r;
    return x;
  }
  static JVal Null() { return MakeRef(0); }
  static JVal FromInt(int32_t v) { return MakeInt(v); }
  static JVal FromLong(int64_t v) { return MakeLong(v); }
  static JVal FromFloat(float v) { return MakeFloat(v); }
  static JVal FromDouble(double v) { return MakeDouble(v); }
  static JVal FromRef(uint32_t r) { return MakeRef(r); }

  bool isCat2() const {
    return type == JType::Long || type == JType::Double;
  }
};

using JValue = JVal;

// ---------------------------------------------------------------------------
// Constant Pool & Class File Structures
// ---------------------------------------------------------------------------
enum CpTag : uint8_t {
  CP_None = 0,
  CP_Utf8 = 1,
  CP_Integer = 3,
  CP_Float = 4,
  CP_Long = 5,
  CP_Double = 6,
  CP_Class = 7,
  CP_String = 8,
  CP_Fieldref = 9,
  CP_Methodref = 10,
  CP_InterfaceMethodref = 11,
  CP_NameAndType = 12
};

struct CpEntry {
  CpTag tag = CP_None;
  std::string str;
  int32_t iVal = 0;
  int64_t lVal = 0;
  float fVal = 0.0f;
  double dVal = 0.0;
  uint16_t idx1 = 0;
  uint16_t idx2 = 0;
  uint32_t cachedStringRef = 0;
};

struct JFieldInfo {
  uint16_t accessFlags = 0;
  std::string name;
  std::string descriptor;
  bool hasConstantValue = false;
  uint16_t constantValueIndex = 0;
};

struct JExceptionEntry {
  uint16_t startPc = 0;
  uint16_t endPc = 0;
  uint16_t handlerPc = 0;
  uint16_t catchTypeIndex = 0;
  std::string catchClassName;
};

struct JMethodInfo {
  uint16_t accessFlags = 0;
  std::string name;
  std::string descriptor;
  bool hasCode = false;
  uint16_t maxStack = 0;
  uint16_t maxLocals = 0;
  std::vector<uint8_t> code;
  std::vector<JExceptionEntry> exceptionTable;
};

struct JClass;

// Native method handler signature:
// Receives (Jvm& vm, JThread& th, const std::vector<JVal>& args, JVal* outReturn)
// Returns true if normal return (or yield), false if an exception was thrown on `th`.
using NativeMethodFn = std::function<bool(
    Jvm&, JThread&, const std::vector<JVal>&, JVal*)>;

// Lazily resolved Fieldref / Methodref / InterfaceMethodref constant pool entry.
// Caches the decoded strings, the typed field key, the static field storage
// slot and a monomorphic inline cache for method dispatch so the interpreter
// hot path avoids per-instruction string copies, concatenation and hierarchy
// walks.
struct CpRefCache {
  bool ready = false;
  std::string cls;
  std::string name;
  std::string desc;
  std::string fieldKey;
  char descFirst = 'I';

  // getstatic / putstatic
  JVal* staticSlot = nullptr;

  // invoke*
  bool sigReady = false;
  uint16_t numParams = 0;
  JType returnType = JType::Void;
  bool icValid = false;
  std::string icClass;
  JClass* icTargetCls = nullptr;
  const JMethodInfo* icTargetMethod = nullptr;
  const NativeMethodFn* icNative = nullptr;
};

struct JClass {
  std::string name;
  std::string superName;
  uint16_t accessFlags = 0;
  std::vector<std::string> interfaces;
  std::vector<CpEntry> cp;
  std::vector<JFieldInfo> fields;
  std::vector<JMethodInfo> methods;
  std::unordered_map<std::string, JVal> staticFields;
  bool clinitStarted = false;
  bool clinitDone = false;

  const std::string& cpUtf8(uint16_t idx) const {
    static const std::string kEmpty;
    if (idx > 0 && idx < cp.size() && cp[idx].tag == CP_Utf8) {
      return cp[idx].str;
    }
    return kEmpty;
  }

  std::string cpClassName(uint16_t idx) const {
    if (idx > 0 && idx < cp.size() && cp[idx].tag == CP_Class) {
      return cpUtf8(cp[idx].idx1);
    }
    return "";
  }

  bool cpRef(uint16_t idx, std::string* outClass, std::string* outName,
             std::string* outDesc) const {
    if (idx == 0 || idx >= cp.size()) return false;
    const CpEntry& e = cp[idx];
    if (e.tag != CP_Fieldref && e.tag != CP_Methodref &&
        e.tag != CP_InterfaceMethodref) {
      return false;
    }
    if (outClass) *outClass = cpClassName(e.idx1);
    if (e.idx2 > 0 && e.idx2 < cp.size() &&
        cp[e.idx2].tag == CP_NameAndType) {
      if (outName) *outName = cpUtf8(cp[e.idx2].idx1);
      if (outDesc) *outDesc = cpUtf8(cp[e.idx2].idx2);
      return true;
    }
    return false;
  }

  std::vector<CpRefCache> refCache;

  CpRefCache& refAt(uint16_t idx) {
    if (refCache.size() != cp.size()) refCache.resize(cp.size());
    static CpRefCache kDummy;
    if (idx >= refCache.size()) return kDummy;
    CpRefCache& c = refCache[idx];
    if (!c.ready) {
      cpRef(idx, &c.cls, &c.name, &c.desc);
      c.fieldKey = c.desc.empty() ? c.name : (c.name + ":" + c.desc);
      c.descFirst = c.desc.empty() ? 'I' : c.desc[0];
      c.ready = true;
    }
    return c;
  }
};

// ---------------------------------------------------------------------------
// Heap Object Representation
// ---------------------------------------------------------------------------
enum class ArrayKind : uint8_t {
  None = 0,
  ByteOrBool = 1,
  Byte = 1,
  Char = 2,
  Short = 3,
  Int = 4,
  Long = 5,
  Float = 6,
  Double = 7,
  Ref = 8
};

struct JObject {
  uint32_t id = 0;
  std::string className;
  bool isString = false;
  std::string strUtf8;
  ArrayKind arrayKind = ArrayKind::None;
  std::vector<int8_t> byteArr;
  std::vector<uint16_t> charArr;
  std::vector<int16_t> shortArr;
  std::vector<int32_t> intArr;
  std::vector<int64_t> longArr;
  std::vector<float> floatArr;
  std::vector<double> doubleArr;
  std::vector<uint32_t> refArr;
  std::unordered_map<std::string, JVal> fields;
  std::shared_ptr<void> nativeData;
  int32_t nativeTag = 0;

  int32_t arrayLength() const {
    switch (arrayKind) {
      case ArrayKind::ByteOrBool: return static_cast<int32_t>(byteArr.size());
      case ArrayKind::Char: return static_cast<int32_t>(charArr.size());
      case ArrayKind::Short: return static_cast<int32_t>(shortArr.size());
      case ArrayKind::Int: return static_cast<int32_t>(intArr.size());
      case ArrayKind::Long: return static_cast<int32_t>(longArr.size());
      case ArrayKind::Float: return static_cast<int32_t>(floatArr.size());
      case ArrayKind::Double: return static_cast<int32_t>(doubleArr.size());
      case ArrayKind::Ref: return static_cast<int32_t>(refArr.size());
      default: return 0;
    }
  }

  static std::string makeFieldKey(const std::string& name,
                                  const std::string& desc) {
    return desc.empty() ? name : (name + ":" + desc);
  }

  JVal getField(const std::string& name, char descFirstChar = 'I') const {
    auto it = fields.find(name);
    if (it != fields.end()) return it->second;
    switch (descFirstChar) {
      case 'J': return JVal::MakeLong(0);
      case 'F': return JVal::MakeFloat(0.0f);
      case 'D': return JVal::MakeDouble(0.0);
      case 'L':
      case '[': return JVal::Null();
      default: return JVal::MakeInt(0);
    }
  }

  JVal getTypedField(const std::string& name, const std::string& desc) const {
    if (!desc.empty()) {
      auto it = fields.find(name + ":" + desc);
      if (it != fields.end()) return it->second;
    }
    return getField(name, desc.empty() ? 'I' : desc[0]);
  }

  void setField(const std::string& name, const JVal& v) {
    fields[name] = v;
  }

  void setTypedField(const std::string& name, const std::string& desc,
                     const JVal& v) {
    fields[makeFieldKey(name, desc)] = v;
  }
};

// ---------------------------------------------------------------------------
// Call Frame & Thread Representation
// ---------------------------------------------------------------------------
struct JFrame {
  JClass* cls = nullptr;
  const JMethodInfo* method = nullptr;
  uint32_t pc = 0;
  std::vector<JVal> locals;
  std::vector<JVal> stack;

  void push(const JVal& v) { stack.push_back(v); }
  JVal pop() {
    if (stack.empty()) return JVal::MakeInt(0);
    JVal v = stack.back();
    stack.pop_back();
    return v;
  }
  int32_t popInt() { return pop().i; }
  int64_t popLong() { return pop().l; }
  float popFloat() { return pop().f; }
  double popDouble() { return pop().d; }
  uint32_t popRef() { return pop().ref; }
};

enum class ThreadState : uint8_t {
  Runnable = 0,
  Sleeping = 1,
  Waiting = 2,
  Finished = 3
};

struct JThread {
  uint32_t id = 0;
  uint32_t threadObjRef = 0;
  ThreadState state = ThreadState::Runnable;
  int64_t wakeTimeMs = 0;
  uint32_t waitingOnRef = 0;
  bool yieldSlice = false;
  uint32_t pendingExceptionRef = 0;
  std::vector<JFrame> frames;
};

// ---------------------------------------------------------------------------
// Descriptor Argument Parser
// ---------------------------------------------------------------------------
struct MethodSigInfo {
  std::vector<JType> paramTypes;
  JType returnType = JType::Void;
};

inline JType charToJType(char c) {
  switch (c) {
    case 'B':
    case 'C':
    case 'I':
    case 'S':
    case 'Z':
      return JType::Int;
    case 'J':
      return JType::Long;
    case 'F':
      return JType::Float;
    case 'D':
      return JType::Double;
    case 'L':
    case '[':
      return JType::Ref;
    default:
      return JType::Void;
  }
}

inline MethodSigInfo parseMethodDescriptor(const std::string& desc) {
  MethodSigInfo info;
  size_t i = 0;
  if (i < desc.size() && desc[i] == '(') ++i;
  while (i < desc.size() && desc[i] != ')') {
    char c = desc[i];
    if (c == '[') {
      while (i < desc.size() && desc[i] == '[') ++i;
      if (i < desc.size() && desc[i] == 'L') {
        while (i < desc.size() && desc[i] != ';') ++i;
      }
      if (i < desc.size()) ++i;
      info.paramTypes.push_back(JType::Ref);
    } else if (c == 'L') {
      while (i < desc.size() && desc[i] != ';') ++i;
      if (i < desc.size()) ++i;
      info.paramTypes.push_back(JType::Ref);
    } else {
      info.paramTypes.push_back(charToJType(c));
      ++i;
    }
  }
  if (i < desc.size() && desc[i] == ')') ++i;
  if (i < desc.size()) {
    info.returnType = charToJType(desc[i]);
  }
  return info;
}

// ---------------------------------------------------------------------------
// Complete CLDC 1.1 JVM Engine
// ---------------------------------------------------------------------------
class Jvm {
 public:
  ZipArchive* jar = nullptr;
  MidletSuiteInfo* suiteInfo = nullptr;
  RmsManager* rms = nullptr;
  bool exitRequested = false;
  std::function<void(const JObject&, const std::function<void(uint32_t)>&)>
      traceNativeRefs;
  std::function<void(const std::function<void(uint32_t)>&)> traceExtraRoots;

  Jvm() {
    heap_.emplace_back();  // id 0 == null
    initBuiltinSuperMap();
  }

  explicit Jvm(ZipArchive* j) : Jvm() { jar = j; }

  static int64_t NowMs() { return nowMs(); }

  // Heap allocation helpers
  JObject* getObj(uint32_t ref) {
    if (ref == 0 || ref >= heap_.size() || heap_[ref].id == 0) return nullptr;
    return &heap_[ref];
  }

  const JObject* getObj(uint32_t ref) const {
    if (ref == 0 || ref >= heap_.size() || heap_[ref].id == 0) return nullptr;
    return &heap_[ref];
  }

  uint32_t allocHeapSlot(JObject&& obj) {
    if (!freeSlots_.empty()) {
      uint32_t id = freeSlots_.back();
      freeSlots_.pop_back();
      obj.id = id;
      heap_[id] = std::move(obj);
      return id;
    }
    uint32_t id = static_cast<uint32_t>(heap_.size());
    obj.id = id;
    heap_.push_back(std::move(obj));
    return id;
  }

  uint32_t allocObject(const std::string& className) {
    JObject obj;
    obj.className = className;
    uint32_t id = allocHeapSlot(std::move(obj));
    initInstanceDefaultFields(id, className);
    return id;
  }

  uint32_t allocObject(const std::string& className,
                       const std::string& detailMsg) {
    uint32_t id = allocObject(className);
    if (!detailMsg.empty()) {
      uint32_t sref = allocString(detailMsg);
      heap_[id].setField("detailMessage", JVal::MakeRef(sref));
    }
    return id;
  }

  std::string readString(uint32_t ref) const { return getStringUtf8(ref); }

  uint32_t allocString(const std::string& utf8) {
    JObject obj;
    obj.className = "java/lang/String";
    obj.isString = true;
    obj.strUtf8 = utf8;
    return allocHeapSlot(std::move(obj));
  }

  uint32_t internString(const std::string& utf8) {
    auto it = internPool_.find(utf8);
    if (it != internPool_.end()) return it->second;
    uint32_t id = allocString(utf8);
    internPool_[utf8] = id;
    return id;
  }

  std::string getStringUtf8(uint32_t ref) const {
    const JObject* o = getObj(ref);
    if (!o) return "";
    if (o->isString) return o->strUtf8;
    auto it = o->fields.find("value");
    if (it != o->fields.end() && it->second.ref != 0) {
      const JObject* arr = getObj(it->second.ref);
      if (arr && arr->arrayKind == ArrayKind::Char) {
        std::string s;
        for (uint16_t ch : arr->charArr) {
          if (ch < 0x80) {
            s.push_back(static_cast<char>(ch));
          } else if (ch < 0x800) {
            s.push_back(static_cast<char>(0xC0 | (ch >> 6)));
            s.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
          } else {
            s.push_back(static_cast<char>(0xE0 | (ch >> 12)));
            s.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
            s.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
          }
        }
        return s;
      }
    }
    return o->strUtf8;
  }

  static std::vector<uint16_t> utf8ToU16(const std::string& s) {
    std::vector<uint16_t> out;
    size_t i = 0;
    while (i < s.size()) {
      unsigned char c = static_cast<unsigned char>(s[i]);
      if (c < 0x80) {
        out.push_back(c);
        ++i;
      } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
        uint16_t cp = ((c & 0x1F) << 6) |
                      (static_cast<unsigned char>(s[i + 1]) & 0x3F);
        out.push_back(cp);
        i += 2;
      } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
        uint16_t cp = ((c & 0x0F) << 12) |
                      ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                      (static_cast<unsigned char>(s[i + 2]) & 0x3F);
        out.push_back(cp);
        i += 3;
      } else {
        out.push_back('?');
        ++i;
      }
    }
    return out;
  }

  static std::string u16ToUtf8(const uint16_t* chars, size_t len) {
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
      uint16_t ch = chars[i];
      if (ch < 0x80) {
        out.push_back(static_cast<char>(ch));
      } else if (ch < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (ch >> 6)));
        out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
      } else {
        out.push_back(static_cast<char>(0xE0 | (ch >> 12)));
        out.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
      }
    }
    return out;
  }

  uint32_t allocPrimitiveArray(uint8_t atype, int32_t count) {
    if (count < 0) count = 0;
    JObject obj;
    switch (atype) {
      case 4:  // T_BOOLEAN
        obj.className = "[Z";
        obj.arrayKind = ArrayKind::ByteOrBool;
        obj.byteArr.assign(count, 0);
        break;
      case 5:  // T_CHAR
        obj.className = "[C";
        obj.arrayKind = ArrayKind::Char;
        obj.charArr.assign(count, 0);
        break;
      case 6:  // T_FLOAT
        obj.className = "[F";
        obj.arrayKind = ArrayKind::Float;
        obj.floatArr.assign(count, 0.0f);
        break;
      case 7:  // T_DOUBLE
        obj.className = "[D";
        obj.arrayKind = ArrayKind::Double;
        obj.doubleArr.assign(count, 0.0);
        break;
      case 8:  // T_BYTE
        obj.className = "[B";
        obj.arrayKind = ArrayKind::ByteOrBool;
        obj.byteArr.assign(count, 0);
        break;
      case 9:  // T_SHORT
        obj.className = "[S";
        obj.arrayKind = ArrayKind::Short;
        obj.shortArr.assign(count, 0);
        break;
      case 10:  // T_INT
        obj.className = "[I";
        obj.arrayKind = ArrayKind::Int;
        obj.intArr.assign(count, 0);
        break;
      case 11:  // T_LONG
        obj.className = "[J";
        obj.arrayKind = ArrayKind::Long;
        obj.longArr.assign(count, 0);
        break;
      default:
        obj.className = "[I";
        obj.arrayKind = ArrayKind::Int;
        obj.intArr.assign(count, 0);
        break;
    }
    return allocHeapSlot(std::move(obj));
  }

  uint32_t allocRefArray(const std::string& elemClass, int32_t count) {
    if (count < 0) count = 0;
    JObject obj;
    if (!elemClass.empty() && elemClass[0] == '[') {
      obj.className = "[" + elemClass;
    } else {
      obj.className = "[L" + elemClass + ";";
    }
    obj.arrayKind = ArrayKind::Ref;
    obj.refArr.assign(count, 0);
    return allocHeapSlot(std::move(obj));
  }

  uint32_t allocMultiArray(const std::string& desc, const int32_t* dims,
                           int numDims) {
    if (numDims <= 0) return 0;
    int32_t len = std::max<int32_t>(0, dims[0]);
    if (numDims == 1) {
      if (desc.size() >= 2 && desc[0] == '[') {
        char c = desc[1];
        switch (c) {
          case 'Z': return allocPrimitiveArray(4, len);
          case 'C': return allocPrimitiveArray(5, len);
          case 'F': return allocPrimitiveArray(6, len);
          case 'D': return allocPrimitiveArray(7, len);
          case 'B': return allocPrimitiveArray(8, len);
          case 'S': return allocPrimitiveArray(9, len);
          case 'I': return allocPrimitiveArray(10, len);
          case 'J': return allocPrimitiveArray(11, len);
          case 'L': {
            std::string sub = desc.substr(2);
            if (!sub.empty() && sub.back() == ';') sub.pop_back();
            return allocRefArray(sub, len);
          }
          default:
            return allocRefArray(desc.substr(1), len);
        }
      }
      return allocPrimitiveArray(10, len);
    }
    std::string subDesc = desc.substr(1);
    uint32_t outer = allocRefArray(subDesc, len);
    for (int32_t i = 0; i < len; ++i) {
      uint32_t child = allocMultiArray(subDesc, dims + 1, numDims - 1);
      heap_[outer].refArr[i] = child;
    }
    return outer;
  }

  // Native method registration
  using SimpleNativeFn = std::function<JVal(Jvm&, JThread&, JVal*)>;

  void registerNative(const std::string& className,
                      const std::string& methodName,
                      const std::string& descriptor,
                      NativeMethodFn fn) {
    natives_[className + "." + methodName + descriptor] = fn;
    // Also register wildcard descriptor if descriptor == "*"
    if (descriptor == "*") {
      nativesWildcard_[className + "." + methodName] = fn;
    }
  }

  void registerNative(const std::string& className,
                      const std::string& methodName,
                      const std::string& descriptor,
                      SimpleNativeFn sfn) {
    NativeMethodFn wrapper = [sfn](Jvm& v, JThread& th,
                                   const std::vector<JVal>& args,
                                   JVal* outRet) -> bool {
      JVal padded[16]{};
      size_t n = std::min<size_t>(args.size(), 16);
      for (size_t i = 0; i < n; ++i) padded[i] = args[i];
      JVal res = sfn(v, th, padded);
      if (outRet) *outRet = res;
      return th.pendingExceptionRef == 0;
    };
    registerNative(className, methodName, descriptor, wrapper);
  }

  void registerWildcardNative(const std::string& className,
                              const std::string& methodName,
                              SimpleNativeFn sfn) {
    registerNative(className, methodName, "*", std::move(sfn));
  }

  NativeMethodFn findNative(const std::string& className,
                            const std::string& methodName,
                            const std::string& descriptor) const {
    const NativeMethodFn* p = findNativePtr(className, methodName, descriptor);
    return p ? *p : NativeMethodFn{};
  }

  // Pointer variant (unordered_map values are address-stable) used by the
  // interpreter's inline caches to avoid copying std::function objects.
  const NativeMethodFn* findNativePtr(const std::string& className,
                                      const std::string& methodName,
                                      const std::string& descriptor) const {
    std::string cur = className;
    while (!cur.empty()) {
      auto it = natives_.find(cur + "." + methodName + descriptor);
      if (it != natives_.end()) return &it->second;
      auto wit = nativesWildcard_.find(cur + "." + methodName);
      if (wit != nativesWildcard_.end()) return &wit->second;
      cur = getSuperClassName(cur);
    }
    return nullptr;
  }

  // Class loading & hierarchy queries
  JClass* loadClass(const std::string& rawName) {
    std::string name = rawName;
    for (char& c : name) {
      if (c == '.') c = '/';
    }
    if (!name.empty() && name[0] == 'L' && name.back() == ';') {
      name = name.substr(1, name.size() - 2);
    }
    auto it = classes_.find(name);
    if (it != classes_.end()) return it->second.get();

    if (jar) {
      std::vector<uint8_t> bytes;
      if (jar->extractEntry(name + ".class", &bytes)) {
        auto cls = std::make_unique<JClass>();
        if (parseClassBytes(bytes, cls.get())) {
          JClass* ptr = cls.get();
          classes_[name] = std::move(cls);
          initStaticDefaultFields(ptr);
          return ptr;
        }
      }
    }
    return nullptr;
  }

  std::string getSuperClassName(const std::string& className) const {
    if (className.empty() || className == "java/lang/Object") return "";
    if (className[0] == '[') return "java/lang/Object";
    auto it = classes_.find(className);
    if (it != classes_.end() && it->second) {
      return it->second->superName;
    }
    auto bit = builtinSupers_.find(className);
    if (bit != builtinSupers_.end()) return bit->second;
    return "java/lang/Object";
  }

  bool isSubclassOf(const std::string& subClass,
                    const std::string& targetClass) {
    if (subClass == targetClass || targetClass == "java/lang/Object") {
      return true;
    }
    if (subClass.empty()) return false;
    if (subClass[0] == '[' && targetClass[0] == '[') {
      return true;
    }
    std::string cur = subClass;
    int depth = 0;
    while (!cur.empty() && depth++ < 32) {
      if (cur == targetClass) return true;
      JClass* cls = loadClass(cur);
      if (cls) {
        for (const std::string& iface : cls->interfaces) {
          if (iface == targetClass || isSubclassOf(iface, targetClass)) {
            return true;
          }
        }
        cur = cls->superName;
      } else {
        cur = getSuperClassName(cur);
      }
    }
    return false;
  }

  bool isInstanceOf(uint32_t objRef, const std::string& targetClass) {
    const JObject* o = getObj(objRef);
    if (!o) return false;
    return isSubclassOf(o->className, targetClass);
  }

  // Find a bytecode method across class hierarchy
  std::pair<JClass*, const JMethodInfo*> resolveMethod(
      const std::string& startClass, const std::string& methodName,
      const std::string& descriptor, bool /*isStatic*/ = false) {
    JClass* c = nullptr;
    const JMethodInfo* m = nullptr;
    resolveBytecodeMethod(startClass, methodName, descriptor, &c, &m);
    return {c, m};
  }

  bool invokeManagedSync(JThread& th, JClass* cls, const JMethodInfo* m,
                         const std::vector<JVal>& args,
                         int maxSteps = 50000000) {
    if (!cls || !m || !m->hasCode) return false;
    size_t depth = th.frames.size();
    pushBytecodeFrame(th, cls, m, args);
    return runThreadUntilReturn(th, depth, maxSteps, nullptr);
  }

  void stepThreads(int maxInstructions = 15000) {
    for (size_t i = 0; i < threads_.size(); ++i) {
      if (threads_[i]) {
        stepThreadQuantum(*threads_[i], maxInstructions);
      }
    }
  }

  // True when at least one scheduled Java thread can make progress right now
  // (runnable, or sleeping/waiting with an already-expired wake deadline).
  bool anyThreadReady() const {
    int64_t now = nowMs();
    for (const auto& th : threads_) {
      if (!th || th->frames.empty()) continue;
      if (th->state == ThreadState::Runnable) return true;
      if ((th->state == ThreadState::Sleeping ||
           th->state == ThreadState::Waiting) &&
          th->wakeTimeMs > 0 && now >= th->wakeTimeMs) {
        return true;
      }
    }
    return false;
  }
  bool resolveBytecodeMethod(const std::string& startClass,
                             const std::string& methodName,
                             const std::string& descriptor,
                             JClass** outClass,
                             const JMethodInfo** outMethod) {
    std::string cur = startClass;
    int depth = 0;
    while (!cur.empty() && depth++ < 32) {
      JClass* cls = loadClass(cur);
      if (!cls) break;
      for (const auto& m : cls->methods) {
        if (m.name == methodName && m.descriptor == descriptor && m.hasCode) {
          if (outClass) *outClass = cls;
          if (outMethod) *outMethod = &m;
          return true;
        }
      }
      cur = cls->superName;
    }
    return false;
  }

  // Ensure <clinit> has executed on a class and its superclasses
  void ensureClassInitialized(JClass* cls) {
    if (!cls || cls->clinitStarted || cls->clinitDone) return;
    cls->clinitStarted = true;
    if (!cls->superName.empty() && cls->superName != "java/lang/Object") {
      JClass* sup = loadClass(cls->superName);
      if (sup) ensureClassInitialized(sup);
    }
    for (const auto& m : cls->methods) {
      if (m.name == "<clinit>" && m.descriptor == "()V" && m.hasCode) {
        JThread tempThread;
        tempThread.id = 9999;
        pushBytecodeFrame(tempThread, cls, &m, {});
        runThreadUntilReturn(tempThread, 0, 20000000);
        break;
      }
    }
    cls->clinitDone = true;
  }

  // Create and manage Java threads
  JThread* createThread(uint32_t threadObjRef = 0) {
    auto th = std::make_unique<JThread>();
    th->id = nextThreadId_++;
    th->threadObjRef = threadObjRef;
    JThread* ptr = th.get();
    threads_.push_back(std::move(th));
    return ptr;
  }

  std::vector<std::unique_ptr<JThread>>& threads() { return threads_; }

  void notifyWaiters(uint32_t monitorRef, bool all) {
    for (auto& th : threads_) {
      if (th->state == ThreadState::Waiting &&
          th->waitingOnRef == monitorRef) {
        th->state = ThreadState::Runnable;
        th->waitingOnRef = 0;
        th->wakeTimeMs = 0;
        if (!all) break;
      }
    }
  }

  void pushBytecodeFrame(JThread& th, JClass* cls, const JMethodInfo* m,
                         const std::vector<JVal>& args) {
    ensureClassInitialized(cls);
    JFrame f;
    f.cls = cls;
    f.method = m;
    f.pc = 0;
    size_t numLocals = std::max<size_t>(m->maxLocals + 4, args.size() * 2 + 4);
    f.locals.resize(numLocals);
    f.stack.reserve(static_cast<size_t>(m->maxStack) + 4);
    size_t localIdx = 0;
    for (const JVal& a : args) {
      if (localIdx >= f.locals.size()) f.locals.resize(localIdx + 4);
      f.locals[localIdx] = a;
      localIdx += a.isCat2() ? 2 : 1;
    }
    th.frames.push_back(std::move(f));
  }

  // Synchronously invoke a method on an object (e.g. MIDlet.startApp, Canvas.paint,
  // Canvas.keyPressed, CommandListener.commandAction, Runnable.run)
  bool invokeMethodSync(uint32_t objRef, const std::string& methodName,
                        const std::string& descriptor,
                        const std::vector<JVal>& extraArgs = {},
                        JVal* outRet = nullptr,
                        int maxSteps = 50000000) {
    JObject* obj = getObj(objRef);
    if (!obj) return false;
    std::vector<JVal> allArgs;
    allArgs.reserve(1 + extraArgs.size());
    allArgs.push_back(JVal::MakeRef(objRef));
    for (const auto& a : extraArgs) allArgs.push_back(a);

    JClass* targetCls = nullptr;
    const JMethodInfo* targetMethod = nullptr;
    if (resolveBytecodeMethod(obj->className, methodName, descriptor,
                              &targetCls, &targetMethod)) {
      JThread syncTh;
      syncTh.id = 9000;
      pushBytecodeFrame(syncTh, targetCls, targetMethod, allArgs);
      return runThreadUntilReturn(syncTh, 0, maxSteps, outRet);
    }
    NativeMethodFn nat = findNative(obj->className, methodName, descriptor);
    if (nat) {
      JThread syncTh;
      syncTh.id = 9000;
      JVal ret;
      bool ok = nat(*this, syncTh, allArgs, &ret);
      if (outRet) *outRet = ret;
      return ok;
    }
    return false;
  }

  void throwException(JThread& th, const std::string& excClass,
                      const std::string& message = "") {
    uint32_t ref = allocObject(excClass);
    if (!message.empty()) {
      uint32_t msgRef = allocString(message);
      heap_[ref].setField("detailMessage", JVal::MakeRef(msgRef));
    }
    th.pendingExceptionRef = ref;
  }

  // Execute up to `maxSteps` bytecode instructions on `th` until `th.frames.size() <= targetDepth`
  bool runThreadUntilReturn(JThread& th, size_t targetDepth, int maxSteps,
                            JVal* outRet = nullptr) {
    activeSyncThreads_.push_back(&th);
    int steps = 0;
    bool ok = true;
    while (steps < maxSteps && th.frames.size() > targetDepth &&
           !exitRequested) {
      if (!stepOneInstruction(th, outRet, targetDepth)) {
        ok = false;
        break;
      }
      if (th.yieldSlice || th.state != ThreadState::Runnable) {
        th.yieldSlice = false;
        th.state = ThreadState::Runnable;
        th.wakeTimeMs = 0;
        th.waitingOnRef = 0;
        stepThreads(5000);
      }
      ++steps;
    }
    if (!activeSyncThreads_.empty() && activeSyncThreads_.back() == &th) {
      activeSyncThreads_.pop_back();
    } else {
      activeSyncThreads_.erase(
          std::remove(activeSyncThreads_.begin(), activeSyncThreads_.end(), &th),
          activeSyncThreads_.end());
    }
    return ok && th.pendingExceptionRef == 0;
  }

  // Execute a quantum slice of instructions on a scheduled thread
  void stepThreadQuantum(JThread& th, int maxInstructions) {
    if (th.state == ThreadState::Finished || th.frames.empty()) {
      th.state = ThreadState::Finished;
      return;
    }
    int64_t now = nowMs();
    if (th.state == ThreadState::Sleeping) {
      if (now >= th.wakeTimeMs) {
        th.state = ThreadState::Runnable;
        th.wakeTimeMs = 0;
      } else {
        return;
      }
    } else if (th.state == ThreadState::Waiting) {
      if (th.wakeTimeMs > 0 && now >= th.wakeTimeMs) {
        th.state = ThreadState::Runnable;
        th.waitingOnRef = 0;
        th.wakeTimeMs = 0;
      } else {
        return;
      }
    }

    th.yieldSlice = false;
    int steps = 0;
    while (steps < maxInstructions && !th.frames.empty() &&
           th.state == ThreadState::Runnable && !th.yieldSlice &&
           !exitRequested) {
      if (!stepOneInstruction(th, nullptr, 0)) {
        break;
      }
      ++steps;
    }
    if (th.frames.empty()) {
      th.state = ThreadState::Finished;
    }
  }

  // Auto-discover any MIDlet class in the JAR if MANIFEST.MF was missing MIDlet-1
  std::string discoverMidletClassFromJar() {
    if (!jar) return "";
    for (const auto& e : jar->entries()) {
      if (e.name.size() > 6 &&
          e.name.substr(e.name.size() - 6) == ".class") {
        std::string cname = e.name.substr(0, e.name.size() - 6);
        JClass* cls = loadClass(cname);
        if (cls && isSubclassOf(cname, "javax/microedition/midlet/MIDlet")) {
          return cname;
        }
      }
    }
    return "";
  }

  static constexpr int64_t kTotalHeapBudgetBytes = 64LL * 1024 * 1024;

  int64_t totalHeapBytes() const { return kTotalHeapBudgetBytes; }

  int64_t usedHeapBytes() const {
    int64_t used = 0;
    for (size_t i = 1; i < heap_.size(); ++i) {
      const JObject& o = heap_[i];
      if (o.id == 0) continue;
      used += 64;
      used += static_cast<int64_t>(o.strUtf8.size());
      used += static_cast<int64_t>(o.byteArr.size());
      used += static_cast<int64_t>(o.charArr.size()) * 2;
      used += static_cast<int64_t>(o.shortArr.size()) * 2;
      used += static_cast<int64_t>(o.intArr.size()) * 4;
      used += static_cast<int64_t>(o.longArr.size()) * 8;
      used += static_cast<int64_t>(o.floatArr.size()) * 4;
      used += static_cast<int64_t>(o.doubleArr.size()) * 8;
      used += static_cast<int64_t>(o.refArr.size()) * 4;
      used += static_cast<int64_t>(o.fields.size()) * 32;
    }
    return std::min<int64_t>(used, kTotalHeapBudgetBytes - 4 * 1024 * 1024);
  }

  int64_t freeHeapBytes() const {
    return std::max<int64_t>(4 * 1024 * 1024,
                             kTotalHeapBudgetBytes - usedHeapBytes());
  }

  // Mark-and-sweep garbage collector over Jvm::heap_
  size_t collectGarbage(const std::vector<uint32_t>& extraRoots = {}) {
    if (heap_.size() <= 1) return 0;
    std::vector<uint8_t> marked(heap_.size(), 0);
    std::vector<uint32_t> worklist;
    worklist.reserve(1024);

    auto markRef = [&](uint32_t r) {
      if (r > 0 && r < heap_.size() && !marked[r] && heap_[r].id != 0) {
        marked[r] = 1;
        worklist.push_back(r);
      }
    };

    for (uint32_t r : extraRoots) markRef(r);
    if (traceExtraRoots) traceExtraRoots(markRef);
    for (const auto& kv : internPool_) markRef(kv.second);

    for (const auto& ckv : classes_) {
      const JClass* cls = ckv.second.get();
      if (!cls) continue;
      for (const auto& fkv : cls->staticFields) {
        if (fkv.second.type == JType::Ref) markRef(fkv.second.ref);
      }
      for (const auto& ce : cls->cp) {
        if (ce.cachedStringRef != 0) markRef(ce.cachedStringRef);
      }
    }

    auto markThread = [&](const JThread& th) {
      markRef(th.threadObjRef);
      markRef(th.pendingExceptionRef);
      markRef(th.waitingOnRef);
      for (const auto& f : th.frames) {
        for (const auto& lv : f.locals) {
          if (lv.type == JType::Ref) markRef(lv.ref);
        }
        for (const auto& sv : f.stack) {
          if (sv.type == JType::Ref) markRef(sv.ref);
        }
      }
    };

    for (const auto& th : threads_) {
      if (th) markThread(*th);
    }
    for (const JThread* sth : activeSyncThreads_) {
      if (sth) markThread(*sth);
    }

    while (!worklist.empty()) {
      uint32_t cur = worklist.back();
      worklist.pop_back();
      const JObject& obj = heap_[cur];
      for (uint32_t r : obj.refArr) markRef(r);
      for (const auto& fkv : obj.fields) {
        if (fkv.second.type == JType::Ref) markRef(fkv.second.ref);
      }
      if (traceNativeRefs && obj.nativeData) {
        traceNativeRefs(obj, markRef);
      }
    }

    freeSlots_.clear();
    size_t swept = 0;
    for (uint32_t i = static_cast<uint32_t>(heap_.size()) - 1; i >= 1; --i) {
      if (!marked[i]) {
        if (heap_[i].id != 0) {
          heap_[i] = JObject{};
          ++swept;
        }
        freeSlots_.push_back(i);
      }
    }

    // Reap finished background threads that have no remaining frames
    threads_.erase(
        std::remove_if(threads_.begin(), threads_.end(),
                       [](const std::unique_ptr<JThread>& t) {
                         return !t ||
                                (t->state == ThreadState::Finished &&
                                 t->frames.empty());
                       }),
        threads_.end());

    return swept;
  }

  JVal* resolveStaticSlot(const std::string& className,
                          const std::string& fieldName,
                          const std::string& desc) {
    std::string fkey = JObject::makeFieldKey(fieldName, desc);
    JClass* cls = loadClass(className);
    if (!cls) {
      std::string name = className;
      for (char& c : name) {
        if (c == '.') c = '/';
      }
      if (!name.empty() && name[0] == 'L' && name.back() == ';') {
        name = name.substr(1, name.size() - 2);
      }
      auto synth = std::make_unique<JClass>();
      synth->name = name;
      synth->superName = getSuperClassName(name);
      synth->clinitStarted = true;
      synth->clinitDone = true;
      cls = synth.get();
      classes_[name] = std::move(synth);
    }
    JVal* s = findStaticSlotIn(cls, fkey, fieldName, 0);
    if (s) return s;
    auto ins = cls->staticFields.emplace(
        fkey, defaultValueForDesc(desc.empty() ? 'I' : desc[0]));
    return &ins.first->second;
  }

  JVal getStaticFieldVal(const std::string& className,
                         const std::string& fieldName,
                         const std::string& desc) {
    JVal* s = resolveStaticSlot(className, fieldName, desc);
    if (s) return *s;
    return defaultValueForDesc(desc.empty() ? 'I' : desc[0]);
  }

  void setStaticFieldVal(const std::string& className,
                         const std::string& fieldName,
                         const std::string& desc,
                         const JVal& val) {
    JVal* s = resolveStaticSlot(className, fieldName, desc);
    if (s) *s = val;
  }

 private:
  std::deque<JObject> heap_;
  std::vector<uint32_t> freeSlots_;
  std::vector<JThread*> activeSyncThreads_;
  std::unordered_map<std::string, uint32_t> internPool_;
  std::unordered_map<std::string, std::unique_ptr<JClass>> classes_;
  std::unordered_map<std::string, std::string> builtinSupers_;
  std::unordered_map<std::string, NativeMethodFn> natives_;
  std::unordered_map<std::string, NativeMethodFn> nativesWildcard_;
  std::vector<std::unique_ptr<JThread>> threads_;
  uint32_t nextThreadId_ = 1;

  void initBuiltinSuperMap() {
    builtinSupers_["javax/microedition/midlet/MIDlet"] = "java/lang/Object";
    builtinSupers_["javax/microedition/lcdui/Displayable"] = "java/lang/Object";
    builtinSupers_["javax/microedition/lcdui/Canvas"] =
        "javax/microedition/lcdui/Displayable";
    builtinSupers_["javax/microedition/lcdui/game/GameCanvas"] =
        "javax/microedition/lcdui/Canvas";
    builtinSupers_["com/nokia/mid/ui/FullCanvas"] =
        "javax/microedition/lcdui/Canvas";
    builtinSupers_["javax/microedition/lcdui/Screen"] =
        "javax/microedition/lcdui/Displayable";
    builtinSupers_["javax/microedition/lcdui/Form"] =
        "javax/microedition/lcdui/Screen";
    builtinSupers_["javax/microedition/lcdui/List"] =
        "javax/microedition/lcdui/Screen";
    builtinSupers_["javax/microedition/lcdui/TextBox"] =
        "javax/microedition/lcdui/Screen";
    builtinSupers_["javax/microedition/lcdui/Alert"] =
        "javax/microedition/lcdui/Screen";
    builtinSupers_["javax/microedition/lcdui/Item"] = "java/lang/Object";
    builtinSupers_["javax/microedition/lcdui/StringItem"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/ImageItem"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/TextField"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/ChoiceGroup"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/Gauge"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/DateField"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/Spacer"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/CustomItem"] =
        "javax/microedition/lcdui/Item";
    builtinSupers_["javax/microedition/lcdui/game/Layer"] = "java/lang/Object";
    builtinSupers_["javax/microedition/lcdui/game/Sprite"] =
        "javax/microedition/lcdui/game/Layer";
    builtinSupers_["javax/microedition/lcdui/game/TiledLayer"] =
        "javax/microedition/lcdui/game/Layer";
    builtinSupers_["javax/microedition/m3g/Object3D"] = "java/lang/Object";
    builtinSupers_["javax/microedition/m3g/Transformable"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/Node"] =
        "javax/microedition/m3g/Transformable";
    builtinSupers_["javax/microedition/m3g/Group"] =
        "javax/microedition/m3g/Node";
    builtinSupers_["javax/microedition/m3g/World"] =
        "javax/microedition/m3g/Group";
    builtinSupers_["javax/microedition/m3g/Camera"] =
        "javax/microedition/m3g/Node";
    builtinSupers_["javax/microedition/m3g/Light"] =
        "javax/microedition/m3g/Node";
    builtinSupers_["javax/microedition/m3g/Mesh"] =
        "javax/microedition/m3g/Node";
    builtinSupers_["javax/microedition/m3g/MorphingMesh"] =
        "javax/microedition/m3g/Mesh";
    builtinSupers_["javax/microedition/m3g/SkinnedMesh"] =
        "javax/microedition/m3g/Mesh";
    builtinSupers_["javax/microedition/m3g/Sprite3D"] =
        "javax/microedition/m3g/Node";
    builtinSupers_["javax/microedition/m3g/Texture2D"] =
        "javax/microedition/m3g/Transformable";
    builtinSupers_["javax/microedition/m3g/VertexBuffer"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/VertexArray"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/IndexBuffer"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/TriangleStripArray"] =
        "javax/microedition/m3g/IndexBuffer";
    builtinSupers_["javax/microedition/m3g/Appearance"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/PolygonMode"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/CompositingMode"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/Material"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/Fog"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/Image2D"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["javax/microedition/m3g/Background"] =
        "javax/microedition/m3g/Object3D";
    builtinSupers_["java/io/ByteArrayInputStream"] = "java/io/InputStream";
    builtinSupers_["java/io/DataInputStream"] = "java/io/InputStream";
    builtinSupers_["java/io/ByteArrayOutputStream"] = "java/io/OutputStream";
    builtinSupers_["java/io/DataOutputStream"] = "java/io/OutputStream";
    builtinSupers_["java/io/PrintStream"] = "java/io/OutputStream";
    builtinSupers_["java/io/InputStreamReader"] = "java/io/Reader";
    builtinSupers_["java/io/OutputStreamWriter"] = "java/io/Writer";
    builtinSupers_["java/util/Stack"] = "java/util/Vector";
    builtinSupers_["java/util/TimerTask"] = "java/lang/Object";
    builtinSupers_["java/lang/Throwable"] = "java/lang/Object";
    builtinSupers_["java/lang/Exception"] = "java/lang/Throwable";
    builtinSupers_["java/lang/RuntimeException"] = "java/lang/Exception";
    builtinSupers_["java/lang/NullPointerException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/ArrayIndexOutOfBoundsException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/ArithmeticException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/IllegalArgumentException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/IllegalStateException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/ClassCastException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/NumberFormatException"] =
        "java/lang/IllegalArgumentException";
    builtinSupers_["java/lang/IndexOutOfBoundsException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/StringIndexOutOfBoundsException"] =
        "java/lang/IndexOutOfBoundsException";
    builtinSupers_["java/lang/NegativeArraySizeException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/SecurityException"] =
        "java/lang/RuntimeException";
    builtinSupers_["java/lang/OutOfMemoryError"] = "java/lang/Throwable";
    builtinSupers_["java/lang/Error"] = "java/lang/Throwable";
    builtinSupers_["java/io/IOException"] = "java/lang/Exception";
    builtinSupers_["java/io/EOFException"] = "java/io/IOException";
    builtinSupers_["java/io/UnsupportedEncodingException"] =
        "java/io/IOException";
    builtinSupers_["javax/microedition/io/ConnectionNotFoundException"] =
        "java/io/IOException";
    builtinSupers_["javax/bluetooth/BluetoothStateException"] =
        "java/io/IOException";
    builtinSupers_["javax/microedition/media/MediaException"] =
        "java/lang/Exception";
    builtinSupers_["javax/microedition/rms/RecordStoreException"] =
        "java/lang/Exception";
    builtinSupers_["javax/microedition/rms/RecordStoreNotFoundException"] =
        "javax/microedition/rms/RecordStoreException";
    builtinSupers_["javax/microedition/rms/InvalidRecordIDException"] =
        "javax/microedition/rms/RecordStoreException";
  }

  void initStaticDefaultFields(JClass* cls) {
    if (!cls) return;
    for (const auto& f : cls->fields) {
      if ((f.accessFlags & 0x0008) == 0) continue;  // ACC_STATIC
      char d = f.descriptor.empty() ? 'I' : f.descriptor[0];
      JVal v = JVal::MakeInt(0);
      if (d == 'J') v = JVal::MakeLong(0);
      else if (d == 'F') v = JVal::MakeFloat(0.0f);
      else if (d == 'D') v = JVal::MakeDouble(0.0);
      else if (d == 'L' || d == '[') v = JVal::Null();

      if (f.hasConstantValue && f.constantValueIndex > 0 &&
          f.constantValueIndex < cls->cp.size()) {
        const CpEntry& ce = cls->cp[f.constantValueIndex];
        if (ce.tag == CP_Integer) v = JVal::MakeInt(ce.iVal);
        else if (ce.tag == CP_Long) v = JVal::MakeLong(ce.lVal);
        else if (ce.tag == CP_Float) v = JVal::MakeFloat(ce.fVal);
        else if (ce.tag == CP_Double) v = JVal::MakeDouble(ce.dVal);
        else if (ce.tag == CP_String) {
          v = JVal::MakeRef(internString(cls->cpUtf8(ce.idx1)));
        }
      }
      cls->staticFields[JObject::makeFieldKey(f.name, f.descriptor)] = v;
    }
  }

  void initInstanceDefaultFields(uint32_t objRef,
                                 const std::string& className) {
    std::string cur = className;
    int depth = 0;
    while (!cur.empty() && cur != "java/lang/Object" && depth++ < 24) {
      JClass* cls = loadClass(cur);
      if (!cls) {
        cur = getSuperClassName(cur);
        continue;
      }
      for (const auto& f : cls->fields) {
        if ((f.accessFlags & 0x0008) != 0) continue;  // skip static
        std::string fkey = JObject::makeFieldKey(f.name, f.descriptor);
        if (heap_[objRef].fields.find(fkey) != heap_[objRef].fields.end()) {
          continue;
        }
        char d = f.descriptor.empty() ? 'I' : f.descriptor[0];
        if (d == 'J') heap_[objRef].fields[fkey] = JVal::MakeLong(0);
        else if (d == 'F') heap_[objRef].fields[fkey] = JVal::MakeFloat(0.0f);
        else if (d == 'D') heap_[objRef].fields[fkey] = JVal::MakeDouble(0.0);
        else if (d == 'L' || d == '[') {
          heap_[objRef].fields[fkey] = JVal::Null();
        } else {
          heap_[objRef].fields[fkey] = JVal::MakeInt(0);
        }
      }
      cur = cls->superName;
    }
  }

  static JVal defaultValueForDesc(char d) {
    if (d == 'J') return JVal::MakeLong(0);
    if (d == 'F') return JVal::MakeFloat(0.0f);
    if (d == 'D') return JVal::MakeDouble(0.0);
    if (d == 'L' || d == '[') return JVal::Null();
    return JVal::MakeInt(0);
  }

  // Find the storage slot of a static field, searching the referenced class,
  // its superclasses and their superinterfaces (JVMS 5.4.3.2). Classes are
  // initialized along the way. If the field is not declared anywhere, a
  // default-valued slot is created on the referenced class. Returns nullptr
  // only for classes that are not present in the JAR (pure native classes).
  JVal* findStaticSlotIn(JClass* cls, const std::string& fkey,
                         const std::string& fieldName, int depth) {
    if (!cls || depth > 24) return nullptr;
    ensureClassInitialized(cls);
    auto it = cls->staticFields.find(fkey);
    if (it != cls->staticFields.end()) return &it->second;
    auto it2 = cls->staticFields.find(fieldName);
    if (it2 != cls->staticFields.end()) return &it2->second;
    for (const std::string& iface : cls->interfaces) {
      JVal* s = findStaticSlotIn(loadClass(iface), fkey, fieldName, depth + 1);
      if (s) return s;
    }
    if (!cls->superName.empty() && cls->superName != "java/lang/Object") {
      return findStaticSlotIn(loadClass(cls->superName), fkey, fieldName,
                              depth + 1);
    }
    return nullptr;
  }

  // Big-endian readers for .class format
  static uint16_t be16(const uint8_t* p) {
    return (static_cast<uint16_t>(p[0]) << 8) | p[1];
  }
  static int16_t beS16(const uint8_t* p) {
    return static_cast<int16_t>(be16(p));
  }
  static uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
  }
  static int32_t beS32(const uint8_t* p) {
    return static_cast<int32_t>(be32(p));
  }
  static int64_t beS64(const uint8_t* p) {
    return (static_cast<int64_t>(be32(p)) << 32) |
           static_cast<int64_t>(be32(p + 4));
  }

  bool parseClassBytes(const std::vector<uint8_t>& b, JClass* out) {
    if (b.size() < 10 || be32(b.data()) != 0xCAFEBABEu) return false;
    size_t pos = 8;
    uint16_t cpCount = be16(b.data() + pos);
    pos += 2;
    out->cp.resize(cpCount);
    for (uint16_t i = 1; i < cpCount; ++i) {
      if (pos >= b.size()) return false;
      uint8_t tag = b[pos++];
      CpEntry& e = out->cp[i];
      e.tag = static_cast<CpTag>(tag);
      switch (tag) {
        case CP_Utf8: {
          if (pos + 2 > b.size()) return false;
          uint16_t len = be16(b.data() + pos);
          pos += 2;
          if (pos + len > b.size()) return false;
          e.str.assign(reinterpret_cast<const char*>(b.data() + pos), len);
          pos += len;
          break;
        }
        case CP_Integer: {
          if (pos + 4 > b.size()) return false;
          e.iVal = beS32(b.data() + pos);
          pos += 4;
          break;
        }
        case CP_Float: {
          if (pos + 4 > b.size()) return false;
          uint32_t bits = be32(b.data() + pos);
          std::memcpy(&e.fVal, &bits, sizeof(float));
          pos += 4;
          break;
        }
        case CP_Long: {
          if (pos + 8 > b.size()) return false;
          e.lVal = beS64(b.data() + pos);
          pos += 8;
          ++i;  // 8-byte constants occupy 2 CP slots
          break;
        }
        case CP_Double: {
          if (pos + 8 > b.size()) return false;
          uint64_t bits = static_cast<uint64_t>(beS64(b.data() + pos));
          std::memcpy(&e.dVal, &bits, sizeof(double));
          pos += 8;
          ++i;  // 8-byte constants occupy 2 CP slots
          break;
        }
        case CP_Class:
        case CP_String: {
          if (pos + 2 > b.size()) return false;
          e.idx1 = be16(b.data() + pos);
          pos += 2;
          break;
        }
        case CP_Fieldref:
        case CP_Methodref:
        case CP_InterfaceMethodref:
        case CP_NameAndType: {
          if (pos + 4 > b.size()) return false;
          e.idx1 = be16(b.data() + pos);
          e.idx2 = be16(b.data() + pos + 2);
          pos += 4;
          break;
        }
        default:
          return false;
      }
    }

    if (pos + 6 > b.size()) return false;
    out->accessFlags = be16(b.data() + pos);
    uint16_t thisClassIdx = be16(b.data() + pos + 2);
    uint16_t superClassIdx = be16(b.data() + pos + 4);
    pos += 6;
    out->name = out->cpClassName(thisClassIdx);
    out->superName = out->cpClassName(superClassIdx);

    if (pos + 2 > b.size()) return false;
    uint16_t ifaceCount = be16(b.data() + pos);
    pos += 2;
    for (uint16_t i = 0; i < ifaceCount; ++i) {
      if (pos + 2 > b.size()) return false;
      out->interfaces.push_back(out->cpClassName(be16(b.data() + pos)));
      pos += 2;
    }

    // Fields
    if (pos + 2 > b.size()) return false;
    uint16_t fieldCount = be16(b.data() + pos);
    pos += 2;
    for (uint16_t i = 0; i < fieldCount; ++i) {
      if (pos + 8 > b.size()) return false;
      JFieldInfo fi;
      fi.accessFlags = be16(b.data() + pos);
      fi.name = out->cpUtf8(be16(b.data() + pos + 2));
      fi.descriptor = out->cpUtf8(be16(b.data() + pos + 4));
      uint16_t attrCount = be16(b.data() + pos + 6);
      pos += 8;
      for (uint16_t a = 0; a < attrCount; ++a) {
        if (pos + 6 > b.size()) return false;
        std::string aname = out->cpUtf8(be16(b.data() + pos));
        uint32_t alen = be32(b.data() + pos + 2);
        pos += 6;
        if (pos + alen > b.size()) return false;
        if (aname == "ConstantValue" && alen == 2) {
          fi.hasConstantValue = true;
          fi.constantValueIndex = be16(b.data() + pos);
        }
        pos += alen;
      }
      out->fields.push_back(std::move(fi));
    }

    // Methods
    if (pos + 2 > b.size()) return false;
    uint16_t methodCount = be16(b.data() + pos);
    pos += 2;
    for (uint16_t i = 0; i < methodCount; ++i) {
      if (pos + 8 > b.size()) return false;
      JMethodInfo mi;
      mi.accessFlags = be16(b.data() + pos);
      mi.name = out->cpUtf8(be16(b.data() + pos + 2));
      mi.descriptor = out->cpUtf8(be16(b.data() + pos + 4));
      uint16_t attrCount = be16(b.data() + pos + 6);
      pos += 8;
      for (uint16_t a = 0; a < attrCount; ++a) {
        if (pos + 6 > b.size()) return false;
        std::string aname = out->cpUtf8(be16(b.data() + pos));
        uint32_t alen = be32(b.data() + pos + 2);
        pos += 6;
        if (pos + alen > b.size()) return false;
        if (aname == "Code" && alen >= 12) {
          size_t cpos = pos;
          mi.hasCode = true;
          mi.maxStack = be16(b.data() + cpos);
          mi.maxLocals = be16(b.data() + cpos + 2);
          uint32_t codeLen = be32(b.data() + cpos + 4);
          cpos += 8;
          if (cpos + codeLen + 2 <= pos + alen) {
            mi.code.assign(b.data() + cpos, b.data() + cpos + codeLen);
            cpos += codeLen;
            uint16_t excLen = be16(b.data() + cpos);
            cpos += 2;
            for (uint16_t e = 0; e < excLen && cpos + 8 <= pos + alen; ++e) {
              JExceptionEntry ex;
              ex.startPc = be16(b.data() + cpos);
              ex.endPc = be16(b.data() + cpos + 2);
              ex.handlerPc = be16(b.data() + cpos + 4);
              ex.catchTypeIndex = be16(b.data() + cpos + 6);
              if (ex.catchTypeIndex != 0) {
                ex.catchClassName = out->cpClassName(ex.catchTypeIndex);
              }
              mi.exceptionTable.push_back(std::move(ex));
              cpos += 8;
            }
          }
        }
        pos += alen;
      }
      out->methods.push_back(std::move(mi));
    }
    return true;
  }

  bool dispatchAbnormalException(JThread& th) {
    uint32_t excRef = th.pendingExceptionRef;
    if (excRef == 0) return true;
    const JObject* excObj = getObj(excRef);
    std::string excClass = excObj ? excObj->className : "java/lang/Exception";

    while (!th.frames.empty()) {
      JFrame& f = th.frames.back();
      uint32_t faultPc = (f.pc > 0) ? (f.pc - 1) : 0;
      for (const auto& eh : f.method->exceptionTable) {
        if (faultPc >= eh.startPc && faultPc < eh.endPc) {
          if (eh.catchTypeIndex == 0 ||
              isSubclassOf(excClass, eh.catchClassName)) {
            f.stack.clear();
            f.push(JVal::MakeRef(excRef));
            f.pc = eh.handlerPc;
            th.pendingExceptionRef = 0;
            return true;
          }
        }
      }
      th.frames.pop_back();
    }
    return false;
  }

  bool invokeMethodFromFrame(JThread& th, const std::string& ownerClass,
                             const std::string& methodName,
                             const std::string& descriptor,
                             bool isStatic, bool isSpecial) {
    MethodSigInfo sig = parseMethodDescriptor(descriptor);
    size_t numArgs = sig.paramTypes.size() + (isStatic ? 0 : 1);
    std::vector<JVal> args(numArgs);
    JFrame& caller = th.frames.back();
    for (size_t i = 0; i < numArgs; ++i) {
      args[numArgs - 1 - i] = caller.pop();
    }

    std::string lookupClass = ownerClass;
    if (!isStatic) {
      uint32_t selfRef = args[0].ref;
      if (selfRef == 0) {
        throwException(th, "java/lang/NullPointerException", methodName);
        return dispatchAbnormalException(th);
      }
      if (!isSpecial) {
        const JObject* selfObj = getObj(selfRef);
        if (selfObj) lookupClass = selfObj->className;
      }
    }

    // 1. Check bytecode methods first
    JClass* targetCls = nullptr;
    const JMethodInfo* targetMethod = nullptr;
    if (isStatic || isSpecial) {
      std::string cur = lookupClass;
      while (!cur.empty()) {
        JClass* c = loadClass(cur);
        if (!c) break;
        for (const auto& m : c->methods) {
          if (m.name == methodName && m.descriptor == descriptor && m.hasCode) {
            targetCls = c;
            targetMethod = &m;
            break;
          }
        }
        if (targetMethod) break;
        cur = c->superName;
      }
    } else {
      resolveBytecodeMethod(lookupClass, methodName, descriptor, &targetCls,
                            &targetMethod);
    }

    if (targetCls && targetMethod) {
      pushBytecodeFrame(th, targetCls, targetMethod, args);
      return true;
    }

    // 2. Check registered native handlers
    NativeMethodFn nat = findNative(lookupClass, methodName, descriptor);
    if (!nat && lookupClass != ownerClass) {
      nat = findNative(ownerClass, methodName, descriptor);
    }
    if (nat) {
      JVal retVal;
      if (!nat(*this, th, args, &retVal)) {
        return dispatchAbnormalException(th);
      }
      if (sig.returnType != JType::Void && !th.frames.empty()) {
        th.frames.back().push(retVal);
      }
      return true;
    }

    // 3. Fallback default no-op for unimplemented constructors or void methods
    if (sig.returnType == JType::Void) {
      return true;
    }
    if (!th.frames.empty()) {
      switch (sig.returnType) {
        case JType::Long:
          th.frames.back().push(JVal::MakeLong(0));
          break;
        case JType::Float:
          th.frames.back().push(JVal::MakeFloat(0.0f));
          break;
        case JType::Double:
          th.frames.back().push(JVal::MakeDouble(0.0));
          break;
        case JType::Ref:
          th.frames.back().push(JVal::Null());
          break;
        default:
          th.frames.back().push(JVal::MakeInt(0));
          break;
      }
    }
    return true;
  }

  // Cached variant of invokeMethodFromFrame used by the bytecode interpreter.
  // Static and special call sites resolve once; virtual and interface call
  // sites keep a monomorphic inline cache keyed on the receiver class.
  bool invokeMethodCached(JThread& th, CpRefCache& rc, bool isStatic,
                          bool isSpecial) {
    if (!rc.sigReady) {
      MethodSigInfo sig = parseMethodDescriptor(rc.desc);
      rc.numParams = static_cast<uint16_t>(sig.paramTypes.size());
      rc.returnType = sig.returnType;
      rc.sigReady = true;
    }
    size_t numArgs = rc.numParams + (isStatic ? 0 : 1);
    std::vector<JVal> args(numArgs);
    {
      JFrame& caller = th.frames.back();
      for (size_t i = 0; i < numArgs; ++i) {
        args[numArgs - 1 - i] = caller.pop();
      }
    }

    const std::string* lookupClass = &rc.cls;
    if (!isStatic) {
      uint32_t selfRef = args[0].ref;
      if (selfRef == 0) {
        throwException(th, "java/lang/NullPointerException", rc.name);
        return dispatchAbnormalException(th);
      }
      if (!isSpecial) {
        const JObject* selfObj = getObj(selfRef);
        if (selfObj) lookupClass = &selfObj->className;
      }
    }

    bool monomorphic = isStatic || isSpecial;
    if (!rc.icValid || (!monomorphic && rc.icClass != *lookupClass)) {
      JClass* targetCls = nullptr;
      const JMethodInfo* targetMethod = nullptr;
      resolveBytecodeMethod(*lookupClass, rc.name, rc.desc, &targetCls,
                            &targetMethod);
      const NativeMethodFn* nat = nullptr;
      if (!targetMethod) {
        nat = findNativePtr(*lookupClass, rc.name, rc.desc);
        if (!nat && *lookupClass != rc.cls) {
          nat = findNativePtr(rc.cls, rc.name, rc.desc);
        }
      }
      rc.icClass = *lookupClass;
      rc.icTargetCls = targetMethod ? targetCls : nullptr;
      rc.icTargetMethod = targetMethod;
      rc.icNative = nat;
      rc.icValid = true;
    }

    if (rc.icTargetCls && rc.icTargetMethod) {
      pushBytecodeFrame(th, rc.icTargetCls, rc.icTargetMethod, args);
      return true;
    }

    if (rc.icNative && *rc.icNative) {
      JVal retVal;
      if (!(*rc.icNative)(*this, th, args, &retVal)) {
        return dispatchAbnormalException(th);
      }
      if (rc.returnType != JType::Void && !th.frames.empty()) {
        th.frames.back().push(retVal);
      }
      return true;
    }

    // Fallback default no-op for unimplemented constructors or void methods
    if (rc.returnType != JType::Void && !th.frames.empty()) {
      switch (rc.returnType) {
        case JType::Long:
          th.frames.back().push(JVal::MakeLong(0));
          break;
        case JType::Float:
          th.frames.back().push(JVal::MakeFloat(0.0f));
          break;
        case JType::Double:
          th.frames.back().push(JVal::MakeDouble(0.0));
          break;
        case JType::Ref:
          th.frames.back().push(JVal::Null());
          break;
        default:
          th.frames.back().push(JVal::MakeInt(0));
          break;
      }
    }
    return true;
  }

  void pushCpConstant(JFrame& f, JClass* cls, uint16_t idx) {
    if (!cls || idx == 0 || idx >= cls->cp.size()) {
      f.push(JVal::MakeInt(0));
      return;
    }
    CpEntry& ce = cls->cp[idx];
    switch (ce.tag) {
      case CP_Integer:
        f.push(JVal::MakeInt(ce.iVal));
        break;
      case CP_Float:
        f.push(JVal::MakeFloat(ce.fVal));
        break;
      case CP_Long:
        f.push(JVal::MakeLong(ce.lVal));
        break;
      case CP_Double:
        f.push(JVal::MakeDouble(ce.dVal));
        break;
      case CP_String: {
        if (ce.cachedStringRef == 0) {
          ce.cachedStringRef = internString(cls->cpUtf8(ce.idx1));
        }
        f.push(JVal::MakeRef(ce.cachedStringRef));
        break;
      }
      case CP_Class: {
        std::string cname = cls->cpClassName(idx);
        uint32_t cref = allocObject("java/lang/Class");
        heap_[cref].strUtf8 = cname;
        f.push(JVal::MakeRef(cref));
        break;
      }
      default:
        f.push(JVal::MakeInt(0));
        break;
    }
  }

  bool stepOneInstruction(JThread& th, JVal* outTopReturn,
                          size_t targetDepth) {
    if (th.pendingExceptionRef != 0) {
      return dispatchAbnormalException(th);
    }
    if (th.frames.empty()) return false;

    JFrame& f = th.frames.back();
    const auto& code = f.method->code;
    if (f.pc >= code.size()) {
      th.frames.pop_back();
      return true;
    }

    uint32_t opPc = f.pc;
    uint8_t op = code[f.pc++];

    auto ensureLocal = [&](size_t idx) {
      if (idx >= f.locals.size()) f.locals.resize(idx + 4);
    };

    switch (op) {
      case 0x00:  // nop
        break;
      case 0x01:  // aconst_null
        f.push(JVal::Null());
        break;
      case 0x02:  // iconst_m1
      case 0x03:  // iconst_0
      case 0x04:  // iconst_1
      case 0x05:  // iconst_2
      case 0x06:  // iconst_3
      case 0x07:  // iconst_4
      case 0x08:  // iconst_5
        f.push(JVal::MakeInt(static_cast<int32_t>(op) - 3));
        break;
      case 0x09:  // lconst_0
      case 0x0a:  // lconst_1
        f.push(JVal::MakeLong(static_cast<int64_t>(op - 0x09)));
        break;
      case 0x0b:  // fconst_0
      case 0x0c:  // fconst_1
      case 0x0d:  // fconst_2
        f.push(JVal::MakeFloat(static_cast<float>(op - 0x0b)));
        break;
      case 0x0e:  // dconst_0
      case 0x0f:  // dconst_1
        f.push(JVal::MakeDouble(static_cast<double>(op - 0x0e)));
        break;
      case 0x10: {  // bipush
        int8_t v = static_cast<int8_t>(code[f.pc++]);
        f.push(JVal::MakeInt(v));
        break;
      }
      case 0x11: {  // sipush
        int16_t v = beS16(code.data() + f.pc);
        f.pc += 2;
        f.push(JVal::MakeInt(v));
        break;
      }
      case 0x12: {  // ldc
        uint8_t idx = code[f.pc++];
        pushCpConstant(f, f.cls, idx);
        break;
      }
      case 0x13:    // ldc_w
      case 0x14: {  // ldc2_w
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        pushCpConstant(f, f.cls, idx);
        break;
      }
      case 0x15:  // iload
      case 0x16:  // lload
      case 0x17:  // fload
      case 0x18:  // dload
      case 0x19: {  // aload
        uint8_t idx = code[f.pc++];
        ensureLocal(idx);
        f.push(f.locals[idx]);
        break;
      }
      case 0x1a: case 0x1b: case 0x1c: case 0x1d:  // iload_0..3
        ensureLocal(op - 0x1a);
        f.push(f.locals[op - 0x1a]);
        break;
      case 0x1e: case 0x1f: case 0x20: case 0x21:  // lload_0..3
        ensureLocal(op - 0x1e);
        f.push(f.locals[op - 0x1e]);
        break;
      case 0x22: case 0x23: case 0x24: case 0x25:  // fload_0..3
        ensureLocal(op - 0x22);
        f.push(f.locals[op - 0x22]);
        break;
      case 0x26: case 0x27: case 0x28: case 0x29:  // dload_0..3
        ensureLocal(op - 0x26);
        f.push(f.locals[op - 0x26]);
        break;
      case 0x2a: case 0x2b: case 0x2c: case 0x2d:  // aload_0..3
        ensureLocal(op - 0x2a);
        f.push(f.locals[op - 0x2a]);
        break;

      // Array loads: iaload..saload
      case 0x2e: case 0x2f: case 0x30: case 0x31:
      case 0x32: case 0x33: case 0x34: case 0x35: {
        int32_t idx = f.popInt();
        uint32_t arrRef = f.popRef();
        JObject* arr = getObj(arrRef);
        if (!arr) {
          throwException(th, "java/lang/NullPointerException");
          return dispatchAbnormalException(th);
        }
        int32_t len = arr->arrayLength();
        if (idx < 0 || idx >= len) {
          throwException(th, "java/lang/ArrayIndexOutOfBoundsException");
          return dispatchAbnormalException(th);
        }
        switch (op) {
          case 0x2e: f.push(JVal::MakeInt(arr->intArr[idx])); break;
          case 0x2f: f.push(JVal::MakeLong(arr->longArr[idx])); break;
          case 0x30: f.push(JVal::MakeFloat(arr->floatArr[idx])); break;
          case 0x31: f.push(JVal::MakeDouble(arr->doubleArr[idx])); break;
          case 0x32: f.push(JVal::MakeRef(arr->refArr[idx])); break;
          case 0x33: f.push(JVal::MakeInt(arr->byteArr[idx])); break;
          case 0x34: f.push(JVal::MakeInt(arr->charArr[idx])); break;
          case 0x35: f.push(JVal::MakeInt(arr->shortArr[idx])); break;
        }
        break;
      }

      // Stores: istore..astore
      case 0x36: case 0x37: case 0x38: case 0x39: case 0x3a: {
        uint8_t idx = code[f.pc++];
        ensureLocal(idx);
        f.locals[idx] = f.pop();
        break;
      }
      case 0x3b: case 0x3c: case 0x3d: case 0x3e:
        ensureLocal(op - 0x3b);
        f.locals[op - 0x3b] = f.pop();
        break;
      case 0x3f: case 0x40: case 0x41: case 0x42:
        ensureLocal(op - 0x3f);
        f.locals[op - 0x3f] = f.pop();
        break;
      case 0x43: case 0x44: case 0x45: case 0x46:
        ensureLocal(op - 0x43);
        f.locals[op - 0x43] = f.pop();
        break;
      case 0x47: case 0x48: case 0x49: case 0x4a:
        ensureLocal(op - 0x47);
        f.locals[op - 0x47] = f.pop();
        break;
      case 0x4b: case 0x4c: case 0x4d: case 0x4e:
        ensureLocal(op - 0x4b);
        f.locals[op - 0x4b] = f.pop();
        break;

      // Array stores: iastore..sastore
      case 0x4f: case 0x50: case 0x51: case 0x52:
      case 0x53: case 0x54: case 0x55: case 0x56: {
        JVal val = f.pop();
        int32_t idx = f.popInt();
        uint32_t arrRef = f.popRef();
        JObject* arr = getObj(arrRef);
        if (!arr) {
          throwException(th, "java/lang/NullPointerException");
          return dispatchAbnormalException(th);
        }
        int32_t len = arr->arrayLength();
        if (idx < 0 || idx >= len) {
          throwException(th, "java/lang/ArrayIndexOutOfBoundsException");
          return dispatchAbnormalException(th);
        }
        switch (op) {
          case 0x4f: arr->intArr[idx] = val.i; break;
          case 0x50: arr->longArr[idx] = val.l; break;
          case 0x51: arr->floatArr[idx] = val.f; break;
          case 0x52: arr->doubleArr[idx] = val.d; break;
          case 0x53: arr->refArr[idx] = val.ref; break;
          case 0x54: arr->byteArr[idx] = static_cast<int8_t>(val.i); break;
          case 0x55: arr->charArr[idx] = static_cast<uint16_t>(val.i); break;
          case 0x56: arr->shortArr[idx] = static_cast<int16_t>(val.i); break;
        }
        break;
      }

      // Stack ops
      case 0x57:  // pop
        (void)f.pop();
        break;
      case 0x58: {  // pop2
        JVal v1 = f.pop();
        if (!v1.isCat2()) (void)f.pop();
        break;
      }
      case 0x59: {  // dup
        JVal v = f.pop();
        f.push(v);
        f.push(v);
        break;
      }
      case 0x5a: {  // dup_x1
        JVal v1 = f.pop();
        JVal v2 = f.pop();
        f.push(v1);
        f.push(v2);
        f.push(v1);
        break;
      }
      case 0x5b: {  // dup_x2
        JVal v1 = f.pop();
        JVal v2 = f.pop();
        if (v2.isCat2()) {
          f.push(v1);
          f.push(v2);
          f.push(v1);
        } else {
          JVal v3 = f.pop();
          f.push(v1);
          f.push(v3);
          f.push(v2);
          f.push(v1);
        }
        break;
      }
      case 0x5c: {  // dup2
        JVal v1 = f.pop();
        if (v1.isCat2()) {
          f.push(v1);
          f.push(v1);
        } else {
          JVal v2 = f.pop();
          f.push(v2);
          f.push(v1);
          f.push(v2);
          f.push(v1);
        }
        break;
      }
      case 0x5d: {  // dup2_x1
        JVal v1 = f.pop();
        if (v1.isCat2()) {
          JVal v2 = f.pop();
          f.push(v1);
          f.push(v2);
          f.push(v1);
        } else {
          JVal v2 = f.pop();
          JVal v3 = f.pop();
          f.push(v2);
          f.push(v1);
          f.push(v3);
          f.push(v2);
          f.push(v1);
        }
        break;
      }
      case 0x5e: {  // dup2_x2
        JVal v1 = f.pop();
        if (v1.isCat2()) {
          JVal v2 = f.pop();
          if (v2.isCat2()) {
            f.push(v1);
            f.push(v2);
            f.push(v1);
          } else {
            JVal v3 = f.pop();
            f.push(v1);
            f.push(v3);
            f.push(v2);
            f.push(v1);
          }
        } else {
          JVal v2 = f.pop();
          JVal v3 = f.pop();
          if (v3.isCat2()) {
            f.push(v2);
            f.push(v1);
            f.push(v3);
            f.push(v2);
            f.push(v1);
          } else {
            JVal v4 = f.pop();
            f.push(v2);
            f.push(v1);
            f.push(v4);
            f.push(v3);
            f.push(v2);
            f.push(v1);
          }
        }
        break;
      }
      case 0x5f: {  // swap
        JVal v1 = f.pop();
        JVal v2 = f.pop();
        f.push(v1);
        f.push(v2);
        break;
      }

      // Arithmetic & Bitwise
      case 0x60: { int32_t b = f.popInt(), a = f.popInt(); f.push(JVal::MakeInt(static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)))); break; }
      case 0x61: { int64_t b = f.popLong(), a = f.popLong(); f.push(JVal::MakeLong(static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b)))); break; }
      case 0x62: { float b = f.popFloat(), a = f.popFloat(); f.push(JVal::MakeFloat(a + b)); break; }
      case 0x63: { double b = f.popDouble(), a = f.popDouble(); f.push(JVal::MakeDouble(a + b)); break; }
      case 0x64: { int32_t b = f.popInt(), a = f.popInt(); f.push(JVal::MakeInt(static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)))); break; }
      case 0x65: { int64_t b = f.popLong(), a = f.popLong(); f.push(JVal::MakeLong(static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b)))); break; }
      case 0x66: { float b = f.popFloat(), a = f.popFloat(); f.push(JVal::MakeFloat(a - b)); break; }
      case 0x67: { double b = f.popDouble(), a = f.popDouble(); f.push(JVal::MakeDouble(a - b)); break; }
      case 0x68: { int32_t b = f.popInt(), a = f.popInt(); f.push(JVal::MakeInt(static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b)))); break; }
      case 0x69: { int64_t b = f.popLong(), a = f.popLong(); f.push(JVal::MakeLong(static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b)))); break; }
      case 0x6a: { float b = f.popFloat(), a = f.popFloat(); f.push(JVal::MakeFloat(a * b)); break; }
      case 0x6b: { double b = f.popDouble(), a = f.popDouble(); f.push(JVal::MakeDouble(a * b)); break; }
      case 0x6c: {
        int32_t b = f.popInt(), a = f.popInt();
        if (b == 0) {
          throwException(th, "java/lang/ArithmeticException", "/ by zero");
          return dispatchAbnormalException(th);
        }
        int32_t res = (a == INT32_MIN && b == -1) ? INT32_MIN : (a / b);
        f.push(JVal::MakeInt(res));
        break;
      }
      case 0x6d: {
        int64_t b = f.popLong(), a = f.popLong();
        if (b == 0) {
          throwException(th, "java/lang/ArithmeticException", "/ by zero");
          return dispatchAbnormalException(th);
        }
        int64_t res = (a == INT64_MIN && b == -1) ? INT64_MIN : (a / b);
        f.push(JVal::MakeLong(res));
        break;
      }
      case 0x6e: { float b = f.popFloat(), a = f.popFloat(); f.push(JVal::MakeFloat(a / b)); break; }
      case 0x6f: { double b = f.popDouble(), a = f.popDouble(); f.push(JVal::MakeDouble(a / b)); break; }
      case 0x70: {
        int32_t b = f.popInt(), a = f.popInt();
        if (b == 0) {
          throwException(th, "java/lang/ArithmeticException", "/ by zero");
          return dispatchAbnormalException(th);
        }
        int32_t res = (a == INT32_MIN && b == -1) ? 0 : (a % b);
        f.push(JVal::MakeInt(res));
        break;
      }
      case 0x71: {
        int64_t b = f.popLong(), a = f.popLong();
        if (b == 0) {
          throwException(th, "java/lang/ArithmeticException", "/ by zero");
          return dispatchAbnormalException(th);
        }
        int64_t res = (a == INT64_MIN && b == -1) ? 0 : (a % b);
        f.push(JVal::MakeLong(res));
        break;
      }
      case 0x72: { float b = f.popFloat(), a = f.popFloat(); f.push(JVal::MakeFloat(std::fmod(a, b))); break; }
      case 0x73: { double b = f.popDouble(), a = f.popDouble(); f.push(JVal::MakeDouble(std::fmod(a, b))); break; }
      case 0x74: f.push(JVal::MakeInt(-static_cast<uint32_t>(f.popInt()))); break;
      case 0x75: f.push(JVal::MakeLong(-static_cast<uint64_t>(f.popLong()))); break;
      case 0x76: f.push(JVal::MakeFloat(-f.popFloat())); break;
      case 0x77: f.push(JVal::MakeDouble(-f.popDouble())); break;
      case 0x78: { int32_t s = f.popInt() & 0x1F, a = f.popInt(); f.push(JVal::MakeInt(static_cast<int32_t>(static_cast<uint32_t>(a) << s))); break; }
      case 0x79: { int32_t s = f.popInt() & 0x3F; int64_t a = f.popLong(); f.push(JVal::MakeLong(static_cast<int64_t>(static_cast<uint64_t>(a) << s))); break; }
      case 0x7a: { int32_t s = f.popInt() & 0x1F, a = f.popInt(); f.push(JVal::MakeInt(a >> s)); break; }
      case 0x7b: { int32_t s = f.popInt() & 0x3F; int64_t a = f.popLong(); f.push(JVal::MakeLong(a >> s)); break; }
      case 0x7c: { int32_t s = f.popInt() & 0x1F; uint32_t a = static_cast<uint32_t>(f.popInt()); f.push(JVal::MakeInt(static_cast<int32_t>(a >> s))); break; }
      case 0x7d: { int32_t s = f.popInt() & 0x3F; uint64_t a = static_cast<uint64_t>(f.popLong()); f.push(JVal::MakeLong(static_cast<int64_t>(a >> s))); break; }
      case 0x7e: { int32_t b = f.popInt(), a = f.popInt(); f.push(JVal::MakeInt(a & b)); break; }
      case 0x7f: { int64_t b = f.popLong(), a = f.popLong(); f.push(JVal::MakeLong(a & b)); break; }
      case 0x80: { int32_t b = f.popInt(), a = f.popInt(); f.push(JVal::MakeInt(a | b)); break; }
      case 0x81: { int64_t b = f.popLong(), a = f.popLong(); f.push(JVal::MakeLong(a | b)); break; }
      case 0x82: { int32_t b = f.popInt(), a = f.popInt(); f.push(JVal::MakeInt(a ^ b)); break; }
      case 0x83: { int64_t b = f.popLong(), a = f.popLong(); f.push(JVal::MakeLong(a ^ b)); break; }
      case 0x84: {  // iinc
        uint8_t idx = code[f.pc++];
        int8_t delta = static_cast<int8_t>(code[f.pc++]);
        ensureLocal(idx);
        f.locals[idx].i += delta;
        break;
      }

      // Type conversions
      case 0x85: f.push(JVal::MakeLong(static_cast<int64_t>(f.popInt()))); break;
      case 0x86: f.push(JVal::MakeFloat(static_cast<float>(f.popInt()))); break;
      case 0x87: f.push(JVal::MakeDouble(static_cast<double>(f.popInt()))); break;
      case 0x88: f.push(JVal::MakeInt(static_cast<int32_t>(f.popLong()))); break;
      case 0x89: f.push(JVal::MakeFloat(static_cast<float>(f.popLong()))); break;
      case 0x8a: f.push(JVal::MakeDouble(static_cast<double>(f.popLong()))); break;
      case 0x8b: f.push(JVal::MakeInt(static_cast<int32_t>(f.popFloat()))); break;
      case 0x8c: f.push(JVal::MakeLong(static_cast<int64_t>(f.popFloat()))); break;
      case 0x8d: f.push(JVal::MakeDouble(static_cast<double>(f.popFloat()))); break;
      case 0x8e: f.push(JVal::MakeInt(static_cast<int32_t>(f.popDouble()))); break;
      case 0x8f: f.push(JVal::MakeLong(static_cast<int64_t>(f.popDouble()))); break;
      case 0x90: f.push(JVal::MakeFloat(static_cast<float>(f.popDouble()))); break;
      case 0x91: f.push(JVal::MakeInt(static_cast<int8_t>(f.popInt()))); break;
      case 0x92: f.push(JVal::MakeInt(static_cast<uint16_t>(f.popInt()))); break;
      case 0x93: f.push(JVal::MakeInt(static_cast<int16_t>(f.popInt()))); break;

      // Comparisons
      case 0x94: {  // lcmp
        int64_t b = f.popLong(), a = f.popLong();
        f.push(JVal::MakeInt(a > b ? 1 : (a < b ? -1 : 0)));
        break;
      }
      case 0x95:    // fcmpl
      case 0x96: {  // fcmpg
        float b = f.popFloat(), a = f.popFloat();
        if (std::isnan(a) || std::isnan(b)) {
          f.push(JVal::MakeInt(op == 0x95 ? -1 : 1));
        } else {
          f.push(JVal::MakeInt(a > b ? 1 : (a < b ? -1 : 0)));
        }
        break;
      }
      case 0x97:    // dcmpl
      case 0x98: {  // dcmpg
        double b = f.popDouble(), a = f.popDouble();
        if (std::isnan(a) || std::isnan(b)) {
          f.push(JVal::MakeInt(op == 0x97 ? -1 : 1));
        } else {
          f.push(JVal::MakeInt(a > b ? 1 : (a < b ? -1 : 0)));
        }
        break;
      }

      // Branches
      case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: {
        int16_t off = beS16(code.data() + f.pc);
        f.pc += 2;
        int32_t v = f.popInt();
        bool take = false;
        switch (op) {
          case 0x99: take = (v == 0); break;
          case 0x9a: take = (v != 0); break;
          case 0x9b: take = (v < 0); break;
          case 0x9c: take = (v >= 0); break;
          case 0x9d: take = (v > 0); break;
          case 0x9e: take = (v <= 0); break;
        }
        if (take) f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        break;
      }
      case 0x9f: case 0xa0: case 0xa1: case 0xa2: case 0xa3: case 0xa4: {
        int16_t off = beS16(code.data() + f.pc);
        f.pc += 2;
        int32_t b = f.popInt(), a = f.popInt();
        bool take = false;
        switch (op) {
          case 0x9f: take = (a == b); break;
          case 0xa0: take = (a != b); break;
          case 0xa1: take = (a < b); break;
          case 0xa2: take = (a >= b); break;
          case 0xa3: take = (a > b); break;
          case 0xa4: take = (a <= b); break;
        }
        if (take) f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        break;
      }
      case 0xa5:    // if_acmpeq
      case 0xa6: {  // if_acmpne
        int16_t off = beS16(code.data() + f.pc);
        f.pc += 2;
        uint32_t b = f.popRef(), a = f.popRef();
        if ((op == 0xa5 && a == b) || (op == 0xa6 && a != b)) {
          f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        }
        break;
      }
      case 0xa7: {  // goto
        int16_t off = beS16(code.data() + f.pc);
        f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        break;
      }
      case 0xa8: {  // jsr
        int16_t off = beS16(code.data() + f.pc);
        f.push(JVal::MakeInt(static_cast<int32_t>(f.pc + 2)));
        f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        break;
      }
      case 0xa9: {  // ret
        uint8_t idx = code[f.pc++];
        ensureLocal(idx);
        f.pc = static_cast<uint32_t>(f.locals[idx].i);
        break;
      }
      case 0xaa: {  // tableswitch
        while ((f.pc & 3u) != 0) ++f.pc;
        int32_t defOff = beS32(code.data() + f.pc);
        int32_t low = beS32(code.data() + f.pc + 4);
        int32_t high = beS32(code.data() + f.pc + 8);
        f.pc += 12;
        int32_t idx = f.popInt();
        int32_t jumpOff = defOff;
        if (idx >= low && idx <= high) {
          jumpOff = beS32(code.data() + f.pc + (idx - low) * 4);
        }
        f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + jumpOff);
        break;
      }
      case 0xab: {  // lookupswitch
        while ((f.pc & 3u) != 0) ++f.pc;
        int32_t defOff = beS32(code.data() + f.pc);
        int32_t npairs = beS32(code.data() + f.pc + 4);
        f.pc += 8;
        int32_t key = f.popInt();
        int32_t jumpOff = defOff;
        for (int32_t i = 0; i < npairs; ++i) {
          int32_t k = beS32(code.data() + f.pc + i * 8);
          if (k == key) {
            jumpOff = beS32(code.data() + f.pc + i * 8 + 4);
            break;
          }
        }
        f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + jumpOff);
        break;
      }

      // Returns
      case 0xac:  // ireturn
      case 0xad:  // lreturn
      case 0xae:  // freturn
      case 0xaf:  // dreturn
      case 0xb0: {  // areturn
        JVal ret = f.pop();
        th.frames.pop_back();
        if (th.frames.size() > targetDepth && !th.frames.empty()) {
          th.frames.back().push(ret);
        } else if (outTopReturn) {
          *outTopReturn = ret;
        }
        break;
      }
      case 0xb1:  // return
        th.frames.pop_back();
        break;

      // Fields
      case 0xb2: {  // getstatic
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        CpRefCache& rc = f.cls->refAt(idx);
        if (!rc.staticSlot) {
          rc.staticSlot = resolveStaticSlot(rc.cls, rc.name, rc.desc);
        }
        JVal v = rc.staticSlot ? *rc.staticSlot
                               : defaultValueForDesc(rc.descFirst);
        th.frames.back().push(v);
        break;
      }
      case 0xb3: {  // putstatic
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        CpRefCache& rc = f.cls->refAt(idx);
        JVal v = f.pop();
        if (!rc.staticSlot) {
          rc.staticSlot = resolveStaticSlot(rc.cls, rc.name, rc.desc);
        }
        if (rc.staticSlot) *rc.staticSlot = v;
        break;
      }
      case 0xb4: {  // getfield
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        CpRefCache& rc = f.cls->refAt(idx);
        uint32_t objRef = f.popRef();
        JObject* obj = getObj(objRef);
        if (!obj) {
          throwException(th, "java/lang/NullPointerException", rc.name);
          return dispatchAbnormalException(th);
        }
        auto it = obj->fields.find(rc.fieldKey);
        if (it != obj->fields.end()) {
          f.push(it->second);
        } else {
          f.push(obj->getField(rc.name, rc.descFirst));
        }
        break;
      }
      case 0xb5: {  // putfield
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        CpRefCache& rc = f.cls->refAt(idx);
        JVal v = f.pop();
        uint32_t objRef = f.popRef();
        JObject* obj = getObj(objRef);
        if (!obj) {
          throwException(th, "java/lang/NullPointerException", rc.name);
          return dispatchAbnormalException(th);
        }
        obj->fields[rc.fieldKey] = v;
        break;
      }

      // Method invocations
      case 0xb6:    // invokevirtual
      case 0xb7:    // invokespecial
      case 0xb8:    // invokestatic
      case 0xb9: {  // invokeinterface
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += (op == 0xb9) ? 4 : 2;
        CpRefCache& rc = f.cls->refAt(idx);
        return invokeMethodCached(th, rc, op == 0xb8, op == 0xb7);
      }

      // Object & Array creation
      case 0xbb: {  // new
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        std::string cname = f.cls->cpClassName(idx);
        JClass* targetCls = loadClass(cname);
        if (targetCls) ensureClassInitialized(targetCls);
        uint32_t ref = allocObject(cname);
        th.frames.back().push(JVal::MakeRef(ref));
        break;
      }
      case 0xbc: {  // newarray
        uint8_t atype = code[f.pc++];
        int32_t count = f.popInt();
        f.push(JVal::MakeRef(allocPrimitiveArray(atype, count)));
        break;
      }
      case 0xbd: {  // anewarray
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        std::string cname = f.cls->cpClassName(idx);
        int32_t count = f.popInt();
        f.push(JVal::MakeRef(allocRefArray(cname, count)));
        break;
      }
      case 0xbe: {  // arraylength
        uint32_t arrRef = f.popRef();
        JObject* arr = getObj(arrRef);
        if (!arr) {
          throwException(th, "java/lang/NullPointerException");
          return dispatchAbnormalException(th);
        }
        f.push(JVal::MakeInt(arr->arrayLength()));
        break;
      }
      case 0xbf: {  // athrow
        uint32_t excRef = f.popRef();
        if (excRef == 0) {
          throwException(th, "java/lang/NullPointerException");
        } else {
          th.pendingExceptionRef = excRef;
        }
        return dispatchAbnormalException(th);
      }
      case 0xc0: {  // checkcast
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        JVal top = f.pop();
        if (top.ref != 0) {
          std::string target = f.cls->cpClassName(idx);
          const JObject* o = getObj(top.ref);
          if (o && !isSubclassOf(o->className, target)) {
            throwException(th, "java/lang/ClassCastException", target);
            return dispatchAbnormalException(th);
          }
        }
        f.push(top);
        break;
      }
      case 0xc1: {  // instanceof
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        uint32_t ref = f.popRef();
        if (ref == 0) {
          f.push(JVal::MakeInt(0));
        } else {
          std::string target = f.cls->cpClassName(idx);
          const JObject* o = getObj(ref);
          f.push(JVal::MakeInt(
              (o && isSubclassOf(o->className, target)) ? 1 : 0));
        }
        break;
      }
      case 0xc2:  // monitorenter
      case 0xc3:  // monitorexit
        (void)f.popRef();
        break;
      case 0xc4: {  // wide
        uint8_t subOp = code[f.pc++];
        uint16_t idx = be16(code.data() + f.pc);
        f.pc += 2;
        ensureLocal(idx);
        if (subOp >= 0x15 && subOp <= 0x19) {
          f.push(f.locals[idx]);
        } else if (subOp >= 0x36 && subOp <= 0x3a) {
          f.locals[idx] = f.pop();
        } else if (subOp == 0x84) {
          int16_t delta = beS16(code.data() + f.pc);
          f.pc += 2;
          f.locals[idx].i += delta;
        }
        break;
      }
      case 0xc5: {  // multianewarray
        uint16_t idx = be16(code.data() + f.pc);
        uint8_t dims = code[f.pc + 2];
        f.pc += 3;
        std::string desc = f.cls->cpClassName(idx);
        std::vector<int32_t> counts(dims);
        for (int i = dims - 1; i >= 0; --i) {
          counts[i] = f.popInt();
        }
        f.push(JVal::MakeRef(allocMultiArray(desc, counts.data(), dims)));
        break;
      }
      case 0xc6:    // ifnull
      case 0xc7: {  // ifnonnull
        int16_t off = beS16(code.data() + f.pc);
        f.pc += 2;
        uint32_t r = f.popRef();
        if ((op == 0xc6 && r == 0) || (op == 0xc7 && r != 0)) {
          f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        }
        break;
      }
      case 0xc8: {  // goto_w
        int32_t off = beS32(code.data() + f.pc);
        f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        break;
      }
      case 0xc9: {  // jsr_w
        int32_t off = beS32(code.data() + f.pc);
        f.push(JVal::MakeInt(static_cast<int32_t>(f.pc + 4)));
        f.pc = static_cast<uint32_t>(static_cast<int32_t>(opPc) + off);
        break;
      }
      default:
        break;
    }
    return true;
  }
};

}  // namespace remedy

#endif  // BANANARCHY_REMEDY_JVM_HPP
