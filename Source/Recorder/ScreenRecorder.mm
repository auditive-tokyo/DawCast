#import "ScreenRecorder.h"
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <algorithm>
#import <array>
#import <atomic>
#import <cmath>
#import <mutex>
#import <optional>
#import <set>
#import <unistd.h>

// ─── Impl ──────────────────────────────────────────────────────────
// .mm 内でのみ定義。ObjC クラスはこの型を直接参照しない。

@class DawCastStreamOutput;
@class DawCastStreamDelegate;

struct ScreenRecorder::Impl {
  std::atomic<bool> recording{false};
  // 停止を頼まれたか。開始は非同期なので、開始の途中で止められることがある。
  std::atomic<bool> stopRequested{false};
  ScreenRecorder::FrameCallback frameCallback;
  SCStream *stream = nil;                  // ARC 管理
  DawCastStreamOutput *streamOutput = nil; // ARC 管理（stream と同寿命）
  DawCastStreamDelegate *streamDelegate = nil; // ARC 管理
  // フレームを受け取る直列キュー。並列キューだと、フレームが届いた順と
  // 処理の順が入れ替わることがある（PTS が戻ると、そのフレームは捨てられる）。
  dispatch_queue_t sampleQueue = nil; // ARC 管理

  void releaseStream() {
    recording.store(false);
    stream = nil;
    streamOutput = nil;
    streamDelegate = nil;
  }
};

// ─── SCStreamOutput デリゲート ─────────────────────────────────────
// Impl を直接参照せず、block（ARC）経由でコールバックを受け取る。

@interface DawCastStreamOutput : NSObject <SCStreamOutput>
@property(nonatomic, copy) void (^handler)
    (CMSampleBufferRef buf, double timestamp);
@end

@implementation DawCastStreamOutput
- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
  if (type != SCStreamOutputTypeScreen)
    return;
  // SCK は Blank / Suspended / Started
  // など有効画素がないフレームを配信することがある。 SCStreamFrameInfoStatus が
  // SCFrameStatusComplete(0) または SCFrameStatusIdle(1)
  // のフレームのみコールバックに渡す。
  // Idle は「画面に変化がない」という通知で、画素が付いていないことがある。
  // その場合、コールバック側で前のフレームを複製する。
  NSNumber *statusNum = (__bridge NSNumber *)CMGetAttachment(
      sampleBuffer, (__bridge CFStringRef)SCStreamFrameInfoStatus, nil);
  if (statusNum != nil) {
    int status = statusNum.intValue;
    // 0=Complete, 1=Idle.
    // それ以外（2=Blank、3=Suspended、4=Started、5=Stopped）はスキップ
    if (status != 0 && status != 1)
      return;
  }
  if (self.handler) {
    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
    self.handler(sampleBuffer, CMTimeGetSeconds(pts));
  }
}
@end

// ─── SCStreamDelegate（エラー監視） ───────────────────────────────

@interface DawCastStreamDelegate : NSObject <SCStreamDelegate>
@property(nonatomic, copy) void (^onStop)(NSError *error);
@end

@implementation DawCastStreamDelegate
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
  if (self.onStop)
    self.onStop(error);
}
@end

// ─── 内部ヘルパー ─────────────────────────────────────────────────

static juce::String describe(NSError *error) {
  return error != nil ? juce::String::fromUTF8(error.localizedDescription.UTF8String)
                      : juce::String();
}

static std::string toStdString(NSString *text) {
  return text != nil ? std::string(text.UTF8String) : std::string();
}

/** ディスプレイの倍率（Retina なら 2）。見つからなければ 1。 */
static CGFloat scaleOfDisplay(CGDirectDisplayID displayID) {
  for (NSScreen *screen in [NSScreen screens]) {
    NSNumber *sid = screen.deviceDescription[@"NSScreenNumber"];
    if (sid != nil && (CGDirectDisplayID)sid.unsignedIntValue == displayID)
      return screen.backingScaleFactor;
  }
  return 1.0;
}

/** ウィンドウがいちばん広く映っているディスプレイの倍率。frame は左上原点の
 *  ポイント。一部が画面の外にはみ出していてもよい。 */
static CGFloat scaleOfWindow(CGRect frame) {
  constexpr uint32_t kMaxDisplays = 16;
  std::array<CGDirectDisplayID, kMaxDisplays> displays{};
  uint32_t count = 0;
  if (CGGetDisplaysWithRect(frame, kMaxDisplays, displays.data(), &count) !=
      kCGErrorSuccess)
    count = 0;

  CGDirectDisplayID best = CGMainDisplayID();
  CGFloat bestArea = 0.0;
  for (uint32_t i = 0; i < count; ++i) {
    const CGRect visible =
        CGRectIntersection(frame, CGDisplayBounds(displays[i]));
    const CGFloat area = visible.size.width * visible.size.height;
    if (area > bestArea) {
      bestArea = area;
      best = displays[i];
    }
  }
  return scaleOfDisplay(best);
}

/** メインディスプレイ（captureDisplayPixelSize() と同じもの）。 */
static SCDisplay *mainDisplay(SCShareableContent *content) {
  for (SCDisplay *display in content.displays)
    if (display.displayID == CGMainDisplayID())
      return display;
  return content.displays.firstObject;
}

static SCRunningApplication *
findApplication(SCShareableContent *content,
                const ScreenRecorder::ApplicationTarget &target) {
  NSString *bundleID = @(target.bundleID.c_str());
  for (SCRunningApplication *app in content.applications) {
    const bool matches = bundleID.length > 0
                             ? [app.bundleIdentifier isEqualToString:bundleID]
                             : app.processID == (pid_t)target.pid;
    if (matches)
      return app;
  }
  return nil;
}

/** 設定に合う SCContentFilter を作る。ウィンドウが見つからないときは nil。 */
static SCContentFilter *makeFilter(SCShareableContent *content,
                                   SCDisplay *display,
                                   const ScreenRecorder::Config &config) {
  using Mode = ScreenRecorder::CaptureMode;

  if (config.mode == Mode::Window) {
    for (SCWindow *window in content.windows)
      if (window.windowID == config.windowID)
        return [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
    juce::Logger::writeToLog("ScreenRecorder: window not found (id=" +
                             juce::String(config.windowID) + ")");
    return nil;
  }

  if (config.mode == Mode::Application) {
    if (SCRunningApplication *app = findApplication(content, config.appTarget)) {
      juce::Logger::writeToLog(
          "ScreenRecorder: capturing app: " +
          juce::String::fromUTF8(app.bundleIdentifier.UTF8String));
      return [[SCContentFilter alloc] initWithDisplay:display
                                includingApplications:@[ app ]
                                     exceptingWindows:@[]];
    }
    juce::Logger::writeToLog(
        "ScreenRecorder: target app not found (bundleID='" +
        juce::String(config.appTarget.bundleID) +
        "' pid=" + juce::String(config.appTarget.pid) +
        "), falling back to EntireDisplay");
  }

  // EntireDisplay / CustomRegion。CustomRegion は sourceRect で切り出す
  return [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
}

static SCStreamConfiguration *
makeStreamConfiguration(SCDisplay *display,
                        const ScreenRecorder::Config &config) {
  using Mode = ScreenRecorder::CaptureMode;
  SCStreamConfiguration *sc = [[SCStreamConfiguration alloc] init];

  // display.width/height は論理ピクセル（ポイント）なので、倍率を掛けて画素数にする
  const CGFloat scale = scaleOfDisplay(display.displayID);
  sc.width = config.width > 0 ? (size_t)config.width
                              : (size_t)(display.width * scale);
  sc.height = config.height > 0 ? (size_t)config.height
                                : (size_t)(display.height * scale);

  // 間隔をちょうど 1/fps にすると、画面の更新が少しでも早く来たフレームを
  // SCK が捨てる（60Hz の画面で 4〜5% 欠ける）。1/fps の 9 割にして、更新ごとの
  // フレームを取りこぼさないようにする。120Hz の画面でも、受け取るのはおおむね
  // 1 つおき。
  const int frameRate = config.fps > 0 ? config.fps : 60;
  sc.minimumFrameInterval = CMTimeMake(900, frameRate * 1000);

  sc.pixelFormat = config.pixelFormat;
  // 画素を sRGB にそろえる（ファイルには BT.709 と書く）。
  // 既定はディスプレイの色空間（Display P3 など）。
  sc.colorSpaceName = kCGColorSpaceSRGB;
  // YUV で受け取るときの変換の係数（既定は BT.601）
  sc.colorMatrix = kCGDisplayStreamYCbCrMatrix_ITU_R_709_2;
  // 直近のフレームと圧縮待ちのフレームは、SCK のバッファをそのまま持ち続ける。
  // その分も足りるよう、最大にする（既定 3、最大 8）。
  sc.queueDepth = 8;
  sc.showsCursor = YES;

  if (config.mode == Mode::Window) {
    // 影を含めると、ウィンドウのまわりに余白ができて中身が縮む
    if (@available(macOS 14.0, *))
      sc.ignoreShadowsSingleWindow = YES;
  }

  const auto &region = config.region;
  if (config.mode == Mode::CustomRegion && region.width > 0 &&
      region.height > 0) {
    if (@available(macOS 14.2, *)) {
      sc.sourceRect =
          CGRectMake(region.x, region.y, region.width, region.height);
      juce::Logger::writeToLog(
          "ScreenRecorder: custom region (" + juce::String(region.x) + "," +
          juce::String(region.y) + " " + juce::String(region.width) + "x" +
          juce::String(region.height) + ")");
    } else {
      juce::Logger::writeToLog("ScreenRecorder: CustomRegion requires macOS "
                               "14.2+, falling back to full display");
    }
  }
  return sc;
}

/** 一覧に出すウィンドウか。メニューバー、Dock、ごく小さいものなどを除く。 */
static bool isListable(SCWindow *window) {
  constexpr NSInteger kMenuBarLevel = 24; // これ以上はメニューやポップアップ
  constexpr CGFloat kMinPoints = 40.0;
  // タイトルのないウィンドウも出す（メーターのアプリなど、付けないものがある）
  if (window.owningApplication == nil)
    return false;
  if (window.windowLayer < 0 || window.windowLayer >= kMenuBarLevel)
    return false;
  if (window.frame.size.width < kMinPoints ||
      window.frame.size.height < kMinPoints)
    return false;
  NSString *bundleID = window.owningApplication.bundleIdentifier;
  // 録画アプリ自身のウィンドウ（録画中の枠など）は出さない
  return window.owningApplication.processID != getpid() &&
         ![bundleID isEqualToString:@"com.apple.dock"] &&
         ![bundleID isEqualToString:@"com.apple.WindowManager"];
}

static ScreenRecorder::WindowInfo toWindowInfo(SCWindow *window) {
  const CGFloat scale = scaleOfWindow(window.frame);
  ScreenRecorder::WindowInfo info;
  info.windowID = window.windowID;
  info.appName = toStdString(window.owningApplication.applicationName);
  info.bundleID = toStdString(window.owningApplication.bundleIdentifier);
  info.title = toStdString(window.title);
  info.pixelWidth = (int)lround(window.frame.size.width * scale);
  info.pixelHeight = (int)lround(window.frame.size.height * scale);
  return info;
}

/** 小さく撮った画像（BGRA）から、中身があるかを判断するための値。 */
struct ThumbnailStats {
  int maxAlpha = 0;
  int colourSpread = 0; ///< B / G / R それぞれの最大と最小の差のうち、大きいもの
};

/** 画素を読めなければ nullopt。 */
static std::optional<ThumbnailStats>
measureThumbnail(CVPixelBufferRef pixels) {
  constexpr size_t kChannels = 4;
  constexpr size_t kAlpha = 3;
  std::array<int, kChannels> low{255, 255, 255, 255};
  std::array<int, kChannels> high{};
  CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
  const auto *base =
      static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(pixels));
  if (base == nullptr) {
    CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
    return std::nullopt;
  }
  const size_t stride = CVPixelBufferGetBytesPerRow(pixels);
  const size_t width = CVPixelBufferGetWidth(pixels);
  const size_t height = CVPixelBufferGetHeight(pixels);
  for (size_t y = 0; y < height; ++y)
    for (size_t x = 0; x < width; ++x)
      for (size_t c = 0; c < kChannels; ++c) {
        const int value = base[y * stride + x * kChannels + c];
        low[c] = std::min(low[c], value);
        high[c] = std::max(high[c], value);
      }
  CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);

  ThumbnailStats stats;
  stats.maxAlpha = high[kAlpha];
  for (size_t c = 0; c < kAlpha; ++c)
    stats.colourSpread = std::max(stats.colourSpread, high[c] - low[c]);
  return stats;
}

/** 中身がないウィンドウか。どこも半分より薄いか、タイトルがなくて全体が 1 色。
 *  タイトルのあるウィンドウは、たまたま 1 色でも本物なので残す。 */
static bool isEmptyThumbnail(const ThumbnailStats &stats, bool hasTitle) {
  // 普通のウィンドウには、完全に不透明（255）な所がある。本体に重ねるだけの
  // ウィンドウは、薄い影だけのことがある（MasterBar で、いちばん濃い所が 40）。
  constexpr int kMinAlpha = 128;
  constexpr int kMinSpread = 3;
  return stats.maxAlpha < kMinAlpha ||
         (!hasTitle && stats.colourSpread < kMinSpread);
}

/** 中身がないウィンドウの ID を調べる。小さく 1 枚ずつ撮って確かめる。
 *  例: メーターのアプリが、本体に重ねる見えないウィンドウ。
 *  録画しても真っ黒になるだけなので、一覧に出さない。
 *  メインスレッド以外から呼ぶ（最大 1 秒待つ）。 */
API_AVAILABLE(macos(14.0))
static std::set<CGWindowID> findEmptyWindows(NSArray<SCWindow *> *windows) {
  struct Result {
    std::mutex lock;
    std::set<CGWindowID> empty;
  };
  const auto result = std::make_shared<Result>();
  dispatch_group_t group = dispatch_group_create();
  for (SCWindow *window in windows) {
    constexpr CGFloat kThumbnailSize = 128.0;
    const CGSize size = window.frame.size;
    const CGFloat scale = kThumbnailSize / MAX(size.width, size.height);
    SCStreamConfiguration *sc = [[SCStreamConfiguration alloc] init];
    sc.width = MAX((size_t)1, (size_t)(size.width * scale));
    sc.height = MAX((size_t)1, (size_t)(size.height * scale));
    sc.pixelFormat = kCVPixelFormatType_32BGRA; // 背景は既定で透明
    sc.ignoreShadowsSingleWindow = YES;
    sc.showsCursor = NO;
    SCContentFilter *filter =
        [[SCContentFilter alloc] initWithDesktopIndependentWindow:window];
    const CGWindowID windowID = window.windowID;
    const bool hasTitle = window.title.length > 0;
    dispatch_group_enter(group);
    [SCScreenshotManager
        captureSampleBufferWithFilter:filter
                        configuration:sc
                    completionHandler:^(CMSampleBufferRef sample,
                                        NSError *error) {
                      CVPixelBufferRef pixels =
                          sample != nullptr ? CMSampleBufferGetImageBuffer(sample)
                                            : nullptr;
                      const auto stats = pixels != nullptr
                                             ? measureThumbnail(pixels)
                                             : std::nullopt;
                      // 撮れなかったものは、中身があるものとして残す
                      if (!stats) {
                        juce::Logger::writeToLog(
                            "ScreenRecorder: no thumbnail for window " +
                            juce::String(windowID) + " - " + describe(error));
                      } else {
                        if (!hasTitle)
                          juce::Logger::writeToLog(
                              "ScreenRecorder: untitled window " +
                              juce::String(windowID) +
                              " maxAlpha=" + juce::String(stats->maxAlpha) +
                              " colourSpread=" +
                              juce::String(stats->colourSpread));
                        if (isEmptyThumbnail(*stats, hasTitle)) {
                          const std::lock_guard<std::mutex> guard(result->lock);
                          result->empty.insert(windowID);
                        }
                      }
                      dispatch_group_leave(group);
                    }];
  }
  if (dispatch_group_wait(group, dispatch_time(DISPATCH_TIME_NOW,
                                               NSEC_PER_SEC)) != 0)
    juce::Logger::writeToLog("ScreenRecorder: window thumbnails timed out");
  const std::lock_guard<std::mutex> guard(result->lock);
  return result->empty;
}

/** 録画できるウィンドウを選ぶ。メインスレッド以外から呼ぶ。 */
static std::vector<ScreenRecorder::WindowInfo>
recordableWindows(SCShareableContent *content) {
  NSMutableArray<SCWindow *> *windows = [NSMutableArray array];
  for (SCWindow *window in content.windows)
    if (isListable(window))
      [windows addObject:window];

  std::set<CGWindowID> empty;
  if (@available(macOS 14.0, *))
    empty = findEmptyWindows(windows);

  std::vector<ScreenRecorder::WindowInfo> result;
  for (SCWindow *window in windows) {
    const auto info = toWindowInfo(window);
    if (empty.count(window.windowID) == 0)
      result.push_back(info);
    else
      juce::Logger::writeToLog(
          "ScreenRecorder: empty window hidden from the list: " +
          juce::String::fromUTF8(info.appName.c_str()) + " id=" +
          juce::String(info.windowID) + " (" + juce::String(info.pixelWidth) +
          "x" + juce::String(info.pixelHeight) + ")");
  }
  return result;
}

// ─── ScreenRecorder C++ 実装 ──────────────────────────────────────

ScreenRecorder::ScreenRecorder() : impl(std::make_shared<Impl>()) {}

ScreenRecorder::~ScreenRecorder() { stopRecording(); }

void ScreenRecorder::setFrameCallback(FrameCallback callback) {
  impl->frameCallback = std::move(callback);
}

/** 取得したウィンドウ・ディスプレイの情報から、ストリームを作って始める。 */
void ScreenRecorder::beginStream(const std::shared_ptr<Impl> &stateRef,
                                 void *shareableContent, const Config &config) {
  // 必ずコピーしてからブロックで使う。ブロックは C++ の参照を参照のまま持つので、
  // 引数を直接使うと、ブロックが動くころには参照先が消えていてクラッシュする。
  const std::shared_ptr<Impl> state = stateRef;
  SCShareableContent *content = (__bridge SCShareableContent *)shareableContent;
  if (state->stopRequested.load())
    return;

  SCDisplay *display = mainDisplay(content);
  SCContentFilter *filter = makeFilter(content, display, config);
  if (filter == nil)
    return;
  SCStreamConfiguration *sc = makeStreamConfiguration(display, config);

  // output / delegate は Impl に持たせる（ARC による早期解放を防ぐ）
  DawCastStreamOutput *output = [[DawCastStreamOutput alloc] init];
  output.handler = ^(CMSampleBufferRef buf, double ts) {
    // recording が true になる前に届くフレームも渡す。動きのないウィンドウでは、
    // 最初の 1 枚のあと、しばらく何も届かない。
    if (!state->stopRequested.load() && state->frameCallback)
      state->frameCallback(buf, ts);
  };
  DawCastStreamDelegate *delegate = [[DawCastStreamDelegate alloc] init];
  delegate.onStop = ^(NSError *stopError) {
    // 録画中にウィンドウを閉じたときも、ここに来る
    juce::Logger::writeToLog("ScreenRecorder: stream stopped: " +
                             describe(stopError));
    state->releaseStream();
  };
  state->streamOutput = output;
  state->streamDelegate = delegate;

  SCStream *stream = [[SCStream alloc] initWithFilter:filter
                                        configuration:sc
                                             delegate:delegate];
  state->sampleQueue = dispatch_queue_create(
      "com.auditive.dawcast.screen",
      dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                              QOS_CLASS_USER_INTERACTIVE, 0));

  NSError *addError = nil;
  if (![stream addStreamOutput:output
                          type:SCStreamOutputTypeScreen
            sampleHandlerQueue:state->sampleQueue
                         error:&addError]) {
    juce::Logger::writeToLog("ScreenRecorder: addStreamOutput failed - " +
                             describe(addError));
    state->releaseStream();
    return;
  }
  state->stream = stream;

  const int width = (int)sc.width;
  const int height = (int)sc.height;
  const int fps = config.fps;
  [stream startCaptureWithCompletionHandler:^(NSError *startError) {
    if (startError != nil) {
      juce::Logger::writeToLog("ScreenRecorder: startCapture failed - " +
                               describe(startError));
      state->releaseStream();
      return;
    }
    juce::Logger::writeToLog("ScreenRecorder: capture started (" +
                             juce::String(width) + "x" + juce::String(height) +
                             " @" + juce::String(fps) + "fps)");
    state->recording.store(true);
    if (state->stopRequested.load()) // 開始の途中で止められていた
      stopStream(state);
  }];
}

void ScreenRecorder::startRecording(const Config &config) {
  if (impl->recording.load())
    return;
  impl->stopRequested.store(false);

  const std::shared_ptr<Impl> state = impl;
  const Config settings = config;
  // ウィンドウを指定したときは、別のデスクトップにあるものも探す
  const BOOL onScreenOnly =
      config.mode == CaptureMode::Window ? NO : YES;
  [SCShareableContent
      getShareableContentExcludingDesktopWindows:NO
                             onScreenWindowsOnly:onScreenOnly
                               completionHandler:^(SCShareableContent *content,
                                                   NSError *error) {
                                 if (error != nil ||
                                     content.displays.count == 0) {
                                   juce::Logger::writeToLog(
                                       "ScreenRecorder: SCShareableContent "
                                       "failed - check Screen Recording "
                                       "permission in System Settings. " +
                                       describe(error));
                                   return;
                                 }
                                 beginStream(state, (__bridge void *)content,
                                             settings);
                               }];
}

void ScreenRecorder::stopStream(const std::shared_ptr<Impl> &stateRef) {
  const std::shared_ptr<Impl> state = stateRef; // beginStream と同じ理由でコピー
  if (!state->recording.exchange(false))
    return;
  [state->stream stopCaptureWithCompletionHandler:^(NSError *error) {
    if (error != nil)
      juce::Logger::writeToLog("ScreenRecorder: stopCapture error - " +
                               describe(error));
    juce::Logger::writeToLog("ScreenRecorder: capture stopped");
    state->releaseStream();
  }];
}

void ScreenRecorder::stopRecording() {
  impl->stopRequested.store(true);
  stopStream(impl);
}

void ScreenRecorder::listWindows(
    std::function<void(std::vector<WindowInfo>)> callback) {
  [SCShareableContent
      getShareableContentExcludingDesktopWindows:YES
                             onScreenWindowsOnly:YES
                               completionHandler:^(SCShareableContent *content,
                                                   NSError *error) {
                                 if (error != nil)
                                   juce::Logger::writeToLog(
                                       "ScreenRecorder: listWindows failed - " +
                                       describe(error));
                                 // 撮って確かめるのを待つので、SCK のキューを
                                 // ふさがないように別のキューで行う
                                 const auto done = callback;
                                 dispatch_async(
                                     dispatch_get_global_queue(
                                         QOS_CLASS_USER_INITIATED, 0),
                                     ^{
                                       done(recordableWindows(content));
                                     });
                               }];
}

bool ScreenRecorder::isRecording() const noexcept {
  return impl->recording.load();
}

bool ScreenRecorder::hasScreenRecordingPermission() noexcept {
  // CGRequestScreenCaptureAccess() は:
  //   YES  = 既に権限あり
  //   NO   = 権限なし。未決なら許可ダイアログを表示、
  //          拒否済みなら System Settings へ誘導する（ブロックしない）
  // CGPreflightScreenCaptureAccess() はダイアログを出さないため使用しない。
  return CGRequestScreenCaptureAccess() == YES;
}

double ScreenRecorder::regionScreenScaleFactor() noexcept {
  // RegionSelectorWindow と同じ画面（[NSScreen mainScreen]）を見る
  const NSScreen *screen = [NSScreen mainScreen];
  return (screen != nil && screen.backingScaleFactor > 0.0)
             ? static_cast<double>(screen.backingScaleFactor)
             : 1.0;
}

bool ScreenRecorder::captureDisplayPixelSize(int &width, int &height) noexcept {
  CGDisplayModeRef mode = CGDisplayCopyDisplayMode(CGMainDisplayID());
  if (mode == nullptr)
    return false;
  width = static_cast<int>(CGDisplayModeGetPixelWidth(mode));
  height = static_cast<int>(CGDisplayModeGetPixelHeight(mode));
  CGDisplayModeRelease(mode);
  return width > 0 && height > 0;
}
