// iOS app shell hooks: replaces shared/app/ios/social_stub.cpp.
// - nhl::social::Tick drives the touch overlay and the RinkSide panel.
// - nhl::social::Capturing() blocks game input while the panel is open
//   (netplay_imports.inc zeroes the pad state when it returns true).
// - AVAudioSession .playback so audio plays with the silent switch on.
// - Backgrounding releases every touch and queues a START tap so the player
//   returns to the pause menu; foregrounding reactivates audio.
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

#include "shared/app/macos/social.h"
#include "shared/app/ios/touch_overlay.h"
#include "online/client/match/attention.h"

namespace {

bool g_observers_installed = false;

void ActivateAudio() {
  NSError* error = nil;
  AVAudioSession* session = AVAudioSession.sharedInstance;
  [session setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeDefault options:0
                 error:&error];
  [session setActive:YES error:&error];
}

void DeactivateAudio() {
  NSError* error = nil;
  [AVAudioSession.sharedInstance setActive:NO
                               withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation
                                     error:&error];
}

void InstallObservers() {
  if (g_observers_installed) return;
  g_observers_installed = true;
  NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
  [nc addObserverForName:UIApplicationWillResignActiveNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification* note) {
                (void)note;
                nhl::ios::SetOverlayAppActive(false);
                DeactivateAudio();
              }];
  [nc addObserverForName:UIApplicationDidBecomeActiveNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification* note) {
                (void)note;
                ActivateAudio();
                nhl::ios::SetOverlayAppActive(true);
              }];
  [nc addObserverForName:UIApplicationDidEnterBackgroundNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification* note) {
                (void)note;
                nhl::ios::SetOverlayAppActive(false);
                DeactivateAudio();
              }];
  [nc addObserverForName:UIApplicationWillEnterForegroundNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification* note) {
                (void)note;
                ActivateAudio();
              }];
}

}  // namespace

namespace nhl::social {

void Tick(int fps) {
  if (!g_observers_installed) {
    InstallObservers();
    ActivateAudio();
  }
  nhl::ios::TickOverlay(fps);
}

bool Capturing() { return nhl::ios::OverlayPanelOpen(); }

bool PushToTalkHeld() { return false; }

}  // namespace nhl::social

namespace nhl::attention {

void Request(const char*) {}

}  // namespace nhl::attention
