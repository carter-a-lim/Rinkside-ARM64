// An ordinary transparent subview of SDL's Metal window. AppKit and SDL text
// input stay on the main thread. Network traffic stays off it.
#import <AppKit/AppKit.h>
#include "online/client/match/private_roster.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <map>
#include <vector>
#include "shared/app/macos/social.h"
#include "offline/franchise/live_start.h"
#include "shared/performance/perf_mode.h"
#include "shared/renderer/core/nhl_settings.h"
#include "shared/renderer/core/nhl_keyboard.h"
#include "online/client/network/online.h"
#include "online/client/lobby/lobby_pictures.h"
#include "online/client/match/scorer_banner.h"
#include "online/client/profile/level_card.h"
#include "online/client/spectating/spectate_ui.h"
#include "online/client/match/attention.h"

namespace nhl::attention {
void Request(const char*) {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (!NSApp.active) [NSApp requestUserAttention:NSInformationalRequest];
  });
}
}
#include "online/client/profile/account.h"
#include "online/client/social/chat.h"
#include "online/client/social/voice.h"
#include "online/client/social/chat_filter.h"
#include "online/client/social/friends_invites.h"

namespace nhl::account { std::string LobbySummary(); }

namespace {
using namespace nhl;
using namespace nhl::online;
using chat::Room;
enum class Panel { None, Friends, Invite, Chat, Lobbies, Performance };
enum class Action { None, Accept, Back, Up, Down, Left, Right, Prev, Next, Refresh, Send, Erase, Space, Chat, Friends, Lobbies };
struct Event {
  SDL_Keycode key = 0;
  SDL_Scancode shortcut = SDL_SCANCODE_UNKNOWN;
  std::string text;
  SDL_JoystickID pad = 0;
  int button = -1;
  bool down = false;
};
std::atomic_bool captured{false};
std::atomic<bool> talkHeld{false};
std::mutex input_mutex;
std::vector<Event> events;

// The SDK pumps SDL from more than one context. Copy transient text before
// the event goes away and never call AppKit, SDL or the guest from a watch.
bool Watch(void*, SDL_Event* e) {
  Event item;
  switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
      item.pad = e->gdevice.which;
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      item.pad = e->gbutton.which;
      item.button = e->gbutton.button;
      item.down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      talkHeld.store(false);
      return true;
    case SDL_EVENT_KEY_UP:
      if (e->key.key == SDLK_V) talkHeld.store(false);
      return true;
    case SDL_EVENT_KEY_DOWN:
      if (e->key.key == SDLK_V && !e->key.repeat)
        talkHeld.store(!captured.load() && !(e->key.mod & SDL_KMOD_GUI));
      if (e->key.repeat && e->key.key != SDLK_BACKSPACE && e->key.key != SDLK_UP && e->key.key != SDLK_DOWN) return true;
      item.key = e->key.key;
      if (!e->key.repeat && !(e->key.mod & (SDL_KMOD_GUI | SDL_KMOD_ALT)))
        item.shortcut = e->key.scancode;
      if (e->key.mod & SDL_KMOD_GUI) {
        if (item.key == SDLK_I) item.key = SDLK_F5;
        else if (item.key == SDLK_COMMA) item.key = SDLK_F1;
        else if (item.key == SDLK_V) item.key = SDLK_PASTE;
        else return true;
      }
      break;
    case SDL_EVENT_TEXT_INPUT:
      if (!captured.load()) return true;
      item.text = e->text.text;
      break;
    default: return true;
  }
  std::lock_guard lock(input_mutex);
  if (events.size() < 128) events.push_back(std::move(item));
  return true;
}

NSString* Text(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }
NSColor* Color(unsigned rgb, CGFloat alpha = 1) {
  return [NSColor colorWithSRGBRed:(rgb >> 16)/255. green:((rgb >> 8)&255)/255.
                              blue:(rgb&255)/255. alpha:alpha];
}
void Fill(NSRect r, unsigned color, CGFloat alpha = 1, CGFloat radius = 5) {
  [Color(color, alpha) setFill];
  [[NSBezierPath bezierPathWithRoundedRect:r xRadius:radius yRadius:radius] fill];
}
constexpr unsigned white = 0xf4f9ff, ice = 0x61ddff, muted = 0xb0c6dc, dark = 0x071323;
void Label(NSString* text, NSRect r, CGFloat size, unsigned color = white,
           NSFontWeight weight = NSFontWeightMedium, NSTextAlignment align = NSTextAlignmentLeft,
           NSLineBreakMode wrap = NSLineBreakByTruncatingTail) {
  NSMutableParagraphStyle* style = [NSMutableParagraphStyle new];
  style.lineBreakMode = wrap;
  style.alignment = align;
  NSFont* font = [NSFont systemFontOfSize:size weight:weight];
  r.origin.y += (r.size.height - font.ascender + font.descender) / 2;
  [text drawInRect:r withAttributes:@{NSFontAttributeName:font, NSForegroundColorAttributeName:Color(color),
                                       NSParagraphStyleAttributeName:style}];
}
// The guest has already moved each name to leave a gap for its picture.
// Map the title's 720p coordinates into Metal's aspect-fit viewport.
void DrawLobbyPictures(const std::vector<lobby_pictures::Label>& labels, CGFloat w, CGFloat h) {
  const CGFloat scale = std::min(w / 1280, h / 720);
  const CGFloat left = (w - 1280 * scale) / 2, top = (h - 720 * scale) / 2;
  constexpr int side = lobby_pictures::kPicturePixels;
  for (const auto& item : labels) {
    const CGFloat d = item.size * scale, cy = top + item.y * scale;
    const NSRect box = NSMakeRect(left + item.x * scale, cy - d / 2, d, d);
    [NSGraphicsContext saveGraphicsState];
    auto context = NSGraphicsContext.currentContext.CGContext;
    CGContextSetAlpha(context, item.alpha);
    CGContextBeginTransparencyLayer(context, nullptr);
    if (item.verified) {
      const CGFloat badge = item.badge_size * scale;
      const NSRect mark = NSMakeRect(left + item.badge_x * scale, cy - badge / 2, badge, badge);
      Fill(mark, ice, 1, badge / 2);
      Label(@"✓", mark, badge * .76, dark, NSFontWeightHeavy, NSTextAlignmentCenter);
    }
    [[NSBezierPath bezierPathWithOvalInRect:box] addClip];
    Fill(box, dark, 1, 0);
    if (item.picture && item.picture->rgba.size() == side * side * 4) {
      NSBitmapImageRep* image = [[NSBitmapImageRep alloc]
          initWithBitmapDataPlanes:nullptr pixelsWide:side pixelsHigh:side bitsPerSample:8 samplesPerPixel:4
          hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
          bytesPerRow:side * 4 bitsPerPixel:32];
      if (image.bitmapData) {
        std::copy(item.picture->rgba.begin(), item.picture->rgba.end(), image.bitmapData);
        [image drawInRect:box fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
                 fraction:1 respectFlipped:YES hints:nil];
      }
    } else {
      NSString* name = Text(item.name);
      if (name.length)
        Label([name substringWithRange:[name rangeOfComposedCharacterSequenceAtIndex:0]], box, d * .68,
              white, NSFontWeightBold, NSTextAlignmentCenter);
    }
    CGContextEndTransparencyLayer(context);
    [NSGraphicsContext restoreGraphicsState];
  }
}
constexpr int rows = 7;
struct Effect { NSString* __unsafe_unretained label; uint32_t mask; };
constexpr Effect effects[] = {
    {@"Post-processing", perf::kHidePostFx}, {@"Ice reflections", perf::kHideIceReflection},
    {@"Glass reflections", perf::kHideGlassReflection}, {@"Shadows", perf::kHideShadows},
    {@"Coaches", perf::kHideCoaches}, {@"Camera flashes", perf::kHideCrowdFlashes},
    {@"Skate spray and particles", perf::kHideParticles},
    {@"Four officials", perf::kHideExtraOfficials},
};
constexpr int goalCardRow = 1 + int(std::size(effects));
constexpr int voiceRow = goalCardRow + 1;
constexpr int resetRow = voiceRow + 1;

constexpr char keys[] = "QWERTYUIOPASDFGHJKL!ZXCVBNM.,?1234567890";
constexpr int columns = 10;
struct Hit { NSRect rect; Action action; int index; };
struct Gamepad {
  uint32_t buttons = 0;
  int dx = 0, dy = 0;
  Uint64 repeat = 0;
};
bool Down(uint32_t bits, int b) { return (bits & (1u << b)) != 0; }
}

@interface RSSocialView : NSView {
 @public
  SDL_Window* gameWindow;
  Panel panel;
  Room room;
  std::vector<InviteFriend> friends;
  bool loaded, session, league, padKeys, hideChat, waitRelease;
  std::string sender, invitation, draft, rosterStatus;
  int selected, first, letter, scroll, frameRate;
  bool socialEnabled, showGoals, joining;
  Uint64 nextCards, goalUntil, lastGoal;
  std::optional<scorer_banner::Banner> goal;
  std::optional<level_card::Card> level;
  spectate_ui::JoinCard join;
  std::vector<lobby_pictures::Label> pictures;
  nhl::live::Card liveStart;
  Uint64 nextPerformanceRefresh;
  Uint64 nextRefresh, nextLobby, lastRevision, nextToast;
  std::vector<Hit> hits;
  std::map<SDL_JoystickID, Gamepad> pads;
}
@property(copy) NSString* lobby;
@property BOOL refreshing;
- (void)tick;
- (void)act:(Action)action;
@end

@implementation RSSocialView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (CGFloat)scale { return std::max(0.5, std::min(self.bounds.size.width/850., self.bounds.size.height/504.)); }
- (NSView*)hitTest:(NSPoint)p {
  NSPoint q = [self convertPoint:p fromView:self.superview];
  for (const auto& hit : hits)
    if (NSPointInRect(NSMakePoint(q.x/self.scale,q.y/self.scale), hit.rect)) return self;
  return nil;
}
- (void)mouseDown:(NSEvent*)e {
  NSPoint q = [self convertPoint:e.locationInWindow fromView:nil];
  for (auto hit : hits) {
    if (!NSPointInRect(NSMakePoint(q.x/self.scale,q.y/self.scale), hit.rect)) continue;
    if (hit.index >= 0) {
      if (panel == Panel::Friends || panel == Panel::Performance) selected = hit.index;
      if (panel == Panel::Chat) letter = hit.index;
    }
    [self act:hit.action];
    return;
  }
}
- (void)scrollWheel:(NSEvent*)e { [self act:e.scrollingDeltaY > 0 ? Action::Up : Action::Down]; }
- (void)show:(Panel)mode {
  if (panel == mode) return;
  if (panel == Panel::Chat) {
    SDL_StopTextInput(gameWindow);
    draft.clear();
    padKeys = false;
  }
  if (panel == Panel::Friends && mode != Panel::Invite) CloseInvitePicker();
  panel = mode;
  hits.clear();
  selected = first = scroll = 0;
  nextRefresh = 0;
  if (mode == Panel::Chat) SDL_StartTextInput(gameWindow);
  if (mode != Panel::None) {
    int count = 0;
    auto* ids = SDL_GetGamepads(&count);
    for (int i = 0; i < count; ++i) pads.try_emplace(ids[i]);
    SDL_free(ids);
  }
  if (mode == Panel::Lobbies) nextLobby = 0;
  if (mode == Panel::None) waitRelease = true;
  captured = true;
  self.needsDisplay = YES;
  if (std::getenv("NHL_VPAD_STDIN")) std::fprintf(stderr,"[social] panel=%d\n", int(panel));
}
- (void)append:(NSString*)value {
  if (panel != Panel::Chat) return;
  std::string addition = value.precomposedStringWithCanonicalMapping.UTF8String ?: "";
  for (char& c : addition) if ((unsigned char)c < 32) c = ' ';
  draft += chat::Sanitize(addition, chat::kMaxLength - draft.size());
  self.needsDisplay = YES;
}
- (void)act:(Action)action {
  if (action == Action::None) return;
  self.needsDisplay = YES;
  if (panel == Panel::Invite) {
    if (action != Action::Accept && action != Action::Back) return;
    std::string from, what;
    if (PendingInvite(&from, &what) && from == sender && what == invitation)
      AnswerInvite(action == Action::Accept && !league);
    [self show:Panel::None];
    return;
  }
  if (action == Action::Back) { [self show:Panel::None]; return; }
  if (panel == Panel::Performance) {
    if (action == Action::Up || action == Action::Down) {
      selected = (selected + (action == Action::Up ? resetRow : 1)) % (resetRow + 1);
      return;
    }
    if (action != Action::Left && action != Action::Right && action != Action::Accept) return;
    if (selected == resetRow) {
      if (action != Action::Accept) return;
      perf::SetCrowdMode(perf::kCrowdFull);
      perf::SetHidden(perf::GetHidden() & perf::kHideExtraOfficials);
      SaveCrowdMode(perf::kCrowdFull);
      SavePerfHide(0);
    } else if (selected == 0) {
      const int mode = (perf::GetCrowdMode() + (action == Action::Left ? 2 : 1)) % 3;
      perf::SetCrowdMode(mode);
      SaveCrowdMode(mode);
    } else if (selected == voiceRow) {
      const int current = !voice::Enabled() ? 0 : voice::GetMode() == voice::Mode::kPushToTalk ? 1 : 2;
      const int next = (current + (action == Action::Left ? 2 : 1)) % 3;
      if (next) voice::SetMode(next == 1 ? voice::Mode::kPushToTalk : voice::Mode::kOpenMic);
      voice::SetEnabled(next != 0);
    } else if (selected == goalCardRow) {
      showGoals = action == Action::Left ? false : action == Action::Right ? true : !showGoals;
      SaveGoalCards(showGoals);
      if (!showGoals) goal.reset();
    } else {
      const auto bit = effects[selected - 1].mask;
      const auto current = perf::GetHidden();
      const auto next = action == Action::Left ? current | bit :
                        action == Action::Right ? current & ~bit : current ^ bit;
      if (next != current) {
        perf::SetHidden(next);
        if (bit == perf::kHideExtraOfficials)
          SaveFourOfficials(!(next & bit));
        else
          SavePerfHide(next & ~perf::kHideExtraOfficials);
      }
    }
    return;
  }
  if (!socialEnabled) return;
  if (action == Action::Friends && online::Enabled() && !chat::InMatch()) {
    if (panel == Panel::Friends) [self show:Panel::None];
    else { OpenInvites(); [self show:Panel::Friends]; }
    return;
  }
  if (action == Action::Lobbies && account::Available() && !chat::InMatch()) {
    [self show:panel == Panel::Lobbies ? Panel::None : Panel::Lobbies];
    return;
  }
  if (action == Action::Chat && room != Room::kNone) {
    [self show:panel == Panel::Chat ? Panel::None : Panel::Chat];
    return;
  }
  int step = action == Action::Up ? -1 : action == Action::Down ? 1 :
             action == Action::Prev ? -rows : action == Action::Next ? rows : 0;
  if (panel == Panel::Lobbies) {
    scroll = std::clamp(scroll + step, 0, std::max(0, int([self.lobby componentsSeparatedByString:@"\n"].count) - 12));
  } else if (panel == Panel::Friends) {
    if (action == Action::Refresh) {
      CloseInvitePicker();
      OpenInvites();
      friends.clear();
      loaded = false;
      nextRefresh = 0;
      return;
    }
    if (friends.empty()) return;
    selected = std::clamp(selected + step, 0, int(friends.size()) - 1);
    first = std::clamp(first, std::max(0, selected - rows + 1), selected);
    auto& f = friends[selected];
    if (action == Action::Accept && f.online && f.invite != 1 && f.invite != 2 && HasInviteSession()) {
      InviteToGame(f.xuid);
      f.invite = 1;
    }
  } else if (panel == Panel::Chat) {
    if (action == Action::Next || action == Action::Prev) {
      if (chat::GameOpen() && chat::GlobalOpen()) {
        room = room == Room::kGame ? Room::kGlobal : Room::kGame;
        chat::Select(room);
        draft.clear();
        scroll = 0;
      }
      return;
    }
    if (action == Action::Send) {
      if (draft.empty()) { [self show:Panel::None]; return; }
      if (room != chat::CurrentRoom() || !chat::CanSend()) return;
      chat::Post(draft,room);
      draft.clear();
      scroll = 0;
    } else if (action == Action::Erase && !draft.empty()) {
      size_t start = draft.size() - 1;
      while (start && (draft[start] & 0xc0) == 0x80) --start;
      draft.resize(start);
    } else if (action == Action::Space) [self append:@" "];
    else if (action == Action::Accept) {
      if (padKeys) [self append:[NSString stringWithFormat:@"%c",keys[letter]]];
      padKeys = true;
    } else if (padKeys) {
      int across = action == Action::Left ? -1 : action == Action::Right ? 1 : 0;
      letter = ((letter/columns + step + 4)%4)*columns + (letter%columns + across + columns)%columns;
    } else scroll = std::clamp(scroll - step, 0, std::max(0, int(chat::Recent(room,100).size()) - 1));
  }
}
- (void)key:(SDL_Keycode)key {
  if (key == SDLK_F7 && voice::Enabled()) {
    voice::SetMicMuted(!voice::MicMuted());
    chat::PostMatchNotice("Voice", voice::MicMuted() ? "Microphone muted" : "Microphone unmuted");
    self.needsDisplay = YES;
    return;
  }
  if (key == SDLK_F6) { hideChat = !hideChat; self.needsDisplay = YES; return; }
  if (panel == Panel::Invite && chat::InMatch()) {
    if (key == SDLK_F3) [self act:Action::Accept];
    if (key == SDLK_F4) [self act:Action::Back];
    return;
  }
  switch (key) {
    case SDLK_F1:
      if (panel == Panel::None || panel == Panel::Performance) [self show:panel == Panel::Performance ? Panel::None : Panel::Performance];
      break;
    case SDLK_F5: [self act:Action::Friends]; break;
    case SDLK_LEFT: case SDLK_RIGHT:
      if (panel == Panel::Performance) [self act:key == SDLK_LEFT ? Action::Left : Action::Right];
      break;
    case SDLK_F2: [self act:Action::Lobbies]; break;
    case SDLK_ESCAPE: [self act:Action::Back]; break;
    case SDLK_RETURN: case SDLK_KP_ENTER:
      if (panel != Panel::None) [self act:panel == Panel::Chat ? Action::Send : Action::Accept];
      break;
    case SDLK_BACKSPACE: [self act:Action::Erase]; break;
    case SDLK_TAB: case SDLK_PAGEDOWN: [self act:Action::Next]; break;
    case SDLK_PAGEUP: [self act:Action::Prev]; break;
    case SDLK_UP: case SDLK_DOWN:
      padKeys = false;
      [self act:key == SDLK_UP ? Action::Up : Action::Down]; break;
    case SDLK_PASTE:
      if (panel == Panel::Chat) [self append:[NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] ?: @""];
      break;
    case SDLK_R: if (panel == Panel::Friends) [self act:Action::Refresh]; break;
  }
}
- (void)press:(int)b viewHeld:(BOOL)held {
  if (held && b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER && (panel == Panel::None || panel == Panel::Performance)) {
    [self show:panel == Panel::Performance ? Panel::None : Panel::Performance];
    return;
  }
  if (panel == Panel::None) {
    if (!socialEnabled) return;
    if (b == SDL_GAMEPAD_BUTTON_RIGHT_STICK) NoteInviteButton();
    if ((b == SDL_GAMEPAD_BUTTON_LEFT_STICK && LeftStickInvites()) || (held && b == SDL_GAMEPAD_BUTTON_NORTH))
      [self act:Action::Friends];
    if (held && b == SDL_GAMEPAD_BUTTON_WEST) {
      padKeys = true;
      [self act:Action::Chat];
    }
    return;
  }
  if (panel == Panel::Invite && chat::InMatch()) return;
  switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: [self act:Action::Accept]; break;
    case SDL_GAMEPAD_BUTTON_EAST: [self act:Action::Back]; break;
    case SDL_GAMEPAD_BUTTON_WEST: [self act:panel == Panel::Friends ? Action::Refresh : Action::Erase]; break;
    case SDL_GAMEPAD_BUTTON_NORTH: [self act:Action::Space]; break;
    case SDL_GAMEPAD_BUTTON_START: [self act:Action::Send]; break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: [self act:Action::Prev]; break;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: [self act:Action::Next]; break;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: [self act:Action::Up]; break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: [self act:Action::Down]; break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: [self act:Action::Left]; break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: [self act:Action::Right]; break;
  }
}
- (void)tick {
  const bool hadLiveStart = !liveStart.title.empty();
  liveStart = nhl::live::Current();
  if (hadLiveStart || !liveStart.title.empty()) self.needsDisplay = YES;
  const auto now = SDL_GetTicks();
  const bool playing = socialEnabled && chat::InMatch();
  // Read the shared Windows/Mac presentation state without guest work on the AppKit thread.
  if (now >= nextCards) {
    auto status = custom::Status();
    if (rosterStatus != status) { rosterStatus = status; self.needsDisplay = YES; }
    const bool visible = goal || level || joining || !pictures.empty();
    if (socialEnabled && !playing) pictures = lobby_pictures::Current();
    else pictures.clear();
    if (auto latest = scorer_banner::Latest()) {
      if (lastGoal != latest->serial) {
        lastGoal = latest->serial;
        goalUntil = showGoals ? now + 6350 : 0;
      }
      if (showGoals && now < goalUntil) goal = std::move(latest);
    }
    if (now >= goalUntil) goal.reset();
    level = level_card::Current();
    join = {};
    joining = socialEnabled && spectate_ui::JoinCardNow(&join);
    if (visible || goal || level || joining || !pictures.empty()) self.needsDisplay = YES;
    nextCards = now + (goal ? 16 : pictures.empty() ? 100 : 33);
  }
  const auto current = socialEnabled ? chat::CurrentRoom() : Room::kNone;
  if (current != room) {
    room = current;
    draft.clear();
    scroll = 0;
    if (panel == Panel::Chat && room == Room::kNone) [self show:Panel::None];
    self.needsDisplay = YES;
  }
  if (socialEnabled && now >= nextRefresh) {
    nextRefresh = now + 100;
    std::string from, what;
    bool isLeague = false;
    if (online::Enabled() && PendingInvite(&from, &what, &isLeague)) {
      if (panel != Panel::Invite || sender != from || invitation != what) {
        sender = from;
        invitation = what;
        league = isLeague;
        [self show:Panel::Invite];
        waitRelease = !playing;
      }
      self.needsDisplay = YES;
    } else if (panel == Panel::Invite) [self show:Panel::None];
    if (playing && (panel == Panel::Friends || panel == Panel::Lobbies)) [self show:Panel::None];
    if (!playing && panel == Panel::None && InvitePickerOpen()) [self show:Panel::Friends];
    if (panel == Panel::Friends) {
      if (!InvitePickerOpen()) [self show:Panel::None];
      loaded = InvitePickerFriends(&friends);
      session = HasInviteSession();
      selected = std::min(selected, std::max(0, int(friends.size()) - 1));
      first = std::min(first, selected);
      self.needsDisplay = YES;
    }
    if (panel == Panel::Lobbies && !self.refreshing && now >= nextLobby) {
      self.refreshing = YES;
      nextLobby = now + 5000;
      dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0), ^{
        NSString* summary = Text(account::LobbySummary());
        dispatch_async(dispatch_get_main_queue(), ^{
          self.lobby = summary;
          self.refreshing = NO;
          self.needsDisplay = YES;
        });
      });
    }
    if (lastRevision != chat::Revision()) {
      lastRevision = chat::Revision();
      nextToast = now + 8500;
      self.needsDisplay = YES;
    }
    if (nextToast && now >= nextToast) { nextToast = 0; self.needsDisplay = YES; }
  }
  std::vector<Event> pending;
  { std::lock_guard lock(input_mutex); events.swap(pending); }
  const bool focused = self.window.isKeyWindow || std::getenv("NHL_VPAD_STDIN");
  for (auto& e : pending) {
    if (e.pad) {
      auto& pad = pads[e.pad];
      if (e.button < 0 || e.button >= 32) continue;
      if (e.down) pad.buttons |= 1u << e.button;
      else pad.buttons &= ~(1u << e.button);
      if (!focused || !e.down || waitRelease) continue;
      bool held = Down(pad.buttons, SDL_GAMEPAD_BUTTON_BACK);
      if (auto* controller = SDL_GetGamepadFromID(e.pad))
        held |= SDL_GetGamepadButton(controller, SDL_GAMEPAD_BUTTON_BACK);
      [self press:e.button viewHeld:held];
    } else if (focused && !waitRelease) {
      // Match SDL scancodes on the UI thread, just like the gameplay bindings.
      if (panel == Panel::None && socialEnabled && room != Room::kNone &&
          !menu_kbm::editing_keys && e.shortcut != SDL_SCANCODE_UNKNOWN &&
          match_keys::ChatPressed(menu_kbm::MatchKeysActive(), false, [&](ImGuiKey key) {
            if (key == ImGuiKey_KeypadEnter) return e.shortcut == SDL_SCANCODE_KP_ENTER;
            return e.shortcut == match_keys::VirtualKey(key);
          })) {
        [self act:Action::Chat];
        continue;
      }
      if (e.key) [self key:e.key];
      if (!e.text.empty() && panel == Panel::Chat) { padKeys = false; [self append:Text(e.text)]; }
    }
  }
  // No navigation or release polling during normal play.
  if (panel == Panel::None && !waitRelease && !captured.load()) return;
  bool held = false;
  for (auto it = pads.begin(); it != pads.end();) {
    auto* controller = SDL_GetGamepadFromID(it->first);
    if (!controller) { it = pads.erase(it); continue; }
    auto& pad = (it++)->second;
    held |= pad.buttons != 0;
    auto axis = [&](SDL_GamepadAxis a) {
      int n = SDL_GetGamepadAxis(controller,a);
      return (n > 18500) - (n < -18500);
    };
    int x = axis(SDL_GAMEPAD_AXIS_LEFTX), y = axis(SDL_GAMEPAD_AXIS_LEFTY);
    bool changed = x != pad.dx || y != pad.dy;
    pad.dx = x; pad.dy = y;
    if (focused && !waitRelease && panel != Panel::None && panel != Panel::Invite &&
        (x || y) && (changed || now >= pad.repeat)) {
      [self act:y ? (y < 0 ? Action::Up : Action::Down) : (x < 0 ? Action::Left : Action::Right)];
      pad.repeat = now + (changed ? 360 : 110);
    }
  }
  const bool* kb = SDL_GetKeyboardState(nullptr);
  if (!held && !kb[SDL_SCANCODE_RETURN] && !kb[SDL_SCANCODE_ESCAPE] && !kb[SDL_SCANCODE_KP_ENTER])
    waitRelease = false;
  captured = waitRelease || (panel != Panel::None && !(panel == Panel::Invite && playing));
}
- (void)drawRect:(NSRect)rect {
  hits.clear();
  const CGFloat s = self.scale, w = self.bounds.size.width/s, h = self.bounds.size.height/s;
  NSAffineTransform* transform = [NSAffineTransform transform];
  [transform scaleBy:s];
  [transform concat];
  auto card = [](NSRect box, NSString* title) {
    Fill(box,dark,0.965,8);
    Fill(NSMakeRect(box.origin.x,box.origin.y,box.size.width,3),ice,1,1);
    Label(title,NSMakeRect(box.origin.x+18,box.origin.y+5,box.size.width-36,38),18,white,NSFontWeightHeavy);
  };
  auto button = [&](NSRect box, NSString* title, Action action, bool primary = false) {
    Fill(box,primary ? ice : 0x213b55);
    Label(title,box,15,primary ? dark : white,NSFontWeightBold,NSTextAlignmentCenter);
    hits.push_back({box,action,-1});
  };
  if (!pictures.empty()) DrawLobbyPictures(pictures, w, h);
  if (!rosterStatus.empty()) {
    Fill(NSMakeRect((w-600)/2,4,600,32),dark,0.96,5);
    Label(Text(rosterStatus),NSMakeRect((w-600)/2,4,600,32),15,white,NSFontWeightBold,NSTextAlignmentCenter);
  }
  if (panel == Panel::None && joining) {
    if (join.cover) Fill(NSMakeRect(0,0,w,h),dark,1,0);
    const auto& c = join.chooser;
    const CGFloat x = (w-510)/2, y = (h-320)/2;
    card(NSMakeRect(x,y,510,320),Text(join.title));
    if (c.on) {
      static NSString* positions[] = {@"G",@"LD",@"RD",@"LW",@"C",@"RW"};
      for (int column = 0; column < 2; ++column) {
        const CGFloat left = x+14+245*column;
        Label(Text(column ? c.home : c.away),NSMakeRect(left,y+40,235,29),16,ice,NSFontWeightBold);
        for (int row = 0; row < 6; ++row) {
          const int i = (1-column)*6+row;
          const CGFloat top = y+70+row*33;
          const bool pick = i == c.pick;
          Fill(NSMakeRect(left,top,235,30),pick ? ice : 0x15314b);
          Label(positions[row],NSMakeRect(left+9,top,38,30),14,pick ? dark : ice,NSFontWeightBold);
          Label(c.open[i] ? @"Open" : c.names[i].empty() ? @"CPU" : Text(c.names[i]),
                NSMakeRect(left+49,top,178,30),14,pick ? dark : white);
        }
      }
      Label(@"A   Join      B   Cancel",NSMakeRect(x+18,y+275,470,30),14,muted);
    } else {
      CGFloat top = y+52;
      for (const auto& line : join.lines) {
        Label(Text(line),NSMakeRect(x+18,top,474,30),16);
        if ((top += 32) > y+285) break;
      }
    }
  } else if (panel == Panel::None && level) {
    const CGFloat x = (w-360)/2, y = h-160;
    card(NSMakeRect(x,y,360,112),Text(level->gamertag));
    if (level->after) {
      const auto& line = *level->after;
      Label([NSString stringWithFormat:@"LEVEL %d    ·    %lld XP",line.level,line.xp],
            NSMakeRect(x+18,y+40,325,26),16,ice,NSFontWeightBold);
      Fill(NSMakeRect(x+18,y+79,324,7),0x28465f);
      if (line.level_next > 0) Fill(NSMakeRect(x+18,y+79,324*std::clamp(double(line.level_xp)/line.level_next,0.,1.),7),ice);
    } else {
      Label(level->gave_up ? @"Results unavailable" : @"Waiting for match results…",NSMakeRect(x+18,y+46,320,42),15,muted);
    }
  } else if (panel == Panel::None && goal && !goal->off_scorer) {
    const auto& b = *goal;
    const auto at = scorer_banner::PlayerScreen(b.player);
    const CGFloat x = std::clamp(at ? (1.+at->x)*w/2-145 : (w-290)/2, 12., std::max(12.,w-302));
    const CGFloat y = std::clamp(at ? (1.-at->y)*h/2-116 : h-132, 12., std::max(12.,h-106));
    card(NSMakeRect(x,y,290,92),Text(b.gamertag));
    Label([NSString stringWithFormat:@"GOAL  ·  %d",b.goals_this_game],NSMakeRect(x+18,y+42,140,20),14,ice,NSFontWeightBold);
    if (b.level > 0) Label([NSString stringWithFormat:@"LVL  %d",b.level],NSMakeRect(x+175,y+42,96,20),14,ice,NSFontWeightBold,NSTextAlignmentRight);
    if (b.goals >= 0 && b.assists >= 0) Label([NSString stringWithFormat:@"%d G     %d A     %d PTS     %d GP",
         b.goals,b.assists,b.points,b.games],NSMakeRect(x+18,y+62,255,23),13,muted);
  }
  if (panel == Panel::None && !liveStart.title.empty()) {
    const bool busy = liveStart.progress >= 0;
    const CGFloat width = std::min<CGFloat>(w-24, busy ? 540 : 454);
    const CGFloat x = busy ? (w-width)/2 : w-width-12, y = busy ? (h-144)/2 : 6;
    if (busy) Fill(NSMakeRect(0,0,w,h),dark,.94,0);
    card(NSMakeRect(x,y,width,busy ? 144 : 60),Text(liveStart.title));
    Label(Text(liveStart.detail),NSMakeRect(x+18,y+(busy ? 36 : 30),width-36,26),14,ice,NSFontWeightMedium);
    if (busy) {
      Fill(NSMakeRect(x+18,y+86,width-36,6),0x213b55);
      Fill(NSMakeRect(x+18,y+86,(width-36)*liveStart.progress/100,6),ice);
      Label(@"Official AHL statistics provided by the American Hockey League / HockeyTech",
            NSMakeRect(x+18,y+103,width-36,24),11,white);
    }
  }
  if (panel == Panel::Performance) {
    constexpr CGFloat footer = 79 + 38 * resetRow, height = footer + 75;
    const CGFloat x = 22, y = (h - height) / 2, width = 396;
    card(NSMakeRect(x,y,width,height), @"PERFORMANCE");
    Label(frameRate ? [NSString stringWithFormat:@"%d FPS",frameRate] : @"— FPS",
          NSMakeRect(x+260,y+5,116,38),17,ice,NSFontWeightBold,NSTextAlignmentRight);
    NSString* thermal = @"Normal";
    switch (NSProcessInfo.processInfo.thermalState) {
      case NSProcessInfoThermalStateFair: thermal = @"Fair"; break;
      case NSProcessInfoThermalStateSerious: thermal = @"Serious"; break;
      case NSProcessInfoThermalStateCritical: thermal = @"Critical"; break;
      default: break;
    }
    Label([@"Thermal state  ·  " stringByAppendingString:thermal],NSMakeRect(x+18,y+40,197,22),14,muted);
    Label(@"Play continues",NSMakeRect(x+220,y+40,156,22),14,muted,NSFontWeightMedium,NSTextAlignmentRight);
    const auto hidden = perf::GetHidden();
    NSArray* crowds = @[@"Full", @"Empty seats", @"Off"];
    for (int i=0; i<resetRow; ++i) {
      const CGFloat top = y + 72 + i*38;
      const NSRect line = NSMakeRect(x+10,top,width-20,35);
      const bool active = i == selected;
      Fill(line,active ? 0x184161 : 0x10253b);
      if (active) Fill(NSMakeRect(x+10,top+5,3,25),ice,1,1);
      Label(i == voiceRow ? @"Voice chat  ·  F7 mute" : i == goalCardRow ? @"Goal cards" : i ? effects[i-1].label : @"Crowd",NSMakeRect(x+21,top,217,35),15,white,
            active ? NSFontWeightBold : NSFontWeightMedium);
      if (!i) {
        Label(crowds[perf::GetCrowdMode()],NSMakeRect(x+238,top,119,35),15,ice,NSFontWeightSemibold,NSTextAlignmentCenter);
        Label(@"‹",NSMakeRect(x+217,top,22,34),23,ice,NSFontWeightBold,NSTextAlignmentCenter);
        Label(@"›",NSMakeRect(x+356,top,22,34),23,ice,NSFontWeightBold,NSTextAlignmentCenter);
        hits.push_back({NSMakeRect(x+207,top,36,35),Action::Left,i});
      } else {
        if (i == voiceRow) {
          NSString* mode = !voice::Enabled() ? @"Off" : voice::MicMuted() ? @"Muted" :
              voice::GetMode() == voice::Mode::kPushToTalk ? @"Hold V" : @"Open mic";
          Label(mode,NSMakeRect(x+238,top,130,35),15,ice,NSFontWeightSemibold,NSTextAlignmentRight);
          hits.push_back({line,Action::Accept,i});
          continue;
        }
        const bool on = i == goalCardRow ? showGoals : !(hidden & effects[i-1].mask);
        Label(on ? @"On" : @"Off",NSMakeRect(x+277,top,49,35),14,on ? ice : muted,NSFontWeightSemibold,NSTextAlignmentRight);
        Fill(NSMakeRect(x+336,top+8,36,19),on ? ice : 0x496076,1,10);
        Fill(NSMakeRect(x+(on ? 355 : 339),top+11,13,13),on ? dark : white,1,7);
      }
      hits.push_back({line,Action::Accept,i});
    }
    NSRect reset = NSMakeRect(x+10,y+footer,246,36);
    Fill(reset,selected == resetRow ? ice : 0x213b55);
    Label(@"Restore full quality",reset,15,selected == resetRow ? dark : white,NSFontWeightBold,NSTextAlignmentCenter);
    hits.push_back({reset,Action::Accept,resetRow});
    button(NSMakeRect(x+264,y+footer,122,36),@"Done",Action::Back);
    Label(@"↑ ↓  Select      ← →  Adjust      A  Toggle      B / Esc  Close",
          NSMakeRect(x+12,y+footer+40,width-24,30),13,muted,NSFontWeightMedium,NSTextAlignmentCenter);
  } else if (panel == Panel::Invite) {
    bool playing = chat::InMatch();
    CGFloat x = playing ? w-398 : (w-458)/2, y = playing ? 16 : (h-162)/2;
    CGFloat width = playing ? 380 : 458;
    card(NSMakeRect(x,y,width,playing ? 116 : 162),league ? @"LEAGUE INVITATION" : @"GAME INVITATION");
    Label(Text(sender),NSMakeRect(x+18,y+40,width-36,28),20,ice,NSFontWeightBold);
    Label(invitation.empty() ? @"Invited you to play" : [@"Invited you to " stringByAppendingString:Text(invitation)],
          NSMakeRect(x+18,y+67,width-36,22),15);
    if (playing) Label(league ? @"F4   Dismiss" : @"F3   Accept       F4   Decline",NSMakeRect(x+18,y+89,width-36,23),13,muted);
    else if (league) button(NSMakeRect(x+18,y+108,width-36,36),@"B   Dismiss",Action::Back);
    else {
      button(NSMakeRect(x+18,y+108,205,36),@"A   Accept",Action::Accept,true);
      button(NSMakeRect(x+235,y+108,205,36),@"B   Decline",Action::Back);
    }
  } else if (panel == Panel::Friends || panel == Panel::Lobbies) {
    CGFloat x = (w-500)/2, y = (h-404)/2;
    bool lobby = panel == Panel::Lobbies;
    card(NSMakeRect(x,y,500,404),lobby ? @"LIVE LOBBIES" : @"INVITE FRIENDS");
    if (lobby) {
      NSArray* lines = [(self.lobby ?: @"Loading…") componentsSeparatedByString:@"\n"];
      for (int i=0; i<12 && i+scroll < lines.count; ++i)
        Label(lines[scroll+i],NSMakeRect(x+18,y+44+i*25,460,24),16);
    } else {
      Label(!loaded ? @"Loading friends…" : friends.empty() ? @"Add friends in the RinkSide launcher." :
            session ? @"Choose an online friend to invite." : @"Create a game session to send invites.",
            NSMakeRect(x+18,y+40,465,28),15,muted);
      for (int i=first; i<int(friends.size()) && i<first+rows; ++i) {
        const auto& f = friends[i];
        NSRect row = NSMakeRect(x+14,y+76+(i-first)*38,472,35);
        bool active = i == selected;
        Fill(row,active ? ice : 0x132942,1,3);
        Fill(NSMakeRect(x+28,row.origin.y+13,9,9),f.online ? 0x23bc8a : 0x8295a7,1,5);
        Label(Text(f.name),NSMakeRect(x+46,row.origin.y,260,35),16,active ? dark : white,NSFontWeightBold);
        NSString* state = !f.online ? @"Offline" : f.invite == 1 ? @"Sending…" : f.invite == 2 ? @"Delivered" :
            f.invite == 3 ? @"Unavailable" : f.invite == 4 ? @"Retry" : session ? @"A   Invite" : @"Online";
        Label(state,NSMakeRect(x+304,row.origin.y,168,35),15,active ? dark : muted,NSFontWeightSemibold,NSTextAlignmentRight);
        hits.push_back({row,Action::Accept,i});
      }
      button(NSMakeRect(x+16,y+353,120,34),@"X   Refresh",Action::Refresh);
      if (friends.size() > rows)
        Label([NSString stringWithFormat:@"LB / RB    %d of %zu",selected+1,friends.size()],NSMakeRect(x+154,y+353,204,34),14,muted);
    }
    button(NSMakeRect(x+370,y+353,114,34),@"B   Back",Action::Back);
  } else if (panel == Panel::Chat || (!hideChat && nextToast && room != Room::kNone)) {
    const bool open = panel == Panel::Chat;
    const int count = open ? 6 : 3;
    auto messages = chat::Recent(open ? room : Room::kNone,count+scroll);
    CGFloat x = 18, y = h-36-(padKeys && open ? 412 : 262);
    if (open) {
      card(NSMakeRect(x,y,500,padKeys ? 412 : 262),@"CHAT");
      bool both = chat::GameOpen() && chat::GlobalOpen();
      if (chat::GameOpen()) button(NSMakeRect(x+100,y+10,96,28),@"GAME",room == Room::kGame ? Action::None : Action::Next,room == Room::kGame);
      if (chat::GlobalOpen()) button(NSMakeRect(x+(both ? 204 : 100),y+10,96,28),@"GLOBAL",room == Room::kGlobal ? Action::None : Action::Next,room == Room::kGlobal);
      button(NSMakeRect(x+400,y+10,86,28),@"B   Close",Action::Back);
      NSRect input = NSMakeRect(x+14,y+198,382,35);
      Fill(input,0x18314b);
      NSString* preview = draft.empty() ? @"Type a message…" : [Text(draft) stringByAppendingString:@"▏"];
      Label(preview,NSInsetRect(input,9,0),16,draft.empty() ? muted : white,
            NSFontWeightMedium,NSTextAlignmentLeft,NSLineBreakByTruncatingHead);
      button(NSMakeRect(x+403,y+198,83,35),@"Send",Action::Send,true);
      Label(padKeys ? @"A  Type     X  Delete     Y  Space     Menu  Send     LB / RB  Room" :
            both ? @"Enter  Send       Tab  Switch room       ↑ ↓  History       Esc  Close" :
                   @"Enter  Send       ↑ ↓  History       Esc  Close       A  Keyboard",
            NSMakeRect(x+15,y+233,476,27),13,muted);
      if (padKeys) {
        for (int i=0; i<40; ++i) {
          NSRect cell = NSMakeRect(x+14+(i%columns)*47.5,y+265+(i/columns)*34,44,31);
          Fill(cell,i==letter ? ice : 0x1a344d);
          Label([NSString stringWithFormat:@"%c",keys[i]],cell,16,i==letter ? dark : white,NSFontWeightBold,NSTextAlignmentCenter);
          hits.push_back({cell,Action::Accept,i});
        }
      }
    }
    CGFloat bottom = open ? y+192 : h-102;
    // Measure the actual font. Even a 96-byte line with no spaces must fit.
    NSMutableParagraphStyle* style = [NSMutableParagraphStyle new];
    style.lineBreakMode = NSLineBreakByCharWrapping;
    NSDictionary* attributes = @{NSFontAttributeName:[NSFont systemFontOfSize:15 weight:NSFontWeightMedium],
                                  NSForegroundColorAttributeName:Color(white), NSParagraphStyleAttributeName:style};
    auto now = std::chrono::steady_clock::now();
    for (int i=int(messages.size())-1-scroll; i>=0; --i) {
      auto& m = messages[i];
      if (!open && now-m.at > std::chrono::seconds(8)) continue;
      NSString* message = Text(m.text);
      CGFloat height = ceil([message boundingRectWithSize:NSMakeSize(324,CGFLOAT_MAX)
          options:NSStringDrawingUsesLineFragmentOrigin attributes:attributes].size.height) + 6;
      if (open && bottom-height < y+46) break;
      bottom -= height;
      if (!open) Fill(NSMakeRect(x,bottom,500,height-1),dark,0.91,3);
      NSString* prefix = open ? @"" : m.room == Room::kGlobal ? @"[G] " : @"[M] ";
      NSString* who = [prefix stringByAppendingString:Text(m.from)];
      Label(who,NSMakeRect(x+14,bottom,144,24),14,m.mine ? 0x8bebb5 : ice,NSFontWeightBold);
      [message drawInRect:NSMakeRect(x+164,bottom+3,324,height-3) withAttributes:attributes];
    }
  }
}
@end

namespace nhl::social {
bool PushToTalkHeld() { return talkHeld.load() && !captured.load(); }
bool Capturing() { return captured.load(); }
void Tick(int fps) {
  static RSSocialView* overlay;
  @autoreleasepool {
    if (!overlay.window) {
      SDL_Window* window = SDL_GetKeyboardFocus();
      if (!window) {
        int count = 0;
        SDL_Window** windows = SDL_GetWindows(&count);
        for (int i=0; i<count; ++i)
          if (!(SDL_GetWindowFlags(windows[i]) & SDL_WINDOW_HIDDEN)) { window = windows[i]; break; }
        SDL_free(windows);
      }
      if (!window) return;
      auto props = SDL_GetWindowProperties(window);
      NSWindow* native = (__bridge NSWindow*)SDL_GetPointerProperty(props,SDL_PROP_WINDOW_COCOA_WINDOW_POINTER,nullptr);
      if (!native.contentView) return;
      if (!overlay) SDL_AddEventWatch(Watch,nullptr);
      overlay = [[RSSocialView alloc] initWithFrame:native.contentView.bounds];
      overlay->gameWindow = window;
      overlay->showGoals = LoadGoalCards();
      // Offline loopback has no network pump to start the shared mixer.
      if (std::getenv("NHL_VOICE_LOOPBACK") && voice::Enabled()) (void)voice::GetStatus();
      scorer_banner::Enabled();
      overlay.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      overlay.wantsLayer = YES;
      [native.contentView addSubview:overlay positioned:NSWindowAbove relativeTo:nil];
    }
    overlay->socialEnabled = online::Enabled() || std::getenv("NHL_CHAT_ECHO");
    overlay->frameRate = fps;
    if (overlay->panel == Panel::Performance && SDL_GetTicks() >= overlay->nextPerformanceRefresh) {
      overlay->nextPerformanceRefresh = SDL_GetTicks() + 1000;
      overlay.needsDisplay = YES;
    }
    [overlay tick];
  }
}
}  // namespace nhl::social
