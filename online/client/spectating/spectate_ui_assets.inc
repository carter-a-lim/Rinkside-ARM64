// Spectating in the game's own front end (documentation/online/spectate-ui.md). Included by
// shared/frontend/branding_assets.cpp inside its anonymous namespace, so it reuses that file's BIG,
// RefPack and Apt machinery (Parse, Unpack, Pack, Repack, Word, Store, Asm, Source, Write).
//
// Every patch here appends one ActionScript block to an "Apt Data:1:7" movie and leaves
// the movie's own code as it is. The block is a new Action item on one of the root
// movie's frames: the frame's item list is copied to the end of the file with the item
// added, so no existing byte moves and no pointer in the file changes except that list's.
// The block wraps the screen's own methods (prototype or menu object members) the way
// ActionScript 2 code overrides them: keep the old one under a new name, install a
// function that adds the spectating case and calls the old one.
//
// How the Apt side learns the spectator state, and how it asks for a camera or to leave
// (online/client/spectating/spectate_ui.cpp): it loads small movies from fe/ion/game/rinkside/ with
// loadMovie. The loose-tree device hands every open to spectate_ui::ServeAsset, which
// answers rsstate.big with a movie whose one action sets _global.rsSpec to the current
// state, and treats an open of rscmd_<name>.big as that command. Apt reuses a movie it
// already holds by name, so spectate_ui.cpp makes its cache miss for these names: every
// loadMovie of them opens the file.
//
// Apt facts used (read with tools/re/apt_disasm.py; none of this has run):
// - DefineFunction2 is 0x8E, then aligned: name, argument count, registers << 16 | flags,
//   arguments (register, name pairs), body size, 0x98765432, 0x12345678; the body follows.
// - Calls push the arguments last to first, then the count, the object and the name.
// - InitObject takes (name, value) pairs in order then the count; InitArray takes the
//   elements last to first then the count.
// - 0xA2/0xAE/0xAF/0xB0-0xB3 take a one-byte index into the block's ConstantPool, 0xA3 a
//   two-byte one; the pool lists constant-file records.

// Records of the constant file ("Apt constant file", entry "1"): 8 bytes each from +32,
// count at +24, all kind 1 (string, offset into the file) in the supported movies.
class AptFile {
public:
  explicit AptFile(const Bytes &big) : original_(big), entries_(Parse(big)) {
    for (size_t i = 0; i < entries_.size(); ++i) {
      if (entries_[i].marker) continue;
      if (entries_[i].name == "0") data_ = i;
      if (entries_[i].name == "1") consts_ = i;
    }
    if (data_ == SIZE_MAX || consts_ == SIZE_MAX)
      throw std::runtime_error("Apt movie entries missing");
    d_ = Unpack(entries_[data_].bytes);
    c_ = Unpack(entries_[consts_].bytes);
    // Play Now (1:8) uses the same root frame and constant-table layout.
    if (d_.size() < 16 || (std::memcmp(d_.data(), "Apt Data:1:7", 12) != 0 &&
                           std::memcmp(d_.data(), "Apt Data:1:8", 12) != 0))
      throw std::runtime_error("unsupported Apt movie version");
    if (c_.size() < 32 || std::memcmp(c_.data(), "Apt constant file", 17) != 0 ||
        Word(c_, 28) != 32 || 32 + size_t(Word(c_, 24)) * 8 > c_.size())
      throw std::runtime_error("unsupported Apt constant file");
    for (uint32_t i = 0, n = Word(c_, 24); i < n; ++i) {
      if (Word(c_, 32 + i * 8) != 1)
        throw std::runtime_error("unsupported Apt constant kind");
      strings_.emplace(String(Word(c_, 32 + i * 8 + 4)), i);
    }
  }
  // The constant-file record holding `s`, added when the file has none.
  uint32_t Record(const std::string &s) {
    if (auto it = strings_.find(s); it != strings_.end()) return it->second;
    const uint32_t index = Word(c_, 24) + uint32_t(added_.size());
    added_.push_back(s);
    strings_.emplace(s, index);
    return index;
  }
  bool Has(const std::string &s) const { return strings_.count(s) != 0; }
  // Every use of the string `from` in the movie becomes `to`.
  void Rename(const std::string &from, const std::string &to) {
    const uint32_t at = uint32_t(c_.size());
    for (uint32_t i = 0, n = Word(c_, 24); i < n; ++i)
      if (String(Word(c_, 32 + i * 8 + 4)) == from) Store(c_, 32 + i * 8 + 4, at);
    c_.insert(c_.end(), to.begin(), to.end());
    c_.push_back(0);
    strings_.erase(from);
  }
  Bytes &data() { return d_; }
  // The root movie (its offset is the constant file's +20) and its frames.
  uint32_t Movie() const { return Word(c_, 20); }
  uint32_t FrameCount() const { return Word(d_, Movie() + 16); }
  // The last root frame that holds an Action or InitAction item: the movie's own
  // definitions run there, so a block added after them sees them.
  unsigned ScriptFrame() const {
    const uint32_t frames = Word(d_, Movie() + 20);
    for (unsigned f = FrameCount(); f-- > 0;) {
      const uint32_t n = Word(d_, frames + 8 * f), items = Word(d_, frames + 8 * f + 4);
      for (uint32_t k = 0; k < n; ++k) {
        const uint32_t kind = Word(d_, Word(d_, items + 4 * k));
        if (kind == 1 || kind == 8) return f;
      }
    }
    throw std::runtime_error("Apt movie has no script frame");
  }
  // Appends an Action item running `code` (assembled at `at`, see Begin) to root frame
  // `frame`; with `only`, it becomes the frame's one item.
  void AddAction(unsigned frame, size_t at, const Bytes &code, bool only = false, uint32_t clip = 0) {
    if (!clip) clip = Movie();
    if (frame >= Word(d_, clip + 16) || at != Aligned())
      throw std::runtime_error("Apt action placed out of order");
    d_.insert(d_.end(), code.begin(), code.end());
    const uint32_t item = Append({1, uint32_t(at)});
    const uint32_t entry = Word(d_, clip + 20) + 8 * frame;
    std::vector<uint32_t> list;
    if (!only)
      for (uint32_t k = 0, n = Word(d_, entry), items = Word(d_, entry + 4); k < n; ++k)
        list.push_back(Word(d_, items + 4 * k));
    list.push_back(item);
    const uint32_t items = Append(list);
    Store(d_, entry, uint32_t(list.size()));
    Store(d_, entry + 4, items);
  }
  // Points every constant-pool slot naming `from` in root frame `frame`'s actions at `to`, so
  // the stock code's uses of `from` name `to` instead; how many slots changed. Blocks added
  // later have their own pools and still reach `from`.
  unsigned RepointPool(unsigned frame, const std::string &from, const std::string &to) {
    const uint32_t old_record = Record(from), new_record = Record(to);
    const uint32_t entry = Word(d_, Movie() + 20) + 8 * frame;
    unsigned changed = 0;
    for (uint32_t k = 0, n = Word(d_, entry), items = Word(d_, entry + 4); k < n; ++k) {
      const uint32_t item = Word(d_, items + 4 * k);
      if (Word(d_, item) != 1) continue;
      const uint32_t code = Word(d_, item + 4);
      if (d_.at(code) != 0x88) continue;  // ConstantPool: aligned (count, array of records)
      const uint32_t op = (code + 1 + 3) & ~uint32_t(3);
      for (uint32_t i = 0, count = Word(d_, op), list = Word(d_, op + 4); i < count; ++i)
        if (Word(d_, list + 4 * i) == old_record) {
          Store(d_, list + 4 * i, new_record);
          ++changed;
        }
    }
    return changed;
  }
  // Where the next appended block starts (4-byte aligned).
  size_t Aligned() {
    d_.resize((d_.size() + 3) & ~size_t(3), 0);
    return d_.size();
  }
  // Appends big-endian words at the aligned end; their offset.
  uint32_t Append(const std::vector<uint32_t> &words) {
    const uint32_t at = uint32_t(Aligned());
    for (uint32_t w : words)
      for (int s = 24; s >= 0; s -= 8) d_.push_back(uint8_t(w >> s));
    return at;
  }
  uint32_t AppendString(const std::string &s) {
    const uint32_t at = uint32_t(Aligned());
    d_.insert(d_.end(), s.begin(), s.end());
    d_.push_back(0);
    return at;
  }
  Bytes Finish() {
    if (!added_.empty()) {
      // New records go after the table; every string offset moves past them.
      const uint32_t count = Word(c_, 24), grow = uint32_t(added_.size() * 8);
      for (uint32_t i = 0; i < count; ++i)
        Store(c_, 32 + i * 8 + 4, Word(c_, 32 + i * 8 + 4) + grow);
      c_.insert(c_.begin() + 32 + count * 8, added_.size() * 8, 0);
      for (size_t i = 0; i < added_.size(); ++i) {
        const size_t record = 32 + (count + i) * 8;
        Store(c_, record, 1);
        Store(c_, record + 4, uint32_t(c_.size()));
        c_.insert(c_.end(), added_[i].begin(), added_[i].end());
        c_.push_back(0);
      }
      Store(c_, 24, count + uint32_t(added_.size()));
      added_.clear();
    }
    entries_[data_].bytes = Pack(d_);
    entries_[consts_].bytes = Pack(c_);
    return Repack(original_, entries_);
  }

private:
  std::string String(uint32_t at) const {
    if (at >= c_.size()) throw std::runtime_error("Apt constant string out of range");
    const auto end = std::find(c_.begin() + at, c_.end(), 0);
    if (end == c_.end()) throw std::runtime_error("unterminated Apt constant string");
    return std::string(c_.begin() + at, end);
  }
  const Bytes &original_;
  std::vector<Entry> entries_;
  size_t data_ = SIZE_MAX, consts_ = SIZE_MAX;
  Bytes d_, c_;
  std::unordered_map<std::string, uint32_t> strings_;
  std::vector<std::string> added_;
};

// An ActionScript block for AptFile::AddAction: its own ConstantPool, function literals
// (DefineFunction2) and the small data they point at, placed after the code.
class Script : public Asm {
public:
  // Ops used below (EA Apt numbering).
  enum : uint8_t {
    kEnd = 0x00, kAdd = 0x47, kNot = 0x12, kPop = 0x17, kSetVariable = 0x1D, kReturn = 0x3E,
    kNewObject = 0x40, kInitArray = 0x42, kInitObject = 0x43, kLess = 0x48, kEquals = 0x49,
    kToNumber = 0x4A, kDup = 0x4C, kGetMember = 0x4E, kSetMember = 0x4F, kIncrement = 0x50,
    kCallMethod = 0x52, kCallMethodPop = 0x5D, kGreater = 0x67, kThis = 0x70, kGlobal = 0x71,
    kTrue = 0x73, kFalse = 0x74, kNull = 0x75, kUndefined = 0x76, kJump = 0x99, kIf = 0x9D,
  };
  // r1 this, r2 _global, parameters from r3 (DefineFunction2 flags: preload this and
  // _global, suppress super and arguments).
  static constexpr uint32_t kFlags = 0x129;

  Script(AptFile &file, size_t at) : Asm(at), file_(file), at_(at) {
    (*this)({0x88});
    Align();
    pool_count_at_ = size();
    (*this)({0, 0, 0, 0, 0, 0, 0, 0});
    Pointer(kPool, 0);
  }
  // Pushes a string constant.
  Script &S(const std::string &s) {
    const uint32_t i = Index(s);
    if (i < 256) (*this)({0xA2, uint8_t(i)});
    else (*this)({0xA3, uint8_t(i >> 8), uint8_t(i)});
    return *this;
  }
  Script &Var(const std::string &s) { return Op1(0xAE, s); }      // push the variable s
  Script &Mem(const std::string &s) { return Op1(0xAF, s); }      // top = top.s
  Script &Call(const std::string &s) { return Op1(0xB3, s); }     // obj.s(args), kept
  Script &CallPop(const std::string &s) { return Op1(0xB2, s); }  // obj.s(args), dropped
  // The same in the plain CallMethod form. EA's named form above only reaches script functions: on one of the
  // game's native ones (ltxt, ION_MyClub's) it is a call to a null function.
  Script &CallAny(const std::string &s) { S(s); (*this)({kCallMethod}); return *this; }
  Script &CallAnyPop(const std::string &s) { S(s); (*this)({kCallMethodPop}); return *this; }
  // s(args), kept. The plain CallFunction form, as the game's own movies call setInterval:
  // they never use EA's named form 0xB1.
  Script &CallFn(const std::string &s) { S(s); (*this)({0x3D}); return *this; }
  Script &Reg(unsigned r) { (*this)({0xB9, uint8_t(r)}); return *this; }
  Script &Int(int32_t v) {
    if (v == 0) (*this)({0x59});
    else if (v == 1) (*this)({0x5A});
    else if (v >= -128 && v < 128) (*this)({0xB5, uint8_t(v)});
    else if (v >= -32768 && v < 32768) (*this)({0xB6, uint8_t(v >> 8), uint8_t(v)});
    else
      Long(v);
    return *this;
  }
  Script &Long(int32_t v) {  // always the 4-byte form (EA's 0xB7 is not aligned)
    (*this)({0xB7});
    for (int s = 24; s >= 0; s -= 8) (*this)({uint8_t(uint32_t(v) >> s)});
    return *this;
  }
  Script &Op(std::initializer_list<uint8_t> ops) { (*this)(ops); return *this; }
  Script &Set(unsigned r) { Store(r); return *this; }  // r = top, popped

  // A function literal (pushed when it ends): Begin, the body, then End.
  size_t Begin(std::initializer_list<const char *> params, unsigned registers) {
    (*this)({0x8E});
    Align();
    (*this)({0, 0, 0, 0});
    Pointer(kString, Blob(""));
    Words({uint32_t(params.size()), registers << 16 | kFlags});
    std::vector<std::pair<uint32_t, std::string>> args;
    uint32_t reg = 3;
    for (const char *p : params) args.push_back({reg++, p});
    if (reg > registers) throw std::runtime_error("Apt function registers too few");
    args_.push_back(std::move(args));
    (*this)({0, 0, 0, 0});
    Pointer(kArgs, uint32_t(args_.size() - 1));
    const size_t size_at = this->size();
    Words({0, 0x98765432, 0x12345678});
    functions_.push_back({size_at, size(), 0});
    return functions_.size() - 1;
  }
  void End(size_t function) { functions_.at(function).end = size(); }

  // The block: code, End, then the pool, argument lists and strings. Pointers are
  // absolute offsets in the movie's data file.
  Bytes Build() {
    (*this)({kEnd});
    Bytes code = Finish(size());
    for (const auto &f : functions_) {
      if (!f.end) throw std::runtime_error("unfinished Apt function");
      nhl::branding::Store(code, f.size_at, uint32_t(f.end - f.body));
    }
    nhl::branding::Store(code, pool_count_at_, uint32_t(pool_.size()));
    // Data after the code, 4-byte aligned: pool, argument lists, strings.
    size_t at = (at_ + code.size() + 3) & ~size_t(3);
    code.resize(at - at_, 0);
    const uint32_t pool_at = uint32_t(at);
    for (uint32_t record : pool_) Put(code, record);
    std::vector<uint32_t> args_at;
    std::vector<std::pair<size_t, uint32_t>> arg_names;  // where a name pointer goes, its string
    for (const auto &list : args_) {
      args_at.push_back(uint32_t(at_ + code.size()));
      for (const auto &[reg, name] : list) {
        Put(code, reg);
        arg_names.push_back({code.size(), Blob(name)});
        Put(code, 0);
      }
    }
    std::vector<uint32_t> strings_at;
    for (const auto &s : blob_) {
      strings_at.push_back(uint32_t(at_ + code.size()));
      code.insert(code.end(), s.begin(), s.end());
      code.push_back(0);
      code.resize((code.size() + 3) & ~size_t(3), 0);
    }
    for (const auto &[where, s] : arg_names) nhl::branding::Store(code, where, strings_at.at(s));
    for (const auto &[where, kind, id] : pointers_)
      nhl::branding::Store(code, where, kind == kPool ? pool_at
                                         : kind == kArgs ? args_at.at(id)
                                                         : strings_at.at(id));
    return code;
  }

private:
  enum Kind { kPool, kArgs, kString };
  struct Function {
    size_t size_at, body, end;
  };
  struct Fixup {
    size_t where;
    Kind kind;
    uint32_t id;
  };
  Script &Op1(uint8_t op, const std::string &s) {
    const uint32_t i = Index(s);
    // Named instructions have a one-byte operand. Large menus (notably
    // offline pause with Threes) need PushConstW and the stack form instead.
    if (i >= 256) {
      switch (op) {
        case 0xAE: return S(s).Op({0x1C});  // GetVariable
        case 0xAF: return S(s).Op({kGetMember});
        case 0xB3: return CallAny(s);
        case 0xB2: return CallAnyPop(s);
        default: throw std::runtime_error("Unknown Apt named instruction");
      }
    }
    (*this)({op, uint8_t(i)});
    return *this;
  }
  uint32_t Index(const std::string &s) {
    if (auto it = index_.find(s); it != index_.end()) return it->second;
    const uint32_t i = uint32_t(pool_.size());
    pool_.push_back(file_.Record(s));
    index_.emplace(s, i);
    return i;
  }
  uint32_t Blob(const std::string &s) {
    for (uint32_t i = 0; i < blob_.size(); ++i)
      if (blob_[i] == s) return i;
    blob_.push_back(s);
    return uint32_t(blob_.size() - 1);
  }
  // The 4 bytes just emitted take a pointer filled in by Build.
  void Pointer(Kind kind, uint32_t id) { pointers_.push_back({size() - 4, kind, id}); }
  void Words(std::initializer_list<uint32_t> words) {
    for (uint32_t w : words)
      for (int s = 24; s >= 0; s -= 8) (*this)({uint8_t(w >> s)});
  }
  static void Put(Bytes &b, uint32_t w) {
    for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(w >> s));
  }
  AptFile &file_;
  size_t at_;
  size_t pool_count_at_ = 0;
  std::vector<uint32_t> pool_;
  std::unordered_map<std::string, uint32_t> index_;
  std::vector<std::vector<std::pair<uint32_t, std::string>>> args_;
  std::vector<std::string> blob_;
  std::vector<Fixup> pointers_;
  std::vector<Function> functions_;
};

// The menu movie StateMovie builds on, read once a launch by PrepareAssets.
std::mutex g_state_mutex;
std::shared_ptr<const Bytes> g_state_base;

// ---- The scripts --------------------------------------------------------------------
// Each comment gives the ActionScript that the bytecode under it is.

constexpr const char *kStateUrl = "game/rinkside/rsstate.swf";  // fe/ion/game/rinkside/rsstate.big
constexpr const char *kCmdUrl = "game/rinkside/rscmd_";         // + name + ".swf"
constexpr const char *kHudFont = "EA HelveticaNeue Con Bold";   // the scorebug's own font
constexpr const char *kMarker = "rsSpecPatched";  // in every patched movie's constants
constexpr const char *kForfeitItem = "RS_FORFEIT";  // the pause menus' Forfeit item (tools/content/spectate_texts.py)
// overlay_0 loads the state as rshud.big instead: the host then knows the scorebug is up
// and showing notices (spectate_ui::HudShowsNotices), so the overlay card stays away.
constexpr const char *kHudStateUrl = "game/rinkside/rshud.swf";
constexpr size_t kNoticeBytes = 192;  // the notice's fixed-size record in the state movie
constexpr int kNoticeTicks = 15;      // seconds (interval ticks) the scorebug holds the notice

using K = Script;

// _global.ltxt(key), the game's localizer; r2 is _global in every function here.
void Ltxt(Script &a, const char *key) { a.S(key).Int(1).Reg(2).S("ltxt").Op({K::kCallMethod}); }
// <reg>.GetAttribute("RSLIVE") == "1": a game-list entry for a live match (contract C9).
void IsLive(Script &a, unsigned reg) {
  a.S("RSLIVE").Int(1).Reg(reg).S("GetAttribute").Op({K::kCallMethod});
  a.S("1").Op({K::kEquals});
}

// Pushes a popup button: its text, what it calls (`callback` pushes a function) with no argument.
template <class F>
void WatchButton(Script &a, int index, const char *label, F callback) {
  const std::string n = std::to_string(index);
  a.S("btnLabel" + n).S(label);  // a key: the button looks its own text up (the message's text it does not)
  a.S("callbackFunction" + n);
  callback();
  a.S("param" + n).Op({K::kNull});
}

// Asks how to enter a match in progress, for r[game] with the attributes RSMID and RSNOPEN read by `attribute`:
//   open positions: Drop In / Spectate / Cancel;  none, or not a Team Play match: Spectate / Cancel.
// The text is resolved here: the popup's own localizer does not see RinkSide's keys.
template <class A, class D, class W, class C>
void AskToWatch(Script &a, unsigned text, A attribute, D drop_in, W watch, C cancel) {
  const unsigned open = a.Label(), full = a.Label(), two = a.Label(), shown = a.Label();
  auto show = [&] { a.CallPop("showByObj"); };
  auto head = [&](int buttons) {
    a.S("strId").S("RS_WATCH_ASK").S("popupType").S("w").S("title").S("").S("isMessageLocalize").Op({K::kTrue});
    a.S("message").Reg(text).S("nButtons").Int(buttons).S("defaultBtn").Int(0);
  };
  attribute("RSMID");
  a.S("1").Op({K::kEquals, K::kNot});
  Ltxt(a, "RS_ASK_WATCH");
  a.Set(text);
  a.Branch(K::kIf, two);
  attribute("RSNOPEN");
  a.Op({K::kToNumber}).Int(0).Op({K::kGreater});
  a.Branch(K::kIf, open);
  a.Bind(full);
  Ltxt(a, "RS_ASK_WATCH_FULL");
  a.Set(text);
  a.Bind(two);
  head(2);
  WatchButton(a, 0, "RS_SPECTATE", watch);
  WatchButton(a, 1, "OSDK_CANCEL", cancel);
  a.Int(13).Op({K::kInitObject}).Int(1).Reg(2).Mem("EA_ZONE").Mem("gStdPopup");
  show();
  a.Branch(K::kJump, shown);
  a.Bind(open);
  Ltxt(a, "RS_ASK_DROP_IN");
  a.Set(text);
  head(3);
  WatchButton(a, 0, "RS_DROP_IN", drop_in);
  WatchButton(a, 1, "RS_SPECTATE", watch);
  WatchButton(a, 2, "OSDK_CANCEL", cancel);
  a.Int(16).Op({K::kInitObject}).Int(1).Reg(2).Mem("EA_ZONE").Mem("gStdPopup");
  show();
  a.Bind(shown);
}
// <clip>[name].removeMovieClip(); <clip>.createEmptyMovieClip(name, depth).loadMovie(<url
// on the stack>); `clip` pushes the parent clip. The last clip goes first, so it lets go of
// its movie; the load opens the file again because spectate_ui.cpp keeps these names out
// of Apt's movie cache (verified: one rsstate open a second, one cached entry).
template <class Clip> void LoadInto(Script &a, const char *name, int depth, Clip clip) {
  a.Int(0);
  clip();
  a.Mem(name).CallPop("removeMovieClip");
  a.Int(1).Int(depth).S(name).Int(2);
  clip();
  a.S("createEmptyMovieClip").Op({K::kCallMethod}).CallPop("loadMovie");
}
// Frame code: (function (t) { body })(this), or (function () { body })().
template <class Body> void RunOnce(Script &a, bool with_this, unsigned registers, Body body) {
  if (with_this) a.Op({K::kThis}).Int(1);
  else a.Int(0);
  const size_t f = with_this ? a.Begin({"t"}, registers) : a.Begin({}, registers);
  body();
  a.End(f);
  a.Op({K::kUndefined, K::kCallMethodPop});
}
// Return {name, isHidden, isDisabled, subMenu, screenID: null, MenuCallback}, each pushed
// by its lambda: a pause-menu item as the menus' own dynamic callbacks build it.
template <class N, class H, class D, class M, class C>
void ReturnItem(Script &a, N name, H hidden, D disabled, M submenu, C callback) {
  a.S("name");
  name();
  a.S("isHidden");
  hidden();
  a.S("isDisabled");
  disabled();
  a.S("subMenu");
  submenu();
  a.S("screenID").Op({K::kNull}).S("MenuCallback");
  callback();
  a.Int(6).Op({K::kInitObject, K::kReturn});
}
Bytes FinishScript(AptFile &file, size_t at, Script &a, bool only = false) {
  file.AddAction(file.ScriptFrame(), at, a.Build(), only);
  return file.Finish();
}
void Require(const AptFile &file, std::initializer_list<const char *> names, const char *what) {
  for (const char *name : names)
    if (!file.Has(name)) throw std::runtime_error(std::string(what) + " lacks " + name);
  if (file.Has(kMarker)) throw std::runtime_error(std::string(what) + " is patched already");
}

// Online game browser (Community > Lobby > a room > View Sessions, and the custom-match
// search): a live match shows "In Progress" (and its watchers) where a row shows FULL or
// PRIVATE SESSION, its A legend reads "Spectate", and A joins it by the stock join, which
// Blaze turns into a spectate join (contract C8). The class lives on in _global after
// the screen unloads, so it is wrapped once.
//   var P = online.screens.matchmaking.GameBrowser.prototype;
//   if (P && P.rsCanJoin0 == undefined) {
//     P.rsCanJoin0 = P.canJoinSession;
//     P.canJoinSession = function (s) { return live(s) || this.rsCanJoin0(s); };
//     P.rsUpdateRow0 = P.updateRow;
//     P.updateRow = function (row, index) {
//       this.rsUpdateRow0(row, index);
//       if (!(index < this.mNumberSessionsFound)) return;
//       var s = this.mMatchmaker.GetSessionAtIndex(index);
//       if (!live(s)) return;
//       var text;
//       if (s.GetAttribute("RSMID") == "1") {   // takes mid-match joins (Blaze: RSNOPEN open)
//         var k = Number(s.GetAttribute("RSNOPEN"));
//         text = k > 0 ? gEaso.formatString(ltxt("RS_GB_MIDGAME"), [k]) : ltxt("RS_GB_MIDGAME_FULL");
//       } else {
//         var n = Number(s.GetAttribute("RSWCH"));
//         text = n > 0 ? gEaso.formatString(ltxt("RS_GB_LIVE_WATCHING"), [n]) : ltxt("RS_GB_LIVE");
//       }
//       row.txtMatchQuality.text = text;
//       row.mcSlider._visible = false;
//     };
//     P.rsHelp0 = P.getCurrentHelpItems;
//     P.getCurrentHelpItems = function () {   // A is the first item when joinable
//       var items = this.rsHelp0();
//       var s = this.mMatchmaker.GetSessionAtIndex(this.mcSessionsRc.getSelectedIndex());
//       var key = s.GetAttribute("RSMID") == "1" && Number(s.GetAttribute("RSNOPEN")) > 0
//           ? "RS_GB_JOIN_MIDGAME" : "RS_SPECTATE";
//       if (live(s) && items.length > 0)
//         items[0] = ion.manager.HelpItem.CreateHelpItem("ADVANCE", ltxt(key), ltxt(key));
//       return items;
//     };
//     P.rsJoin0 = P.joinSession;   // a live match: Drop In or Spectate? (none open: watch it)
//     P.joinSession = function (index) { ... AskToWatch ... };
//     P.rsTeamLock0 = P.showTeamLockedPopup;   // no "join the <team> side?" when watching
//     P.showTeamLockedPopup = function (s, index) {
//       if (live(s)) this.joinSession(index); else this.rsTeamLock0(s, index);
//     };
//   }
Bytes WithLiveGames(const Bytes &original) {
  AptFile file(original);
  Require(file, {"canJoinSession", "updateRow", "getCurrentHelpItems", "showTeamLockedPopup",
                 "joinSession", "txtMatchQuality", "mcSlider", "mNumberSessionsFound",
                 "GetSessionAtIndex", "mcSessionsRc", "GetAttribute", "CreateHelpItem"},
          "game browser");
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, false, 4, [&] {
    const unsigned done = a.Label();
    a.Var("online").Mem("screens").Mem("matchmaking").Mem("GameBrowser").Mem("prototype").Set(3);
    a.Reg(3).Op({K::kNot});
    a.Branch(K::kIf, done);
    a.Reg(3).Mem("rsCanJoin0").Op({K::kUndefined, K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    a.S(kMarker).Op({K::kPop});

    a.Reg(3).S("rsCanJoin0").Reg(3).Mem("canJoinSession").Op({K::kSetMember});
    a.Reg(3).S("canJoinSession");
    {
      const size_t f = a.Begin({"s"}, 4);
      const unsigned yes = a.Label();
      IsLive(a, 3);
      a.Branch(K::kIf, yes);
      a.Reg(3).Int(1).Reg(1).S("rsCanJoin0").Op({K::kCallMethod, K::kReturn});
      a.Bind(yes);
      a.Op({K::kTrue, K::kReturn});
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(3).S("rsUpdateRow0").Reg(3).Mem("updateRow").Op({K::kSetMember});
    a.Reg(3).S("updateRow");
    {
      const size_t f = a.Begin({"row", "index"}, 8);
      const unsigned out = a.Label(), watched = a.Label(), show = a.Label(), notmid = a.Label(), open = a.Label();
      a.Reg(4).Reg(3).Int(2).Reg(1).CallPop("rsUpdateRow0");
      a.Reg(4).Reg(1).Mem("mNumberSessionsFound").Op({K::kLess, K::kNot});
      a.Branch(K::kIf, out);
      a.Reg(4).Int(1).Reg(1).Mem("mMatchmaker").S("GetSessionAtIndex").Op({K::kCallMethod});
      a.Set(5);
      IsLive(a, 5);
      a.Op({K::kNot});
      a.Branch(K::kIf, out);
      a.S("RSMID").Int(1).Reg(5).S("GetAttribute").Op({K::kCallMethod});
      a.S("1").Op({K::kEquals, K::kNot});
      a.Branch(K::kIf, notmid);
      a.S("RSNOPEN").Int(1).Reg(5).S("GetAttribute").Op({K::kCallMethod, K::kToNumber}).Set(6);
      a.Reg(6).Int(0).Op({K::kGreater});
      a.Branch(K::kIf, open);
      Ltxt(a, "RS_GB_MIDGAME_FULL");
      a.Set(7);
      a.Branch(K::kJump, show);
      a.Bind(open);
      a.Reg(6).Int(1).Op({K::kInitArray});
      Ltxt(a, "RS_GB_MIDGAME");
      a.Int(2).Reg(2).Mem("gEaso").S("formatString").Op({K::kCallMethod}).Set(7);
      a.Branch(K::kJump, show);
      a.Bind(notmid);
      a.S("RSWCH").Int(1).Reg(5).S("GetAttribute").Op({K::kCallMethod, K::kToNumber}).Set(6);
      a.Reg(6).Int(0).Op({K::kGreater});
      a.Branch(K::kIf, watched);
      Ltxt(a, "RS_GB_LIVE");
      a.Set(7);
      a.Branch(K::kJump, show);
      a.Bind(watched);
      a.Reg(6).Int(1).Op({K::kInitArray});
      Ltxt(a, "RS_GB_LIVE_WATCHING");
      a.Int(2).Reg(2).Mem("gEaso").S("formatString").Op({K::kCallMethod}).Set(7);
      a.Bind(show);
      a.Reg(3).Mem("txtMatchQuality").S("text").Reg(7).Op({K::kSetMember});
      a.Reg(3).Mem("mcSlider").S("_visible").Op({K::kFalse, K::kSetMember});
      a.Bind(out);
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(3).S("rsHelp0").Reg(3).Mem("getCurrentHelpItems").Op({K::kSetMember});
    a.Reg(3).S("getCurrentHelpItems");
    {
      const size_t f = a.Begin({}, 6);
      const unsigned out = a.Label(), label = a.Label();
      a.Int(0).Reg(1).S("rsHelp0").Op({K::kCallMethod}).Set(3);
      a.Int(0).Reg(1).Mem("mcSessionsRc").S("getSelectedIndex").Op({K::kCallMethod});
      a.Int(1).Reg(1).Mem("mMatchmaker").S("GetSessionAtIndex").Op({K::kCallMethod}).Set(4);
      IsLive(a, 4);
      a.Op({K::kNot});
      a.Branch(K::kIf, out);
      a.Reg(3).Mem("length").Int(0).Op({K::kGreater, K::kNot});
      a.Branch(K::kIf, out);
      a.S("RS_SPECTATE").Set(5);
      a.S("RSMID").Int(1).Reg(4).S("GetAttribute").Op({K::kCallMethod});
      a.S("1").Op({K::kEquals, K::kNot});
      a.Branch(K::kIf, label);
      a.S("RSNOPEN").Int(1).Reg(4).S("GetAttribute").Op({K::kCallMethod, K::kToNumber});
      a.Int(0).Op({K::kGreater, K::kNot});
      a.Branch(K::kIf, label);
      a.S("RS_GB_JOIN_MIDGAME").Set(5);
      a.Bind(label);
      a.Reg(3).Int(0);
      a.Reg(5).Int(1).Reg(2).S("ltxt").Op({K::kCallMethod});
      a.Reg(5).Int(1).Reg(2).S("ltxt").Op({K::kCallMethod});
      a.S("ADVANCE").Int(3).Var("ion").Mem("manager").Mem("HelpItem").S("CreateHelpItem");
      a.Op({K::kCallMethod, K::kSetMember});
      a.Bind(out);
      a.Reg(3).Op({K::kReturn});
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(3).S("rsJoin0").Reg(3).Mem("joinSession").Op({K::kSetMember});
    a.Reg(3).S("joinSession");
    {
      const size_t f = a.Begin({"index"}, 7);
      const unsigned stock = a.Label();
      a.Reg(3).Int(1).Reg(1).Mem("mMatchmaker").S("GetSessionAtIndex").Op({K::kCallMethod}).Set(4);
      IsLive(a, 4);
      a.Op({K::kNot});
      a.Branch(K::kIf, stock);
      auto attribute = [&](const char *name) { a.S(name).Int(1).Reg(4).S("GetAttribute").Op({K::kCallMethod}); };
      attribute("RSGID");  // the game's id; a server that sends none: the stock join watches
      a.Op({K::kToNumber}).Int(0).Op({K::kGreater, K::kNot});
      a.Branch(K::kIf, stock);
      a.Reg(2).S("rsBrowse").S("screen").Reg(1).S("index").Reg(3).S("game");
      attribute("RSGID");
      a.Int(3).Op({K::kInitObject, K::kSetMember});
      auto drop_in = [&] {
        const size_t d = a.Begin({}, 4);
        a.Reg(2).Mem("rsBrowse").Set(3);
        a.Reg(3).Mem("index").Int(1).Reg(3).Mem("screen").CallPop("rsJoin0");
        a.End(d);
      };
      auto watch = [&] {
        const size_t w = a.Begin({}, 3);
        a.S("RSgrid:watch ").Reg(2).Mem("rsBrowse").Mem("game").Op({K::kAdd, 0x26});
        a.End(w);
      };
      AskToWatch(a, 5, attribute, drop_in, watch, [&] { a.Op({K::kUndefined}); });
      a.Op({K::kUndefined, K::kReturn});
      a.Bind(stock);
      a.Reg(3).Int(1).Reg(1).CallPop("rsJoin0");
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(3).S("rsTeamLock0").Reg(3).Mem("showTeamLockedPopup").Op({K::kSetMember});
    a.Reg(3).S("showTeamLockedPopup");
    {
      const size_t f = a.Begin({"s", "index"}, 5);
      const unsigned stock = a.Label();
      IsLive(a, 3);
      a.Op({K::kNot});
      a.Branch(K::kIf, stock);
      a.Reg(4).Int(1).Reg(1).CallPop("joinSession");
      a.Op({K::kUndefined, K::kReturn});
      a.Bind(stock);
      a.Reg(4).Reg(3).Int(2).Reg(1).CallPop("rsTeamLock0");
      a.End(f);
    }
    a.Op({K::kSetMember});
    a.Bind(done);
  });
  return FinishScript(file, at, a);
}

// The scorebug (overlay_0, overlay_27): in an online match a hidden clip on it refreshes _global.rsSpec every
// second (the pause menus read it), shows the update notice and does Stop Spectating. That one spectates and with
// what controls is the host's strip (nhl_spectator_menu.cpp): a line here lies behind the scorebug.
//   (function (t) {
//     var h = t.createEmptyMovieClip("rsSpecHud", 16000);
//     h._visible = false;
//     _global.rsSpecHud = h;
//     if (_global.rsHudTimer != undefined) clearInterval(_global.rsHudTimer);
//     _global.rsHudTimer = setInterval(function () {
//       var h = _global.rsSpecHud;
//       if (!_global.isOnline() && !notice) { h._visible = false; return; }
//       h.createEmptyMovieClip("rsLoad", 3).loadMovie(notice ? kHudStateUrl : kStateUrl);
//       var st = _global.rsSpec;
//       if (notice) {   // overlay_0: the update notice in the scorebug's own drop-down
//         var o = h._parent.cOverlay, g = _global;
//         if (st.nid && st.nid != g.rsNoticeId && o.updateClockMessage &&
//             o.mPanelState != 2 /* PANEL_STATE_MSG: the game's own message */ && !o.m_isHidden) {
//           g.rsNoticeId = st.nid; g.rsNoticeText = st.notice; g.rsNoticeLeft = kNoticeTicks;
//           o.updateClockMessage(st.notice, "1");
//           h.createEmptyMovieClip("rsAck", 4).loadMovie(kCmdUrl + "notice.swf");
//         } else if (g.rsNoticeLeft) {
//           g.rsNoticeLeft = g.rsNoticeLeft - 1;
//           if (!g.rsNoticeLeft && o.mPanelState == 2 && o.mExtendedMessageText == g.rsNoticeText)
//             o.updateClockMessage("", "0");   // ours still up: the game's own hide
//         }
//       }
//       if (!_global.isOnline() || !st.on) { h._visible = false; return; }
//       if (!st.leave) g.rsLeaving = false;
//       else if (g.rsLeaving) ;
//       else if (!g.gGetCurrentZone()) g.enable3D(false);   // to the menus' zone
//       else if (g.EA_ZONE.commonMainInit.bInZoneTransition) ;
//       else if (g.EA_ZONE.gMainMenu.GetIsActive()) g.EA_ZONE.gMainMenu.Hide(false);
//       else {   // Stop Spectating: what the pause menu's Exit does (fLimitedQuitMatch)
//         g.gEnableMenu(true);
//         g.rsLeaving = true;
//         g.gLockStartButton(true);
//         g.EA_ZONE.gScreenFlowManager.setFlowState(0); g.EA_ZONE.gScreenFlowManager.setFlowSubState(0);
//         g.EA_ZONE.gSM.clearStack(); g.EA_ZONE.gSM.changeMainScreen(g.SCREEN.MISC.BLANK);
//         trace("RSgrid:quit");
//       }
//     }, 1000);
//   })(this);
Bytes WithSpectatingTag(const Bytes &original, bool notice) {
  AptFile file(original);
  Require(file, {"mcClockText", "updateScore"}, "scorebug");
  if (notice) Require(file, {"updateClockMessage", "mPanelState", "mExtendedMessageText", "m_isHidden"}, "scorebug");
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, true, 6, [&] {
    const unsigned timer = a.Label();
    a.S(kMarker).Op({K::kPop});
    a.Int(16000).S("rsSpecHud").Int(2).Reg(3).S("createEmptyMovieClip").Op({K::kCallMethod});
    a.Set(4);
    a.Reg(4).S("_visible").Op({K::kFalse, K::kSetMember});
    a.Reg(2).S("rsSpecHud").Reg(4).Op({K::kSetMember});
    a.Reg(2).Mem("rsHudTimer").Op({K::kUndefined, K::kEquals});
    a.Branch(K::kIf, timer);
    a.Reg(2).Mem("rsHudTimer").Int(1).CallFn("clearInterval").Op({K::kPop});
    a.Bind(timer);
    a.Reg(2).S("rsHudTimer").Int(1000);
    {
      const size_t f = a.Begin({}, 7);
      const unsigned hide = a.Label();
      auto offline = [&] {
        a.Int(0).Reg(2).S("isOnline").Op({K::kCallMethod, K::kNot});
        a.Branch(K::kIf, hide);
      };
      a.Reg(2).Mem("rsSpecHud").Set(3);
      if (!notice) offline();
      a.S(notice ? kHudStateUrl : kStateUrl);
      LoadInto(a, "rsLoad", 3, [&] { a.Reg(3); });
      a.Reg(2).Mem("rsSpec").Set(4);
      if (notice) {
        const unsigned count = a.Label(), noticed = a.Label();
        a.Reg(3).Mem("_parent").Mem("cOverlay").Set(5);
        a.Reg(4).Mem("nid").Op({K::kNot});
        a.Branch(K::kIf, count);
        a.Reg(4).Mem("nid").Reg(2).Mem("rsNoticeId").Op({K::kEquals});
        a.Branch(K::kIf, count);
        a.Reg(5).Mem("updateClockMessage").Op({K::kNot});
        a.Branch(K::kIf, count);
        a.Reg(5).Mem("mPanelState").Int(2).Op({K::kEquals});
        a.Branch(K::kIf, count);
        a.Reg(5).Mem("m_isHidden");
        a.Branch(K::kIf, count);
        a.Reg(2).S("rsNoticeId").Reg(4).Mem("nid").Op({K::kSetMember});
        a.Reg(2).S("rsNoticeText").Reg(4).Mem("notice").Op({K::kSetMember});
        a.Reg(2).S("rsNoticeLeft").Int(kNoticeTicks).Op({K::kSetMember});
        a.S("1").Reg(4).Mem("notice").Int(2).Reg(5).CallPop("updateClockMessage");
        a.S(std::string(kCmdUrl) + "notice.swf");
        LoadInto(a, "rsAck", 4, [&] { a.Reg(3); });
        a.Branch(K::kJump, noticed);
        a.Bind(count);
        a.Reg(2).Mem("rsNoticeLeft").Op({K::kNot});
        a.Branch(K::kIf, noticed);
        a.Reg(2).S("rsNoticeLeft").Reg(2).Mem("rsNoticeLeft").Int(-1).Op({K::kAdd, K::kSetMember});
        a.Reg(2).Mem("rsNoticeLeft");
        a.Branch(K::kIf, noticed);
        a.Reg(5).Mem("mPanelState").Int(2).Op({K::kEquals, K::kNot});
        a.Branch(K::kIf, noticed);
        a.Reg(5).Mem("mExtendedMessageText").Reg(2).Mem("rsNoticeText").Op({K::kEquals, K::kNot});
        a.Branch(K::kIf, noticed);
        a.S("0").S("").Int(2).Reg(5).CallPop("updateClockMessage");
        a.Bind(noticed);
        offline();
      }
      a.Reg(4).Mem("on").Op({K::kNot});
      a.Branch(K::kIf, hide);
      const unsigned leave = a.Label(), left = a.Label();
      a.Reg(4).Mem("leave");
      a.Branch(K::kIf, leave);
      a.Reg(2).S("rsLeaving").Op({K::kFalse, K::kSetMember});
      a.Branch(K::kJump, left);
      a.Bind(leave);
      a.Reg(2).Mem("rsLeaving");
      a.Branch(K::kIf, left);
      // The menus only run in their own zone, which opening the pause menu switches to for a player. Quit once
      // that switch is over (1 s) and no menu is open: the main menu does not show otherwise.
      const unsigned menus = a.Label();
      a.Int(0).Reg(2).S("gGetCurrentZone").Op({K::kCallMethod});
      a.Branch(K::kIf, menus);
      a.Op({K::kFalse}).Int(1).Reg(2).CallPop("enable3D");
      a.Branch(K::kJump, left);
      a.Bind(menus);
      a.Reg(2).Mem("EA_ZONE").Mem("commonMainInit").Mem("bInZoneTransition");
      a.Branch(K::kIf, left);
      const unsigned closed = a.Label();
      a.Int(0).Reg(2).Mem("EA_ZONE").Mem("gMainMenu").S("GetIsActive").Op({K::kCallMethod, K::kNot});
      a.Branch(K::kIf, closed);
      a.Op({K::kFalse}).Int(1).Reg(2).Mem("EA_ZONE").Mem("gMainMenu").CallPop("Hide");
      a.Branch(K::kJump, left);
      a.Bind(closed);
      a.Op({K::kTrue}).Int(1).Reg(2).CallPop("gEnableMenu");
      a.Reg(2).S("rsLeaving").Op({K::kTrue, K::kSetMember});
      a.Op({K::kTrue}).Int(1).Reg(2).CallPop("gLockStartButton");
      a.Int(0).Int(1).Reg(2).Mem("EA_ZONE").Mem("gScreenFlowManager").CallPop("setFlowState");
      a.Int(0).Int(1).Reg(2).Mem("EA_ZONE").Mem("gScreenFlowManager").CallPop("setFlowSubState");
      a.Int(0).Reg(2).Mem("EA_ZONE").Mem("gSM").CallPop("clearStack");
      a.Reg(2).Mem("SCREEN").Mem("MISC").Mem("BLANK").Int(1).Reg(2).Mem("EA_ZONE").Mem("gSM").CallPop("changeMainScreen");
      a.S("RSgrid:quit").Op({0x26});
      a.Bind(left);
      a.Bind(hide);
      a.Reg(3).S("_visible").Op({K::kFalse, K::kSetMember});
      a.End(f);
    }
    a.Int(2).CallFn("setInterval").Op({K::kSetMember});
  });
  return FinishScript(file, at, a);
}

// A pause menu (`menu` is its item object: objOnlineLimitedPauseMenu, objOfflinePauseMenu).
// Spectating: Resume, Camera (Broadcast, Follow Puck, Follow Player, and Next / Previous
// Player while following one), Join Match (the open positions of an EASHL match; picking one
// asks Blaze for it) and Cancel Join, and Stop Spectating; the menu's other items are hidden.
// Playing, with watchers: a greyed "N Watching" last. Playing a team game whose team may forfeit
// (rsSpec.ff, online/client/match/forfeit.h): Forfeit (RS_FORFEIT) just above Exit, which asks RS_FORFEIT_CONFIRM ("Are
// you sure you want to start a vote to forfeit?") and on Yes starts the vote (rscmd_forfeit) and resumes. Nothing is sent: camera,
// leave and forfeit go to this copy's host through rscmd_<name> loads.
//   (function (t) {
//     var M = <menu>;
//     if (!M || M.rsCb0 != undefined) return;
//     M.rsHost = t;
//     M.rsCb0 = M.MenuCallback;
//     M.MenuCallback = function (screenName) {
//       var M = <menu>, cmd;
//       switch (screenName) {
//         case "RS_CAM_BROADCAST": cmd = "cam0"; break;   // these three then resume
//         case "RS_CAM_PUCK": cmd = "cam1"; break;
//         case "RS_CAM_PLAYER": cmd = "cam2"; break;
//         case "RS_NEXT_PLAYER": run("next"); return;      // these two keep the menu
//         case "RS_PREV_PLAYER": run("prev"); return;
//         case "RS_SEAT_<i>": cmd = "seat<i>"; break;       // Join Match > a position
//         case "RS_JOIN_CANCEL": cmd = "seatx"; break;
//         case "RS_STOP_SPECTATING":
//           EA_ZONE.gStdPopup.showByObj({strID: "RS_STOP_SPECTATING",
//               message: "RS_STOP_SPECTATING_CONFIRM", isMessageLocalize: true, nButtons: 2,
//               defaultBtn: 1, btnLabel0: "Yes", btnLabel1: "No",
//               callbackFunction0: M.rsLeave, param0: null,
//               callbackFunction1: undefined, param1: undefined});
//           return;
//         case "RS_FORFEIT":
//           EA_ZONE.gStdPopup.showByObj({strID: "RS_FORFEIT",
//               message: ltxt("RS_FORFEIT_CONFIRM"), isMessageLocalize: true,
//               nButtons: 2, defaultBtn: 1, btnLabel0: "Yes", btnLabel1: "No",
//               callbackFunction0: M.rsForfeit, param0: null,
//               callbackFunction1: undefined, param1: undefined});
//           return;
//         default: return M.rsCb0(screenName);
//       }
//       run(cmd); return M.rsCb0("Resume");
//     };   // run(c): M.rsHost.createEmptyMovieClip("rsCmd", 16001).loadMovie(kCmdUrl + c + ".swf")
//     M.rsLeave = function () { var M = <menu>; run("leave"); M.rsCb0("Resume"); };
//     M.rsForfeit = function () { var M = <menu>; run("forfeit"); M.rsCb0("Resume"); };
//     M.rsHide = function () {   // a stock item: hidden while spectating, Resume kept
//       var o = this.rs0();
//       if (_global.rsSpec.on && o.name != "Resume") o.isHidden = true;
//       return o;
//     };
//     for (var i = 0; i < M.arrRootMenu.length; i++) {
//       var e = M.arrRootMenu[i];
//       if (e.cbDynamic != undefined) { e.rs0 = e.cbDynamic; e.cbDynamic = M.rsHide; }
//     }
//     M.rsCamItem = function () { ... name this.rsKey; Next/Previous hidden unless cam == 2 };
//     M.rsCamMenu = [{name: "", cbDynamic: M.rsCamItem, rsKey: k, rsMenu: M} for each k];
//     for each cb in [camera root, stop spectating, watchers] {
//       var e = {name: "", isHidden: true, cbDynamic: cb, rsMenu: M}, d = e.cbDynamic();
//       e.name = d.name; e.isHidden = d.isHidden; e.isDisabled = d.isDisabled;
//       e.subMenu = d.subMenu; e.screenID = d.screenID; e.MenuCallback = d.MenuCallback;
//       M.arrRootMenu.push(e);   // filled now, as the engine would (harmless: it refills them)
//     }
//     var e = {name: "", isHidden: true, cbDynamic: forfeit item (hidden unless rsSpec.ff), rsMenu: M};
//     (filled as above); the item goes just before the one named "Exit" (its name, or its
//     cbDynamic().name: names are filled in gMenuLoadedCb) by splice, or last.
//     done: _global.gMenuLoadedCb(<menu>);   // the stock frame's last step, moved here: its
//   })(this);                                // own call is repointed to a name nothing defines
#ifndef NHL_OFFLINE_ONLY
void ThreesPause(Script &a);
#endif
Bytes WithSpectatorMenu(const Bytes &original, const char *menu) {
  AptFile file(original);
  Require(file, {menu, "arrRootMenu", "MenuCallback", "cbDynamic", "Resume", "gMenuLoadedCb"}, menu);
  // The stock frame ends with _global.gMenuLoadedCb(menu), where the menu builds one row per item
  // visible then: an item added after it has no row (0.33.0's Forfeit took Exit's, and Exit
  // vanished; appended, it was selectable but never drawn; a second gMenuLoadedCb drew the rows but
  // left input on the old ones). So the stock call names nothing (rsNoMenuLoadedCb, a no-op) and
  // the block below makes it once its items are in.
  if (file.RepointPool(file.ScriptFrame(), "gMenuLoadedCb", "rsNoMenuLoadedCb") != 1)
    throw std::runtime_error(std::string(menu) + ": not one gMenuLoadedCb in the stock pool");
  const size_t at = file.Aligned();
  Script a(file, at);
  auto run = [&](unsigned reg_menu, unsigned reg_cmd) {  // load rscmd_<r[cmd]>
    a.S(kCmdUrl).Reg(reg_cmd).Op({K::kAdd}).S(".swf").Op({K::kAdd});
    LoadInto(a, "rsCmd", 16001, [&] { a.Reg(reg_menu).Mem("rsHost"); });
  };
  auto on = [&] { a.Reg(2).Mem("rsSpec").Mem("on"); };
  auto menu_callback = [&] { a.Reg(1).Mem("rsMenu").Mem("MenuCallback"); };
  RunOnce(a, true, 9, [&] {
    const unsigned done = a.Label(), loop = a.Label(), next = a.Label(), looped = a.Label();
    a.S(kMarker).Op({K::kPop});
    a.Var(menu).Set(4);
    a.Reg(4).Op({K::kNot});
    a.Branch(K::kIf, done);
    a.Reg(4).Mem("rsCb0").Op({K::kUndefined, K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    a.Reg(4).S("rsHost").Reg(3).Op({K::kSetMember});
    a.Reg(4).S("rsCb0").Reg(4).Mem("MenuCallback").Op({K::kSetMember});

    a.Reg(4).S("MenuCallback");
    {
      const size_t f = a.Begin({"screenName"}, 7);
      const unsigned resume = a.Label(), stay = a.Label(), stop = a.Label(), forfeit = a.Label();
      a.Var(menu).Set(4);
      std::vector<std::tuple<std::string, std::string, unsigned>> items = {
          {"RS_CAM_BROADCAST", "cam0", resume}, {"RS_CAM_PUCK", "cam1", resume},
          {"RS_CAM_PLAYER", "cam2", resume},    {"RS_CAM_CLASSIC", "cam3", resume}, {"RS_NEXT_PLAYER", "next", stay},
          {"RS_PREV_PLAYER", "prev", stay},     {"RS_JOIN_CANCEL", "seatx", resume}};
      for (int i = 0; i < 12; ++i)  // Join Match > a position: ask for it, then resume
        items.emplace_back("RS_SEAT_" + std::to_string(i), "seat" + std::to_string(i), resume);
      for (const auto &[name, cmd, target] : items) {
        a.S(cmd).Set(5);
        a.Reg(3).S(name).Op({K::kEquals});
        a.Branch(K::kIf, target);
      }
      a.Reg(3).S("RS_STOP_SPECTATING").Op({K::kEquals});
      a.Branch(K::kIf, stop);
      a.Reg(3).S(kForfeitItem).Op({K::kEquals});
      a.Branch(K::kIf, forfeit);
      a.Reg(3).Int(1).Reg(4).S("rsCb0").Op({K::kCallMethod, K::kReturn});
      a.Bind(resume);
      run(4, 5);
      a.S("Resume").Int(1).Reg(4).S("rsCb0").Op({K::kCallMethod, K::kReturn});
      a.Bind(stay);
      run(4, 5);
      a.Op({K::kUndefined, K::kReturn});
      a.Bind(stop);
      a.S("strID").S("RS_STOP_SPECTATING").S("message").S("RS_STOP_SPECTATING_CONFIRM");
      a.S("isMessageLocalize").Op({K::kTrue}).S("nButtons").Int(2).S("defaultBtn").Int(1);
      a.S("btnLabel0").S("Yes").S("btnLabel1").S("No");
      a.S("callbackFunction0").Reg(4).Mem("rsLeave").S("param0").Op({K::kNull});
      a.S("callbackFunction1").Op({K::kUndefined}).S("param1").Op({K::kUndefined});
      a.Int(11).Op({K::kInitObject}).Set(6);
      a.Reg(6).Int(1).Reg(2).Mem("EA_ZONE").Mem("gStdPopup").CallPop("showByObj");
      a.Op({K::kUndefined, K::kReturn});
      a.Bind(forfeit);
      // The text resolved here: the popup's own localizer does not see the RS_ keys the menus do
      // (it showed "RS_FORFEIT_CONFIRM"); a sentence it can't find it shows as written.
      a.S("strID").S("RS_FORFEIT").S("message");
      Ltxt(a, "RS_FORFEIT_CONFIRM");
      a.S("isMessageLocalize").Op({K::kTrue}).S("nButtons").Int(2).S("defaultBtn").Int(1);
      a.S("btnLabel0").S("Yes").S("btnLabel1").S("No");
      a.S("callbackFunction0").Reg(4).Mem("rsForfeit").S("param0").Op({K::kNull});
      a.S("callbackFunction1").Op({K::kUndefined}).S("param1").Op({K::kUndefined});
      a.Int(11).Op({K::kInitObject}).Set(6);
      a.Reg(6).Int(1).Reg(2).Mem("EA_ZONE").Mem("gStdPopup").CallPop("showByObj");
      a.Op({K::kUndefined, K::kReturn});
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(4).S("rsForfeit");
    {
      const size_t f = a.Begin({}, 6);
      a.Var(menu).Set(4);
      a.S("forfeit").Set(5);
      run(4, 5);
      a.S("Resume").Int(1).Reg(4).S("rsCb0").Op({K::kCallMethod, K::kPop});
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(4).S("rsLeave");
    {
      const size_t f = a.Begin({}, 6);
      a.Var(menu).Set(4);
      a.S("leave").Set(5);
      run(4, 5);
      a.S("Resume").Int(1).Reg(4).S("rsCb0").Op({K::kCallMethod, K::kPop});
      a.End(f);
    }
    a.Op({K::kSetMember});

    a.Reg(4).S("rsHide");
    {
      const size_t f = a.Begin({}, 4);
      const unsigned keep = a.Label();
      a.Int(0).Reg(1).S("rs0").Op({K::kCallMethod}).Set(3);
      on();
      a.Op({K::kNot});
      a.Branch(K::kIf, keep);
      a.Reg(3).Mem("name").S("Resume").Op({K::kEquals});
      a.Branch(K::kIf, keep);
      a.Reg(3).S("isHidden").Op({K::kTrue, K::kSetMember});
      a.Bind(keep);
      a.Reg(3).Op({K::kReturn});
      a.End(f);
    }
    a.Op({K::kSetMember});

    // Stock items: wrapped so they hide while spectating.
    a.Reg(4).Mem("arrRootMenu").Set(5);
    a.Int(0).Set(6);
    a.Bind(loop);
    a.Reg(6).Reg(5).Mem("length").Op({K::kLess, K::kNot});
    a.Branch(K::kIf, looped);
    a.Reg(5).Reg(6).Op({K::kGetMember}).Set(7);
    a.Reg(7).Mem("cbDynamic").Op({K::kUndefined, K::kEquals});
    a.Branch(K::kIf, next);
    a.Reg(7).S("rs0").Reg(7).Mem("cbDynamic").Op({K::kSetMember});
    a.Reg(7).S("cbDynamic").Reg(4).Mem("rsHide").Op({K::kSetMember});
    a.Bind(next);
    a.Reg(6).Op({K::kIncrement}).Set(6);
    a.Branch(K::kJump, loop);
    a.Bind(looped);

    // The Camera submenu's items.
    a.Reg(4).S("rsCamItem");
    {
      const size_t f = a.Begin({}, 5);
      const unsigned player = a.Label(), build = a.Label();
      a.Reg(1).Mem("rsKey").Set(3);
      a.Op({K::kFalse}).Set(4);
      a.Reg(3).S("RS_NEXT_PLAYER").Op({K::kEquals});
      a.Branch(K::kIf, player);
      a.Reg(3).S("RS_PREV_PLAYER").Op({K::kEquals});
      a.Branch(K::kIf, player);
      a.Branch(K::kJump, build);
      a.Bind(player);
      a.Reg(2).Mem("rsSpec").Mem("cam").Int(2).Op({K::kEquals, K::kNot}).Set(4);
      a.Bind(build);
      ReturnItem(a, [&] { a.Reg(3); }, [&] { a.Reg(4); }, [&] { a.Op({K::kFalse}); },
                 [&] { a.Op({K::kNull}); }, menu_callback);
      a.End(f);
    }
    a.Op({K::kSetMember});
    a.Int(0).S("Array").Op({K::kNewObject}).Set(8);
    for (const char *key :
         {"RS_CAM_BROADCAST", "RS_CAM_CLASSIC", "RS_CAM_PUCK", "RS_CAM_PLAYER", "RS_NEXT_PLAYER", "RS_PREV_PLAYER"}) {
      a.S("name").S("").S("cbDynamic").Reg(4).Mem("rsCamItem").S("rsKey").S(key);
      a.S("rsMenu").Reg(4).Int(4).Op({K::kInitObject}).Int(1).Reg(8).CallPop("push");
    }
    a.Reg(4).S("rsCamMenu").Reg(8).Op({K::kSetMember});

    // Join Match's items, one a position, shown while it is open:
    //   M.rsSeatItem = function () {
    //     return {name: this.rsKey, isHidden: !_global.rsSpec[this.rsVar], ...};
    //   };
    //   M.rsSeatMenu = [{name: "", cbDynamic: M.rsSeatItem, rsKey: "RS_SEAT_" + i,
    //                    rsVar: "s" + i, rsMenu: M} for i in 0..11];
    a.Reg(4).S("rsSeatItem");
    {
      const size_t f = a.Begin({}, 5);
      a.Reg(1).Mem("rsKey").Set(3);
      a.Reg(2).Mem("rsSpec").Reg(1).Mem("rsVar").Op({K::kGetMember, K::kNot}).Set(4);
      ReturnItem(a, [&] { a.Reg(3); }, [&] { a.Reg(4); }, [&] { a.Op({K::kFalse}); },
                 [&] { a.Op({K::kNull}); }, menu_callback);
      a.End(f);
    }
    a.Op({K::kSetMember});
    a.Int(0).S("Array").Op({K::kNewObject}).Set(8);
    for (int i = 0; i < 12; ++i) {
      a.S("name").S("").S("cbDynamic").Reg(4).Mem("rsSeatItem").S("rsKey").S("RS_SEAT_" + std::to_string(i));
      a.S("rsVar").S("s" + std::to_string(i));
      a.S("rsMenu").Reg(4).Int(5).Op({K::kInitObject}).Int(1).Reg(8).CallPop("push");
    }
    a.Reg(4).S("rsSeatMenu").Reg(8).Op({K::kSetMember});


    // The new root items: Camera, Join Match (the open positions; rsSpec.jm),
    // Cancel Join (rsSpec.jc), Stop Spectating, N Watching. The engine copies each item's
    // cbDynamic result onto the item in gMenuLoadedCb: when the stock frame still made that call
    // before this block, an item pushed bare stayed blank, not hidden and without a MenuCallback
    // (selecting it hung the game). Each item still gets its own cbDynamic result copied on here,
    // as the engine does (RefreshMenuItemByIndex); the call now comes after (see `done`).
    auto push_root = [&](auto body, unsigned registers) {
      a.S("name").S("").S("isHidden").Op({K::kTrue}).S("cbDynamic");
      const size_t f = a.Begin({}, registers);
      body();
      a.End(f);
      a.S("rsMenu").Reg(4).Int(4).Op({K::kInitObject}).Set(7);
      a.Int(0).Reg(7).S("cbDynamic").Op({K::kCallMethod}).Set(8);
      for (const char *field : {"name", "isHidden", "isDisabled", "subMenu", "screenID", "MenuCallback"})
        a.Reg(7).S(field).Reg(8).Mem(field).Op({K::kSetMember});
      a.Reg(7).Int(1).Reg(5).CallPop("push");
    };
    push_root([&] {
      ReturnItem(a, [&] { a.S("RS_CAMERA"); }, [&] { on(); a.Op({K::kNot}); },
                 [&] { a.Op({K::kFalse}); }, [&] { a.Reg(1).Mem("rsMenu").Mem("rsCamMenu"); },
                 menu_callback);
    }, 3);
    push_root([&] {
      ReturnItem(a, [&] { a.S("RS_JOIN_MATCH"); }, [&] { a.Reg(2).Mem("rsSpec").Mem("jm").Op({K::kNot}); },
                 [&] { a.Op({K::kFalse}); }, [&] { a.Reg(1).Mem("rsMenu").Mem("rsSeatMenu"); },
                 menu_callback);
    }, 3);
    push_root([&] {
      ReturnItem(a, [&] { a.S("RS_JOIN_CANCEL"); }, [&] { a.Reg(2).Mem("rsSpec").Mem("jc").Op({K::kNot}); },
                 [&] { a.Op({K::kFalse}); }, [&] { a.Op({K::kNull}); }, menu_callback);
    }, 3);
    push_root([&] {
      ReturnItem(a, [&] { a.S("RS_STOP_SPECTATING"); }, [&] { on(); a.Op({K::kNot}); },
                 [&] { a.Op({K::kFalse}); }, [&] { a.Op({K::kNull}); }, menu_callback);
    }, 3);
    push_root([&] {
      const unsigned build = a.Label();
      a.Reg(2).Mem("rsSpec").Mem("watchers").Op({K::kToNumber}).Set(3);
      a.Op({K::kTrue}).Set(4);
      on();
      a.Branch(K::kIf, build);
      a.Reg(3).Int(0).Op({K::kGreater, K::kNot}).Set(4);
      a.Bind(build);
      ReturnItem(
          a,
          [&] {
            a.Reg(3).Int(1).Op({K::kInitArray});
            Ltxt(a, "RS_N_WATCHING");
            a.Int(2).Reg(2).Mem("gEaso").S("formatString").Op({K::kCallMethod});
          },
          [&] { a.Reg(4); }, [&] { a.Op({K::kTrue}); }, [&] { a.Op({K::kNull}); }, menu_callback);
    }, 5);

    // Forfeit, just above Exit (the host sets rsSpec.ff only for a player who may forfeit now).
    {
      a.S("name").S("").S("isHidden").Op({K::kTrue}).S("cbDynamic");
      const size_t f = a.Begin({}, 3);
      ReturnItem(a, [&] { a.S(kForfeitItem); }, [&] { a.Reg(2).Mem("rsSpec").Mem("ff").Op({K::kNot}); },
                 [&] { a.Op({K::kFalse}); }, [&] { a.Op({K::kNull}); }, menu_callback);
      a.End(f);
      a.S("rsMenu").Reg(4).Int(4).Op({K::kInitObject}).Set(7);
      a.Int(0).Reg(7).S("cbDynamic").Op({K::kCallMethod}).Set(8);
      for (const char *field : {"name", "isHidden", "isDisabled", "subMenu", "screenID", "MenuCallback"})
        a.Reg(7).S(field).Reg(8).Mem(field).Op({K::kSetMember});
      const unsigned find = a.Label(), found = a.Label(), last = a.Label(), placed = a.Label(), skip = a.Label();
      a.Int(0).Set(6);
      a.Bind(find);
      a.Reg(6).Reg(5).Mem("length").Op({K::kLess, K::kNot});
      a.Branch(K::kIf, last);
      // A stock item's name, or its cbDynamic's: the engine fills names in gMenuLoadedCb, after this.
      a.Reg(5).Reg(6).Op({K::kGetMember}).Set(8);
      a.Reg(8).Mem("name").S("Exit").Op({K::kEquals});
      a.Branch(K::kIf, found);
      a.Reg(8).Mem("cbDynamic").Op({K::kUndefined, K::kEquals});
      a.Branch(K::kIf, skip);
      a.Int(0).Reg(8).S("cbDynamic").Op({K::kCallMethod}).Mem("name").S("Exit").Op({K::kEquals});
      a.Branch(K::kIf, found);
      a.Bind(skip);
      a.Reg(6).Op({K::kIncrement}).Set(6);
      a.Branch(K::kJump, find);
      a.Bind(found);
      a.Reg(7).Int(0).Reg(6).Int(3).Reg(5).CallPop("splice");  // arrRootMenu.splice(i, 0, item)
      a.Branch(K::kJump, placed);
      a.Bind(last);
      a.Reg(7).Int(1).Reg(5).CallPop("push");
      a.Bind(placed);
    }
#ifndef NHL_OFFLINE_ONLY
    if (std::string_view(menu) == "objOfflinePauseMenu") ThreesPause(a);
#endif
    a.Bind(done);
    // The stock frame's own last step, moved here (see RepointPool above): the menu builds its
    // rows now, with the items added above. Also when the block skipped (no menu, or patched).
    a.Var(menu).Int(1).Reg(2).CallPop("gMenuLoadedCb");
  });
  return FinishScript(file, at, a);
}

// The online zone's main movie, loaded while the online menus run: the website's Watch
// button (contract C9 RequestSpectate) shows the game's own wait popup while the join is
// pending, and its own message popup if it fails.
//   (function (t) {
//     _global.rsZoneClip = t;
//     if (_global.rsZoneTimer != undefined) return;
//     _global.rsStuck = 0;
//     _global.rsZoneTimer = setInterval(function () {
//       _level0.createEmptyMovieClip("rsLoad", 16002).loadMovie(kStateUrl);
//       var st = _global.rsSpec, pop = _global.EA_ZONE.gStdPopup;
//       if (st.go) {       // joined a match in progress: to its loading screen, once
//         if (!_global.rsGoDone) {
//           _global.rsGoDone = true;
//           online.custom.CustomizationProxy.GetCustomization("online.custom.NPlayerInterface")
//               .StartGame();   // what position lock calls when the match starts
//         }
//       } else _global.rsGoDone = false;
//       if (st.pending) {
//         if (!_global.rsWaitShown) {
//           pop.showByObj({strID: "RS_SPECTATE_WAIT", message: "Joining game session...",
//                          isMessageLocalize: false, nButtons: 0});
//           _global.rsWaitShown = true;
//         }
//       } else if (_global.rsWaitShown) {
//         pop.deletePopup("RS_SPECTATE_WAIT"); _global.rsWaitShown = false;
//       }
//       if (st.failed)
//         pop.showByObj({strID: "RS_SPECTATE_FAILED", message: "The game session could not be joined. It may have ended.",
//                        isMessageLocalize: false, nButtons: 1, defaultBtn: 0,
//                        btnLabel0: "OSDK_OK", callbackFunction0: undefined});
//       var m = _global.gEaso.gInviteModule;
//       if (m.criticalSectionExists("ScreenTransitionManager")) {
//         if (++_global.rsStuck < 3) return;
//         m.removeCriticalSection("ScreenTransitionManager");   // goes on with the waiting invite
//       }
//       _global.rsStuck = 0;
//     }, 1000);
//   })(this);
// The two messages are plain text, not keys: a game folder without the current text pack showed
// the key itself (RS_JOINING_SPECTATE) to a joiner.
// The last part: a screen that animates in holds accepted invites back (an InviteModule critical section) until the
// animation ends, half a second. A match left meanwhile takes the screen away, the animation never ends, and every later
// Spectate, Join and friend's invite waited for it for good (run ha6 2026-12-24). NHL_TEST_STUCK_MENU=1 (rigs) leaves one so after each match.
Bytes WithWatchRequests(const Bytes &original) {
  AptFile file(original);
  Require(file, {"EA_ZONE", "gStdPopup", "showByObj", "deletePopup"}, "online zone");
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, true, 4, [&] {
    const unsigned done = a.Label();
    a.S(kMarker).Op({K::kPop});
    a.Reg(2).S("rsZoneClip").Reg(3).Op({K::kSetMember});
    a.Reg(2).Mem("rsZoneTimer").Op({K::kUndefined, K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    a.Reg(2).S("rsStuck").Int(0).Op({K::kSetMember});
    a.Reg(2).S("rsZoneTimer").Int(1000);
    {
      const size_t f = a.Begin({}, 6);
      const unsigned idle = a.Label(), check = a.Label(), out = a.Label();
      const unsigned not_go = a.Label(), go_done = a.Label();
      a.S(kStateUrl);
      // Into _level0, which outlives the zone's own clip (gone in a game's setup screens).
      LoadInto(a, "rsLoad", 16002, [&] { a.Var("_level0"); });
      a.Reg(2).Mem("rsSpec").Set(3);
      a.Reg(2).Mem("EA_ZONE").Mem("gStdPopup").Set(4);
      a.Reg(3).Mem("go").Op({K::kNot});
      a.Branch(K::kIf, not_go);
      a.Reg(2).Mem("rsGoDone");
      a.Branch(K::kIf, go_done);
      a.Reg(2).S("rsGoDone").Op({K::kTrue, K::kSetMember});
      a.Int(0);  // StartGame's argument count, under the strategy
      a.S("online.custom.NPlayerInterface").Int(1);
      a.Var("online").Mem("custom").Mem("CustomizationProxy").S("GetCustomization").Op({K::kCallMethod});
      a.CallPop("StartGame");
      a.Branch(K::kJump, go_done);
      a.Bind(not_go);
      if (const char* v = std::getenv("NHL_TEST_STUCK_MENU"); v && *v == '1') {
        const unsigned never = a.Label();
        a.Reg(2).Mem("rsGoDone").Op({K::kNot});
        a.Branch(K::kIf, never);
        a.S("rig").S("ScreenTransitionManager").Int(2).Reg(2).Mem("gEaso").Mem("gInviteModule").CallPop("addCriticalSection");
        a.Bind(never);
      }
      a.Reg(2).S("rsGoDone").Op({K::kFalse, K::kSetMember});
      a.Bind(go_done);
      a.Reg(3).Mem("pending").Op({K::kNot});
      a.Branch(K::kIf, idle);
      a.Reg(2).Mem("rsWaitShown");
      a.Branch(K::kIf, check);
      a.S("strID").S("RS_SPECTATE_WAIT").S("message").S("Joining game session...");
      a.S("isMessageLocalize").Op({K::kFalse}).S("nButtons").Int(0).Int(4).Op({K::kInitObject});
      a.Int(1).Reg(4).CallPop("showByObj");
      a.Reg(2).S("rsWaitShown").Op({K::kTrue, K::kSetMember});
      a.Branch(K::kJump, check);
      a.Bind(idle);
      a.Reg(2).Mem("rsWaitShown").Op({K::kNot});
      a.Branch(K::kIf, check);
      a.S("RS_SPECTATE_WAIT").Int(1).Reg(4).CallPop("deletePopup");
      a.Reg(2).S("rsWaitShown").Op({K::kFalse, K::kSetMember});
      a.Bind(check);
      a.Reg(3).Mem("failed").Op({K::kNot});
      a.Branch(K::kIf, out);
      a.S("strID").S("RS_SPECTATE_FAILED").S("message").S("The game session could not be joined. It may have ended.");
      a.S("isMessageLocalize").Op({K::kFalse}).S("nButtons").Int(1).S("defaultBtn").Int(0);
      a.S("btnLabel0").S("OSDK_OK").S("callbackFunction0").Op({K::kUndefined});
      a.Int(7).Op({K::kInitObject}).Int(1).Reg(4).CallPop("showByObj");
      a.Bind(out);
      const unsigned clear = a.Label(), settled = a.Label();
      a.Reg(2).Mem("gEaso").Mem("gInviteModule").Set(5);
      a.S("ScreenTransitionManager").Int(1).Reg(5).S("criticalSectionExists").Op({K::kCallMethod, K::kNot});
      a.Branch(K::kIf, clear);
      a.Reg(2).S("rsStuck").Reg(2).Mem("rsStuck").Op({K::kIncrement, K::kSetMember});
      a.Reg(2).Mem("rsStuck").Int(3).Op({K::kLess});
      a.Branch(K::kIf, settled);
      a.S("ScreenTransitionManager").Int(1).Reg(5).CallPop("removeCriticalSection");
      a.Bind(clear);
      a.Reg(2).S("rsStuck").Int(0).Op({K::kSetMember});
      a.Bind(settled);
      a.End(f);
    }
    a.Int(2).CallFn("setInterval").Op({K::kSetMember});
    a.Bind(done);
  });
  return FinishScript(file, at, a);
}

// rsstate.big: a movie whose one action is
//   _global.rsSpec = {on, catching, watchers, cam, pending, failed, go, nid, notice};
// or, with no state, an inert movie (the command files). Built on a small menu movie
// (`base`, whose own frame items it drops) so it has the 1:7 format the scripts use.
// Every state gives the same size (the values are 4-byte pushes): the device reports the
// file on disk's size to the guest.
Bytes StateMovie(const Bytes &base, const SpectateState *state) {
  AptFile file(base);
  const size_t at = file.Aligned();
  Script a(file, at);
  if (state) {
    a.Op({K::kGlobal}).S("rsSpec");
    a.S("on").Long(state->on).S("leave").Long(state->leave).S("catching").Long(state->catching);
    a.S("watchers").Long(state->watchers).S("cam").Long(state->camera);
    a.S("pending").Long(state->pending).S("failed").Long(state->failed).S("go").Long(state->go);
    // Joining the match: s0..s11 the open positions, seat and sst (fixed-width values, so
    // every state's movie stays the size of the file on disk).
    for (int i = 0; i < 12; ++i) a.S("s" + std::to_string(i)).Long(state->open[i]);
    a.S("seat").Long(state->seat).S("sst").Long(state->seat_state);
    a.S("jm").Long(state->join_menu).S("jc").Long(state->join_cancel);
    a.S("lg").Long(state->legend).S("la").Long(state->legend_arg);
    a.S("lt").Long(state->legend_team).S("lh").Long(state->legend_humans);
    // The text is a fixed-size record, NUL-padded (Apt reads up to the first NUL), so the
    // movie keeps its size.
    std::string notice = state->notice.size() < kNoticeBytes ? state->notice
                                                              : state->notice.substr(0, kNoticeBytes - 4) + "...";
    notice.resize(kNoticeBytes, '\0');
    a.S("nid").Long(state->notice_id).S("notice").S(notice);
    a.S("ff").Long(state->forfeit);
    a.Int(8 + 20 + 2 + 1).Op({K::kInitObject, K::kSetMember});
  }
  file.AddAction(0, at, a.Build(), true);
  return file.Finish();
}
