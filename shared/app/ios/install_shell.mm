// iOS app shell: the pre-game install flow. The game data (about 24 GB) is
// installed from a raw .iso or an extracted game folder picked in Files, or
// copied into the app's Documents folder (UIFileSharingEnabled).
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <QuartzCore/QuartzCore.h>

#include <dispatch/dispatch.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "nhl_builder.h"
#include "shared/app/ios/install_shell.h"

namespace {

constexpr unsigned long long kNeededBytes = 24ULL << 30;
NSString* const kBookmarkKey = @"rinkside.install.bookmark";
NSString* const kBookmarkFolderKey = @"rinkside.install.bookmark.folder";
NSString* const kBookmarkNameKey = @"rinkside.install.bookmark.name";

constexpr uint32_t kDark = 0x071323;
constexpr uint32_t kIce = 0x61DDFF;
constexpr uint32_t kMuted = 0xB0C6DC;
constexpr uint32_t kRed = 0xFF5A5A;

UIColor* Color(uint32_t rgb, CGFloat alpha = 1.0) {
  return [UIColor colorWithRed:((rgb >> 16) & 255) / 255.0
                         green:((rgb >> 8) & 255) / 255.0
                          blue:(rgb & 255) / 255.0
                         alpha:alpha];
}

NSString* AppSupportRoot() {
  NSURL* base = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory
                                                     inDomains:NSUserDomainMask].firstObject;
  if (!base) return nil;
  return [base.path stringByAppendingPathComponent:@"RinkSide"];
}

NSString* InstallRoot() {
  NSString* root = AppSupportRoot();
  return root ? [root stringByAppendingPathComponent:@"NHL Legacy"] : nil;
}

NSString* GameRoot() {
  NSString* root = InstallRoot();
  return root ? [root stringByAppendingPathComponent:@"game"] : nil;
}

NSString* ProfileRoot() {
  NSString* root = AppSupportRoot();
  return root ? [root stringByAppendingPathComponent:@"Profile"] : nil;
}

bool GameInstalled() {
  NSFileManager* fm = NSFileManager.defaultManager;
  NSString* root = InstallRoot();
  if (!root) return false;
  if ([fm fileExistsAtPath:[root stringByAppendingPathComponent:@".nhl-legacy-install.incomplete"]]) {
    return false;
  }
  for (NSString* rel in @[
         @"game/default.xex", @"game/boot.big", @"game/cache.big", @"game/_compiled/db/nhlng.db"
       ]) {
    if (![fm fileExistsAtPath:[root stringByAppendingPathComponent:rel]]) return false;
  }
  return true;
}

void SetEnvIfUnset(const char* key, const std::string& value) {
  setenv(key, value.c_str(), 0);
}

// The Mac launcher's environment defaults and command-line settings
// (launcher/macos/main.swift:388-425). iOS has no argv, so the settings go in
// as REX_<SCOPE>_<NAME> environment variables, which SettingsRegistry applies
// at the environment layer before the title launches.
void ApplyGameEnvironment() {
  NSString* gameRoot = GameRoot();
  NSString* profileRoot = ProfileRoot();
  if (!gameRoot || !profileRoot) return;
  NSFileManager* fm = NSFileManager.defaultManager;
  [fm createDirectoryAtPath:profileRoot withIntermediateDirectories:YES attributes:nil error:nil];
  const std::string game = gameRoot.UTF8String;
  const std::string profile = profileRoot.UTF8String;

  SetEnvIfUnset("RINKSIDE_SETTINGS_ROOT", profile);
  NSString* officials = [NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"officials"];
  if ([fm fileExistsAtPath:officials]) {
    SetEnvIfUnset("NHL_OFFICIALS_STRIDES", officials.UTF8String);
  }
  SetEnvIfUnset("SDL_AUDIO_DEVICE_SAMPLE_FRAMES", "256");
  SetEnvIfUnset("XE_METAL_UPSCALING", "system");
  SetEnvIfUnset("RINKSIDE_METAL_SHADER_DIR", game + "/_compiled/shaders");
  SetEnvIfUnset("REX_UI_VIDEO_MODE_REFRESH_RATE", "120");
  SetEnvIfUnset("XE_METAL_RESOLVE_COMMIT_MIN_DRAWS", "96");
  SetEnvIfUnset("XE_METAL_RESOLVE_WATCH_SCOPE", "range");
  SetEnvIfUnset("XE_METAL_DEFER_RESOLVE_READBACK", "1");
  SetEnvIfUnset("XE_METAL_ENCODE_SPINS", "512");
  SetEnvIfUnset("XE_METAL_ENCODE_PUBLISH_BYTES", "4096");
  SetEnvIfUnset("XE_METAL_ARCHIVE_SAVE_INTERVAL_S", "30");

  SetEnvIfUnset("REX_APP_ROOT", profile);
  SetEnvIfUnset("REX_APP_CACHE_ROOT", profile + "/cache");
  SetEnvIfUnset("REX_APP_USER_ROOT", profile + "/user");
  SetEnvIfUnset("REX_TITLE_GAME_ROOT", game);
  SetEnvIfUnset("REX_GPU_DRIVER", "metal");
  SetEnvIfUnset("REX_GPU_VSYNC", "true");
  SetEnvIfUnset("REX_APU_MAX_QUEUED_FRAMES", "32");
  SetEnvIfUnset("REX_RUNTIME_TITLE_MEMORY_MB", "0");
  SetEnvIfUnset("REX_RUNTIME_PROTECT_ZERO", "false");
  SetEnvIfUnset("REX_GPU_XENOS_ALLOW_INVALID_FETCH_CONSTANTS", "true");
  SetEnvIfUnset("REX_GPU_XENOS_EXECUTE_UNCLIPPED_DRAW_VS_ON_CPU", "true");
  SetEnvIfUnset("REX_GPU_METAL_GPU_ALLOW_INVALID_FETCH_CONSTANTS", "true");
  SetEnvIfUnset("REX_UI_TITLE", "RinkSide");
  SetEnvIfUnset("REX_UI_FULLSCREEN", "true");
  SetEnvIfUnset("REX_UI_FULLSCREEN_EXCLUSIVE", "false");
  SetEnvIfUnset("REX_UI_WINDOW_WIDTH", "640");
  SetEnvIfUnset("REX_UI_WINDOW_HEIGHT", "360");
  SetEnvIfUnset("REX_UI_VIDEO_MODE_WIDTH", "640");
  SetEnvIfUnset("REX_UI_VIDEO_MODE_HEIGHT", "480");
  // Diagnostics: KEY=VALUE lines in <Profile>/diag.env override the defaults
  // above (and any SDK switch read with getenv), so a device run can turn on
  // timing and A/B switches without rebuilding the app.
  NSString* diag = [profileRoot stringByAppendingPathComponent:@"diag.env"];
  NSString* text = [NSString stringWithContentsOfFile:diag
                                             encoding:NSUTF8StringEncoding
                                                error:nil];
  NSCharacterSet* ws = NSCharacterSet.whitespaceCharacterSet;
  for (NSString* line in [text componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
    NSString* trimmed = [line stringByTrimmingCharactersInSet:ws];
    if (trimmed.length == 0 || [trimmed hasPrefix:@"#"]) continue;
    NSRange eq = [trimmed rangeOfString:@"="];
    if (eq.location == NSNotFound) continue;
    NSString* key = [[trimmed substringToIndex:eq.location] stringByTrimmingCharactersInSet:ws];
    NSString* value = [[trimmed substringFromIndex:eq.location + 1] stringByTrimmingCharactersInSet:ws];
    if (key.length) setenv(key.UTF8String, value.UTF8String, 1);
  }
}

UIWindow* InstallWindow(UIViewController* root) {
  for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
    if (![scene isKindOfClass:UIWindowScene.class]) continue;
    UIWindowScene* windowScene = (UIWindowScene*)scene;
    UIWindow* window = [[UIWindow alloc] initWithWindowScene:windowScene];
    window.frame = windowScene.coordinateSpace.bounds;
    window.windowLevel = UIWindowLevelNormal + 2;
    window.backgroundColor = Color(kDark);
    window.rootViewController = root;
    window.hidden = NO;
    [window makeKeyAndVisible];
    return window;
  }

  // SDL's iOS entry point uses the traditional UIApplication delegate unless
  // the bundle declares a scene manifest. RinkSide deliberately has no scene
  // manifest: SDL owns the Metal window and adding one would give UIKit a
  // second lifecycle owner. In that configuration `connectedScenes` is empty,
  // even though the application is fully active. A scene-only installer then
  // returned nullptr and the process left the user on an opaque black SDL
  // surface. Use the classic application window in that case.
  UIWindow* window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
  window.windowLevel = UIWindowLevelNormal + 2;
  window.backgroundColor = Color(kDark);
  window.rootViewController = root;
  window.hidden = NO;
  [window makeKeyAndVisible];
  return window;
}

}  // namespace

extern "C" {
static void BuilderProgress(int32_t kind, int32_t stage, int32_t stage_count, double fraction,
                            uint64_t done, uint64_t total, const char* text, void* user_data);
}

@interface RSInstallViewController : UIViewController <UIDocumentPickerDelegate>
@property(nonatomic, copy) void (^onInstalled)(void);
@end

@interface RSInstallViewController ()
- (void)chooseTapped;
- (void)installTapped;
- (void)cancelTapped;
- (void)documentsTapped;
- (void)selectURL:(NSURL*)url;
- (void)restoreBookmark;
- (void)scanDocuments;
- (void)updateUI;
- (void)updateButtons;
- (void)installFinished:(int32_t)rc error:(NSString*)error;
- (void)handleEventKind:(int32_t)kind stage:(int32_t)stage fraction:(double)fraction text:(NSString*)text;
- (unsigned long long)availableCapacity;
- (void)showAlert:(NSString*)title message:(NSString*)message;
- (void)releaseAccess;
- (UIButton*)buttonWithTitle:(NSString*)title color:(uint32_t)color action:(SEL)action;
@end

@implementation RSInstallViewController {
  NSURL* _inputURL;
  BOOL _inputIsFolder;
  BOOL _scopedAccess;
  BOOL _installing;
  int32_t _cancelFlag;
  UILabel* _statusLabel;
  UILabel* _detailLabel;
  UILabel* _percentLabel;
  UILabel* _freeSpaceLabel;
  UIProgressView* _progressView;
  UIButton* _chooseButton;
  UIButton* _installButton;
  UIButton* _cancelButton;
  UIButton* _documentsButton;
}

- (void)dealloc {
  [self releaseAccess];
}

- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return UIInterfaceOrientationMaskLandscape;
}

- (UIButton*)buttonWithTitle:(NSString*)title color:(uint32_t)color action:(SEL)action {
  UIButton* button = [UIButton buttonWithType:UIButtonTypeSystem];
  [button setTitle:title forState:UIControlStateNormal];
  [button setTitleColor:Color(kDark) forState:UIControlStateNormal];
  [button setTitleColor:Color(kDark, 0.45) forState:UIControlStateDisabled];
  button.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightBold];
  button.backgroundColor = Color(color);
  button.layer.cornerRadius = 10;
  button.translatesAutoresizingMaskIntoConstraints = NO;
  [button.heightAnchor constraintEqualToConstant:44].active = YES;
  [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return button;
}

- (UILabel*)labelWithSize:(CGFloat)size weight:(UIFontWeight)weight color:(uint32_t)color {
  UILabel* label = [UILabel new];
  label.font = [UIFont systemFontOfSize:size weight:weight];
  label.textColor = Color(color);
  label.textAlignment = NSTextAlignmentCenter;
  label.numberOfLines = 0;
  return label;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = Color(kDark);
  self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;

  UILabel* title = [self labelWithSize:34 weight:UIFontWeightHeavy color:kIce];
  title.text = @"RINKSIDE";
  UILabel* subtitle = [self labelWithSize:20 weight:UIFontWeightBold color:0xFFFFFF];
  subtitle.text = @"Install NHL Legacy";
  _statusLabel = [self labelWithSize:17 weight:UIFontWeightSemibold color:0xFFFFFF];
  _detailLabel = [self labelWithSize:13 weight:UIFontWeightRegular color:kMuted];
  _detailLabel.numberOfLines = 1;
  _detailLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
  _percentLabel = [self labelWithSize:15 weight:UIFontWeightBold color:kIce];
  _freeSpaceLabel = [self labelWithSize:12 weight:UIFontWeightRegular color:kMuted];

  _progressView = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
  _progressView.progressTintColor = Color(kIce);
  _progressView.trackTintColor = [UIColor colorWithWhite:1.0 alpha:0.15];
  _progressView.progress = 0;

  _chooseButton = [self buttonWithTitle:@"Choose ISO or Folder…" color:kIce action:@selector(chooseTapped)];
  _documentsButton = [self buttonWithTitle:@"Use Files copy" color:0x3B9EFF action:@selector(documentsTapped)];
  _installButton = [self buttonWithTitle:@"Install" color:0x3DDC84 action:@selector(installTapped)];
  _cancelButton = [self buttonWithTitle:@"Cancel" color:kRed action:@selector(cancelTapped)];

  UIStackView* pickRow = [[UIStackView alloc] initWithArrangedSubviews:@[_chooseButton, _documentsButton]];
  pickRow.axis = UILayoutConstraintAxisHorizontal;
  pickRow.spacing = 12;
  pickRow.distribution = UIStackViewDistributionFillEqually;
  UIStackView* actionRow = [[UIStackView alloc] initWithArrangedSubviews:@[_installButton, _cancelButton]];
  actionRow.axis = UILayoutConstraintAxisHorizontal;
  actionRow.spacing = 12;
  actionRow.distribution = UIStackViewDistributionFillEqually;

  UILabel* hint = [self labelWithSize:12 weight:UIFontWeightRegular color:kMuted];
  hint.text = @"Tip: you can also copy your .iso into the RinkSide folder in the Files app "
              @"(On My iPhone → RinkSide), then tap Use Files copy.";

  UIStackView* stack = [[UIStackView alloc] initWithArrangedSubviews:@[
    title, subtitle, _statusLabel, _detailLabel, _progressView, _percentLabel, _freeSpaceLabel,
    pickRow, actionRow, hint
  ]];
  stack.axis = UILayoutConstraintAxisVertical;
  stack.spacing = 10;
  stack.alignment = UIStackViewAlignmentFill;
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  [self.view addSubview:stack];

  UILayoutGuide* safe = self.view.safeAreaLayoutGuide;
  NSLayoutConstraint* width = [stack.widthAnchor constraintEqualToAnchor:safe.widthAnchor constant:-48];
  width.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    [stack.centerYAnchor constraintEqualToAnchor:safe.centerYAnchor],
    [stack.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
    [stack.leadingAnchor constraintGreaterThanOrEqualToAnchor:safe.leadingAnchor constant:24],
    [stack.trailingAnchor constraintLessThanOrEqualToAnchor:safe.trailingAnchor constant:-24],
    [stack.widthAnchor constraintLessThanOrEqualToConstant:680],
    width,
  ]];
  [self updateUI];
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  if (!_inputURL) {
    [self restoreBookmark];
    if (!_inputURL) [self scanDocuments];
  }
  [self updateUI];
}

- (unsigned long long)availableCapacity {
  NSURL* support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory
                                                         inDomains:NSUserDomainMask].firstObject;
  if (!support) return 0;
  NSError* error = nil;
  NSDictionary<NSURLResourceKey, id>* values =
      [support resourceValuesForKeys:@[ NSURLVolumeAvailableCapacityForImportantUsageKey ] error:&error];
  NSNumber* capacity = values[NSURLVolumeAvailableCapacityForImportantUsageKey];
  return capacity ? capacity.unsignedLongLongValue : 0;
}

- (void)showAlert:(NSString*)title message:(NSString*)message {
  UIAlertController* alert = [UIAlertController alertControllerWithTitle:title
                                                                 message:message
                                                          preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)releaseAccess {
  if (_inputURL && _scopedAccess) {
    [_inputURL stopAccessingSecurityScopedResource];
  }
  _scopedAccess = NO;
}

- (void)selectURL:(NSURL*)url {
  if (!url) return;
  [self releaseAccess];
  _scopedAccess = [url startAccessingSecurityScopedResource];
  id isDirectory = nil;
  [url getResourceValue:&isDirectory forKey:NSURLIsDirectoryKey error:nil];
  const BOOL folder = [isDirectory boolValue];
  if (folder) {
    NSString* xex = [url.path stringByAppendingPathComponent:@"default.xex"];
    if (![NSFileManager.defaultManager fileExistsAtPath:xex]) {
      [self releaseAccess];
      [self showAlert:@"Not a game folder"
              message:@"Choose the extracted game folder that contains default.xex, or a raw .iso disc image."];
      return;
    }
  }
  _inputURL = url;
  _inputIsFolder = folder;
  NSError* error = nil;
  NSData* bookmark = [url bookmarkDataWithOptions:(NSURLBookmarkCreationOptions)0
                   includingResourceValuesForKeys:nil
                                    relativeToURL:nil
                                            error:&error];
  if (bookmark) {
    NSUserDefaults* defaults = NSUserDefaults.standardUserDefaults;
    [defaults setObject:bookmark forKey:kBookmarkKey];
    [defaults setBool:folder forKey:kBookmarkFolderKey];
    [defaults setObject:url.lastPathComponent forKey:kBookmarkNameKey];
  }
  [self updateUI];
}

- (void)restoreBookmark {
  NSData* bookmark = [NSUserDefaults.standardUserDefaults dataForKey:kBookmarkKey];
  if (!bookmark) return;
  BOOL stale = NO;
  NSError* error = nil;
  NSURL* url = [NSURL URLByResolvingBookmarkData:bookmark
                                         options:NSURLBookmarkResolutionWithoutUI
                                   relativeToURL:nil
                             bookmarkDataIsStale:&stale
                                           error:&error];
  if (!url) return;
  if (![NSFileManager.defaultManager fileExistsAtPath:url.path]) return;
  [self selectURL:url];
}

- (void)scanDocuments {
  NSFileManager* fm = NSFileManager.defaultManager;
  NSURL* documents = [fm URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
  if (!documents) return;
  NSArray<NSURL*>* entries =
      [fm contentsOfDirectoryAtURL:documents
        includingPropertiesForKeys:@[ NSURLIsDirectoryKey ]
                           options:NSDirectoryEnumerationSkipsHiddenFiles
                             error:nil];
  NSURL* iso = nil;
  NSURL* folder = nil;
  for (NSURL* entry in entries) {
    id isDirectory = nil;
    [entry getResourceValue:&isDirectory forKey:NSURLIsDirectoryKey error:nil];
    if ([isDirectory boolValue]) {
      if (!folder &&
          [fm fileExistsAtPath:[entry.path stringByAppendingPathComponent:@"default.xex"]]) {
        folder = entry;
      }
    } else if (!iso && [entry.pathExtension.lowercaseString isEqualToString:@"iso"]) {
      iso = entry;
    }
  }
  NSURL* found = iso ? iso : folder;
  if (found) [self selectURL:found];
}

- (void)updateButtons {
  const BOOL idle = !_installing;
  _chooseButton.enabled = idle;
  _documentsButton.enabled = idle;
  _installButton.enabled = idle && _inputURL != nil;
  _cancelButton.enabled = _installing;
  const unsigned long long freeBytes = [self availableCapacity];
  if (freeBytes > 0) {
    _freeSpaceLabel.text = [NSString stringWithFormat:@"Free space: %.1f GB (about 24 GB needed)",
                                                      freeBytes / 1073741824.0];
  } else {
    _freeSpaceLabel.text = @"About 24 GB free is needed.";
  }
}

- (void)updateUI {
  [self updateButtons];
  if (_installing) return;
  if (_inputURL) {
    _statusLabel.text = [NSString stringWithFormat:@"Ready to install from %@", _inputURL.lastPathComponent];
  } else {
    _statusLabel.text = @"Choose your NHL Legacy disc image (.iso) or extracted game folder.";
  }
  _detailLabel.text = @"";
}

- (void)chooseTapped {
  if (_installing) return;
  UIDocumentPickerViewController* picker =
      [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[ UTTypeData, UTTypeFolder ]
                                                                  asCopy:YES];
  picker.delegate = self;
  picker.allowsMultipleSelection = NO;
  [self presentViewController:picker animated:YES completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController*)controller
    didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
  (void)controller;
  [self selectURL:urls.firstObject];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)controller {
  (void)controller;
}

- (void)documentsTapped {
  if (_installing) return;
  [self scanDocuments];
  if (!_inputURL) {
    [self showAlert:@"No ISO in the RinkSide folder"
            message:@"Copy your .iso (or an extracted game folder with default.xex) into the RinkSide "
                    @"folder in the Files app, then tap Use Files copy again."];
  }
  [self updateUI];
}

- (void)cancelTapped {
  if (!_installing) return;
  __atomic_store_n(&_cancelFlag, 1, __ATOMIC_RELAXED);
  _cancelButton.enabled = NO;
  _statusLabel.text = @"Cancelling…";
}

- (void)installTapped {
  if (_installing) return;
  if (!_inputURL) {
    [self showAlert:@"Choose a disc image"
            message:@"Pick your NHL Legacy .iso or extracted game folder first."];
    return;
  }
  NSString* payload = [NSBundle.mainBundle.bundlePath stringByAppendingPathComponent:@"payload"];
  if (![NSFileManager.defaultManager fileExistsAtPath:[payload stringByAppendingPathComponent:@"manifest.toml"]]) {
    [self showAlert:@"Missing payload" message:@"The app bundle has no payload/manifest.toml."];
    return;
  }
  const unsigned long long freeBytes = [self availableCapacity];
  if (freeBytes != 0 && freeBytes < kNeededBytes) {
    [self showAlert:@"Not enough free space"
            message:[NSString stringWithFormat:@"Installing needs about 24 GB free. Only %.1f GB is available.",
                                               freeBytes / 1073741824.0]];
    return;
  }
  NSFileManager* fm = NSFileManager.defaultManager;
  NSString* root = InstallRoot();
  if (!root) {
    [self showAlert:@"Cannot find the app container" message:@"Application Support is unavailable."];
    return;
  }
  NSError* error = nil;
  if ([fm fileExistsAtPath:root] && ![fm removeItemAtPath:root error:&error]) {
    [self showAlert:@"Cannot clear the old install" message:(error.localizedDescription ? error.localizedDescription : @"")];
    return;
  }
  if (![fm createDirectoryAtPath:root withIntermediateDirectories:YES attributes:nil error:&error]) {
    [self showAlert:@"Cannot create the install folder" message:(error.localizedDescription ? error.localizedDescription : @"")];
    return;
  }
  NSURL* rootURL = [NSURL fileURLWithPath:root isDirectory:YES];
  [rootURL setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];

  _installing = YES;
  __atomic_store_n(&_cancelFlag, 0, __ATOMIC_RELAXED);
  _progressView.progress = 0;
  _percentLabel.text = @"0%";
  _statusLabel.text = @"Starting the installer…";
  _detailLabel.text = @"";
  [self updateUI];

  NSString* inputPath = _inputURL.path;
  const BOOL isFolder = _inputIsFolder;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    int32_t rc = nhl_builder_install(inputPath.UTF8String, isFolder ? 1 : 0, root.UTF8String,
                                     payload.UTF8String, &BuilderProgress, (__bridge void*)self,
                                     &self->_cancelFlag);
    NSString* message = nil;
    if (rc != NHL_BUILDER_OK) {
      const char* text = nhl_builder_last_error();
      message = text ? [NSString stringWithUTF8String:text] : @"";
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [self installFinished:rc error:message];
    });
  });
}

- (void)handleEventKind:(int32_t)kind stage:(int32_t)stage fraction:(double)fraction text:(NSString*)text {
  (void)stage;
  if (kind == NHL_BUILDER_EVENT_STAGE) {
    _statusLabel.text = text;
    _detailLabel.text = @"";
    _progressView.progress = 0;
    _percentLabel.text = @"0%";
    return;
  }
  const double clamped = fraction < 0.0 ? 0.0 : (fraction > 1.0 ? 1.0 : fraction);
  _progressView.progress = (float)clamped;
  _percentLabel.text = [NSString stringWithFormat:@"%.0f%%", clamped * 100.0];
  _detailLabel.text = text;
}

- (void)installFinished:(int32_t)rc error:(NSString*)error {
  _installing = NO;
  if (rc == NHL_BUILDER_OK) {
    _progressView.progress = 1.0f;
    _percentLabel.text = @"100%";
    _statusLabel.text = @"Installed — starting RinkSide…";
    _detailLabel.text = @"";
    [self releaseAccess];
    if (self.onInstalled) self.onInstalled();
    return;
  }
  if (rc == NHL_BUILDER_CANCELLED) {
    _statusLabel.text = @"Installation cancelled.";
    _detailLabel.text = @"Tap Install to start again.";
  } else {
    _statusLabel.text = @"Install failed.";
    _detailLabel.text = error ? error : @"";
    [self showAlert:@"Install failed" message:(error ? error : @"The installer stopped unexpectedly.")];
  }
  [self updateButtons];
}

@end

extern "C" {
static void BuilderProgress(int32_t kind, int32_t stage, int32_t stage_count, double fraction,
                            uint64_t done, uint64_t total, const char* text, void* user_data) {
  (void)stage_count;
  (void)done;
  (void)total;
  RSInstallViewController* controller = (__bridge RSInstallViewController*)user_data;
  if (!controller) return;
  NSString* label = text ? [NSString stringWithUTF8String:text] : @"";
  dispatch_async(dispatch_get_main_queue(), ^{
    [controller handleEventKind:kind stage:stage fraction:fraction text:(label ? label : @"")];
  });
}
}

namespace nhl::ios {

namespace {

// These are deliberately retained for the whole pre-game phase. The caller
// polls RunInstallShellIfNeeded() once per ReXGlue frame, so it must never
// run a nested NSRunLoop here: that keeps SDL's postFinishLaunch callback from
// returning and iOS terminates the app with the 0x8BADF00D launch watchdog.
UIWindow* gInstallWindow = nil;
RSInstallViewController* gInstallController = nil;

void DismissInstallShell() {
  gInstallWindow.hidden = YES;
  gInstallWindow = nil;
  gInstallController = nil;
}

}  // namespace

void PrepareInstallEnvironment() {
  ApplyGameEnvironment();
}

bool RunInstallShellIfNeeded() {
  @autoreleasepool {
    if (GameInstalled()) {
      DismissInstallShell();
      ApplyGameEnvironment();
      return true;
    }

    if (!gInstallWindow) {
      gInstallController = [[RSInstallViewController alloc] init];
      gInstallWindow = InstallWindow(gInstallController);
      if (!gInstallWindow) {
        std::fprintf(stderr, "RinkSide: could not create the install window\n");
      }
    }
    return false;
  }
}

}  // namespace nhl::ios
