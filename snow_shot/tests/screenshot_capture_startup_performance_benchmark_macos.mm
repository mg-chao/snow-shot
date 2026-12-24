// SPDX-License-Identifier: GPL-3.0-or-later

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include "screenshot_capture_reveal.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QUuid>

#include <libproc.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {
using capture_startup::OverlayFrame;
using capture_startup::RevealExpectation;

constexpr CGEventFlags shortcutModifiers =
    kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift;
constexpr CGKeyCode shortcutKey = kVK_ANSI_9;
constexpr size_t probeCount = 12;

using Color = std::array<int, 3>;
using Pixels = std::array<Color, probeCount>;
using Points = std::array<CGPoint, probeCount>;

enum class Target { Overlay, Monitor, Window };

struct Frame {
    uint64_t displayTime = 0;
    Pixels pixels{};
};

struct FrameQueue {
    std::mutex mutex;
    std::deque<Frame> frames;
    Points probes{};
    CGRect display{};
};

struct ProcessMemory {
    qint64 resident = 0;
    qint64 footprint = 0;
    qint64 peakFootprint = 0;
};

ProcessMemory processMemory(qint64 childPid) {
    const auto pid = static_cast<int>(childPid);
    rusage_info_v4 usage{};
    if (pid <= 0 ||
        proc_pid_rusage(pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&usage)) != 0) {
        return {};
    }
    return {static_cast<qint64>(usage.ri_resident_size),
            static_cast<qint64>(usage.ri_phys_footprint),
            static_cast<qint64>(usage.ri_lifetime_max_phys_footprint)};
}

thread_local qint64 capturePid = 0;
thread_local ProcessMemory capturePeak;

void sampleCaptureMemory() {
    if (capturePid == 0)
        return;
    const auto memory = processMemory(capturePid);
    capturePeak.resident = std::max(capturePeak.resident, memory.resident);
    capturePeak.footprint = std::max(capturePeak.footprint, memory.footprint);
    capturePeak.peakFootprint = std::max(capturePeak.peakFootprint, memory.peakFootprint);
}

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void pump() {
    @autoreleasepool {
        sampleCaptureMemory();
        QCoreApplication::processEvents();
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.004, false);
    }
}

template <typename Predicate> bool waitUntil(int milliseconds, Predicate predicate) {
    QElapsedTimer timer;
    timer.start();
    do {
        if (predicate())
            return true;
        pump();
    } while (timer.elapsed() < milliseconds);
    return false;
}

void settle(int milliseconds) {
    waitUntil(milliseconds, [] { return false; });
}

double millisecondsBetween(uint64_t first, uint64_t last) {
    mach_timebase_info_data_t scale{};
    mach_timebase_info(&scale);
    return static_cast<double>(last - first) * scale.numer / scale.denom / 1e6;
}

NSColor* nativeColor(const Color& color) {
    return [NSColor colorWithSRGBRed:color[0] / 255.0
                               green:color[1] / 255.0
                                blue:color[2] / 255.0
                               alpha:1];
}

NSWindow* fixtureWindow(NSRect frame) {
    auto* window = [[NSWindow alloc] initWithContentRect:frame
                                               styleMask:NSWindowStyleMaskBorderless
                                                 backing:NSBackingStoreBuffered
                                                   defer:NO];
    window.releasedWhenClosed = NO;
    window.hasShadow = NO;
    window.animationBehavior = NSWindowAnimationBehaviorNone;
    window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces;
    return window;
}

class Fixture {
  public:
    explicit Fixture(CGDirectDisplayID displayId) {
        NSScreen* screen = nil;
        for (NSScreen* candidate in NSScreen.screens) {
            NSNumber* number = candidate.deviceDescription[@"NSScreenNumber"];
            if (number.unsignedIntValue == displayId) {
                screen = candidate;
                break;
            }
        }
        require(screen != nil, "Display unavailable to the fixture");
        const auto display = CGDisplayBounds(displayId);
        const CGRect area = screen.frame;
        const double width = CGRectGetWidth(area);
        const double height = CGRectGetHeight(area);
        const double left = width * .28;
        const double top = height * .26;
        const double right = width * .73;
        const double bottom = height * .70;
        const auto screenPoint = [display](double x, double y) {
            return CGPointMake(CGRectGetMinX(display) + x, CGRectGetMinY(display) + y);
        };

        m_backdrop = fixtureWindow(area);
        m_target = fixtureWindow(
            NSMakeRect(NSMinX(area) + left, NSMaxY(area) - bottom, right - left, bottom - top));
        m_target.title = @"Snow Shot capture benchmark target";
        m_targetSize = m_target.frame.size;
        m_cursor = screenPoint(left + (right - left) / 2, top + (bottom - top) / 2);
        // Four probes just inside the selection and eight in the masked area. Avoid the
        // pointer, selection border, menu bar, and the shortcuts in the lower-left corner.
        constexpr double inset = 18;
        m_probes = {screenPoint(left + inset, top + inset),
                    screenPoint(right - inset, top + inset),
                    screenPoint(left + inset, bottom - inset),
                    screenPoint(right - inset, bottom - inset),
                    screenPoint(left - inset, top + inset),
                    screenPoint(right + inset, top + inset),
                    screenPoint((left + right) / 2, top - inset),
                    screenPoint(right - inset, bottom + inset),
                    screenPoint(width * .12, height * .14),
                    screenPoint(width * .88, height * .14),
                    screenPoint(width * .12, height * .30),
                    screenPoint(width * .88, height * .75)};
        recolor(0);
        raise();
    }

    ~Fixture() {
        [m_target close];
        [m_backdrop close];
    }

    void raise() const {
        [m_backdrop orderFrontRegardless];
        [m_target orderFrontRegardless];
    }

    void recolor(int index) {
        constexpr std::array foregrounds{Color{88, 224, 125}, Color{224, 105, 173},
                                         Color{148, 215, 225}, Color{229, 178, 70}};
        constexpr std::array backgrounds{Color{207, 141, 224}, Color{109, 222, 74},
                                         Color{225, 165, 86}, Color{116, 148, 234}};
        m_foreground = foregrounds.at(static_cast<size_t>(index % 4));
        m_background = backgrounds.at(static_cast<size_t>(index % 4));
        m_target.backgroundColor = nativeColor(m_foreground);
        m_backdrop.backgroundColor = nativeColor(m_background);
        [m_target displayIfNeeded];
        [m_backdrop displayIfNeeded];
    }

    Pixels colors() const {
        Pixels pixels;
        std::fill_n(pixels.begin(), 4, m_foreground);
        std::fill(pixels.begin() + 4, pixels.end(), m_background);
        return pixels;
    }

    const Points& probes() const {
        return m_probes;
    }
    CGPoint cursor() const {
        return m_cursor;
    }
    CGSize targetSize() const {
        return m_targetSize;
    }

  private:
    NSWindow* m_target = nil;
    NSWindow* m_backdrop = nil;
    Color m_foreground{};
    Color m_background{};
    Points m_probes{};
    CGPoint m_cursor{};
    CGSize m_targetSize{};
};

bool near(const Color& actual, const Color& source, double factor, int tolerance) {
    for (size_t i = 0; i < actual.size(); ++i) {
        if (std::abs(actual[i] - source[i] * factor) > tolerance)
            return false;
    }
    return true;
}

bool desktopMatches(const Pixels& actual, const Pixels& expected) {
    for (size_t i = 0; i < actual.size(); ++i) {
        if (!near(actual[i], expected[i], 1.0, 12))
            return false;
    }
    return true;
}

bool selectionMatches(const Pixels& actual, const Pixels& desktop, bool smartSelection) {
    for (size_t i = 0; i < actual.size(); ++i) {
        const bool highlighted = i < 4 && smartSelection;
        if (!near(actual[i], desktop[i], highlighted ? 1.0 : 0.5, highlighted ? 12 : 20))
            return false;
    }
    return true;
}

OverlayFrame classifyOverlay(const Pixels& actual, const Pixels& desktop) {
    if (selectionMatches(actual, desktop, true))
        return OverlayFrame::Selected;
    if (selectionMatches(actual, desktop, false))
        return OverlayFrame::Masked;
    return OverlayFrame::Invalid;
}

QJsonArray jsonPixels(const Pixels& pixels) {
    QJsonArray array;
    for (const auto& color : pixels)
        array.append(QJsonArray{color[0], color[1], color[2]});
    return array;
}

class PasteboardRestore {
  public:
    explicit PasteboardRestore(NSPasteboard* board) : m_board(board) {}

    ~PasteboardRestore() {
        if (m_publishedRevision != m_board.changeCount)
            return;
        [m_board clearContents];
        if (m_items.count)
            [m_board writeObjects:m_items];
    }

    NSInteger prepareCapture() {
        const auto revision = m_board.changeCount;
        if (m_publishedRevision == revision)
            return revision;
        // An outside write becomes the clipboard snapshot for subsequent captures.
        NSMutableArray<NSPasteboardItem*>* copies = [NSMutableArray array];
        for (NSPasteboardItem* item in m_board.pasteboardItems) {
            auto* backup = [NSPasteboardItem new];
            for (NSString* type in item.types) {
                if (NSData* data = [item dataForType:type])
                    [backup setData:data forType:type];
            }
            [copies addObject:backup];
        }
        require(m_board.changeCount == revision, "Clipboard changed while backing it up");
        m_items = [copies copy];
        m_publishedRevision.reset();
        return revision;
    }

    void recordPublication(NSInteger revision) {
        m_publishedRevision = revision;
    }

  private:
    NSPasteboard* m_board;
    NSArray<NSPasteboardItem*>* m_items = nil;
    std::optional<NSInteger> m_publishedRevision;
};

struct ClipboardImage {
    NSData* data;
    NSInteger revision;
};

std::optional<ClipboardImage> readClipboardImage(NSPasteboard* board, NSInteger previousRevision) {
    const auto revision = board.changeCount;
    if (revision == previousRevision)
        return std::nullopt;
    const auto* types = board.types;
    // Snow Shot's promised TIFF is generated from the PNG. Wait for the PNG
    // payload when advertised so polling does not trigger a TIFF conversion.
    NSData* data = nil;
    if ([types containsObject:NSPasteboardTypePNG])
        data = [board dataForType:NSPasteboardTypePNG];
    else if ([types containsObject:NSPasteboardTypeTIFF])
        data = [board dataForType:NSPasteboardTypeTIFF];
    if (!data.length || board.changeCount != revision)
        return std::nullopt;
    return ClipboardImage{data, revision};
}

int testClipboardPublication() {
    auto* board = [NSPasteboard pasteboardWithUniqueName];
    const auto release = qScopeGuard([&] { [board releaseGlobally]; });
    const auto writeText = [&](NSString* text) {
        [board clearContents];
        require([board setString:text forType:NSPasteboardTypeString], "Could not write test text");
    };
    writeText(@"original");
    const auto originalRevision = board.changeCount;
    {
        PasteboardRestore restore(board);
        restore.prepareCapture();
    }
    require(board.changeCount == originalRevision, "Cleanup rewrote an untouched clipboard");

    auto* bytes = [@"payload" dataUsingEncoding:NSUTF8StringEncoding];
    {
        PasteboardRestore restore(board);
        const auto previous = restore.prepareCapture();
        [board declareTypes:@[ NSPasteboardTypePNG, NSPasteboardTypeTIFF ] owner:nil];
        require(board.changeCount != previous && !readClipboardImage(board, previous),
                "An image declaration without bytes was accepted");
        require([board setData:bytes forType:NSPasteboardTypePNG], "Could not write test PNG");
        const auto image = readClipboardImage(board, previous);
        require(image && [image->data isEqualToData:bytes] && image->revision == board.changeCount,
                "The published PNG payload was not read");
        require(!readClipboardImage(board, image->revision), "The previous image was accepted");
        restore.recordPublication(image->revision);
        writeText(@"copied during the run");
    }
    require([[board stringForType:NSPasteboardTypeString] isEqualToString:@"copied during the run"],
            "Cleanup overwrote a newer clipboard revision");

    {
        PasteboardRestore restore(board);
        restore.prepareCapture();
        writeText(@"latest external copy");
        const auto previous = restore.prepareCapture();
        [board declareTypes:@[ NSPasteboardTypeTIFF ] owner:nil];
        require([board setData:bytes forType:NSPasteboardTypeTIFF], "Could not write test TIFF");
        const auto image = readClipboardImage(board, previous);
        require(image && [image->data isEqualToData:bytes], "The TIFF-only payload was not read");
        restore.recordPublication(image->revision);
    }
    require([[board stringForType:NSPasteboardTypeString] isEqualToString:@"latest external copy"],
            "Cleanup did not restore the clipboard saved before capture");
    return 0;
}

bool clipboardMatches(NSData* data, Target target, const Fixture& fixture, const Frame& desktop,
                      CGRect bounds) {
    auto* image = [NSBitmapImageRep imageRepWithData:data];
    if (!image || !image.pixelsWide || !image.pixelsHigh)
        return false;
    const auto expectedSize = target == Target::Window ? fixture.targetSize() : bounds.size;
    const double sx = static_cast<double>(image.pixelsWide) / expectedSize.width;
    const double sy = static_cast<double>(image.pixelsHigh) / expectedSize.height;
    if (sx < 1.0 || std::abs(sx - sy) > .02) {
        std::cerr << "Unexpected clipboard dimensions " << image.pixelsWide << 'x'
                  << image.pixelsHigh << " for " << expectedSize.width << 'x' << expectedSize.height
                  << '\n';
        return false;
    }
    for (size_t i = 0; i < probeCount; ++i) {
        const auto point = fixture.probes()[i];
        const auto x = target == Target::Window ? image.pixelsWide / 2
                                                : std::lround((point.x - bounds.origin.x) * sx);
        const auto y = target == Target::Window ? image.pixelsHigh / 2
                                                : std::lround((point.y - bounds.origin.y) * sy);
        if (image.bitsPerSample != 8 || image.samplesPerPixel < 3 || image.samplesPerPixel > 4) {
            std::cerr << "Unexpected clipboard pixel format\n";
            return false;
        }
        NSUInteger sample[4]{};
        [image getPixel:sample atX:x y:y];
        const Color rgb{static_cast<int>(sample[0]), static_cast<int>(sample[1]),
                        static_cast<int>(sample[2])};
        const auto expected = desktop.pixels[target == Target::Window ? 0 : i];
        if (!near(rgb, expected, 1.0, 12)) {
            std::cerr << "Clipboard probe " << i << " at " << x << ',' << y << " sampled " << rgb[0]
                      << ',' << rgb[1] << ',' << rgb[2] << " expected " << expected[0] << ','
                      << expected[1] << ',' << expected[2] << '\n';
            return false;
        }
        if (target == Target::Window)
            break;
    }
    return true;
}

qint64 residentBytes(QProcess& process) {
    const auto memory = processMemory(process.processId());
    require(memory.resident > 0, "Could not measure Snow Shot resident memory");
    return memory.resident;
}

uint64_t postKey(CGKeyCode key, CGEventFlags modifiers = 0) {
    auto source = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    require(source != nullptr, "Could not create keyboard event source");
    const auto releaseSource = qScopeGuard([&] { CFRelease(source); });
    auto down = CGEventCreateKeyboardEvent(source, key, true);
    auto up = CGEventCreateKeyboardEvent(source, key, false);
    require(down && up, "Could not create keyboard events");
    const auto release = qScopeGuard([&] {
        CFRelease(down);
        CFRelease(up);
    });
    CGEventSetFlags(down, modifiers);
    CGEventSetFlags(up, modifiers);
    const auto triggerTime = mach_absolute_time();
    CGEventPost(kCGHIDEventTap, down);
    CGEventPost(kCGHIDEventTap, up);
    return triggerTime;
}
} // namespace

@interface CaptureStartupFrameObserver : NSObject <SCStreamOutput> {
  @public
    FrameQueue queue;
}
@end

@implementation CaptureStartupFrameObserver
- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sample
                   ofType:(SCStreamOutputType)type {
    Q_UNUSED(stream);
    if (type != SCStreamOutputTypeScreen)
        return;
    auto* attachments = (__bridge NSArray*)CMSampleBufferGetSampleAttachmentsArray(sample, false);
    NSDictionary* metadata = attachments.firstObject;
    NSNumber* status = metadata[SCStreamFrameInfoStatus];
    NSNumber* displayTime = metadata[SCStreamFrameInfoDisplayTime];
    CVImageBufferRef buffer = CMSampleBufferGetImageBuffer(sample);
    if (status == nil || status.integerValue != SCFrameStatusComplete || displayTime == nil ||
        buffer == nullptr || CVPixelBufferGetPixelFormatType(buffer) != kCVPixelFormatType_32BGRA ||
        CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
        return;
    const auto unlock =
        qScopeGuard([&] { CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly); });
    const auto* bytes = static_cast<const unsigned char*>(CVPixelBufferGetBaseAddress(buffer));
    const auto stride = CVPixelBufferGetBytesPerRow(buffer);
    const auto width = CVPixelBufferGetWidth(buffer);
    const auto height = CVPixelBufferGetHeight(buffer);
    if (!bytes || width == 0 || height == 0)
        return;
    Frame frame;
    // WindowServer display time, in the same mach clock as the shortcut.
    frame.displayTime = displayTime.unsignedLongLongValue;
    for (size_t i = 0; i < queue.probes.size(); ++i) {
        const auto point = queue.probes[i];
        const double x = (point.x - queue.display.origin.x) / queue.display.size.width;
        const double y = (point.y - queue.display.origin.y) / queue.display.size.height;
        const auto column =
            std::min(static_cast<size_t>(x * static_cast<double>(width)), width - 1);
        const auto row = std::min(static_cast<size_t>(y * static_cast<double>(height)), height - 1);
        const auto* pixel = bytes + row * stride + 4 * column;
        frame.pixels[i] = {pixel[2], pixel[1], pixel[0]};
    }
    const std::lock_guard lock(queue.mutex);
    queue.frames.push_back(frame);
    if (queue.frames.size() > 1024)
        queue.frames.pop_front();
}
@end

namespace {
std::optional<Frame> nextFrame(FrameQueue& queue, uint64_t after) {
    const std::lock_guard lock(queue.mutex);
    while (!queue.frames.empty() && queue.frames.front().displayTime <= after)
        queue.frames.pop_front();
    if (queue.frames.empty())
        return std::nullopt;
    auto result = queue.frames.front();
    queue.frames.pop_front();
    return result;
}

template <typename Predicate>
Frame waitForFrame(FrameQueue& queue, uint64_t after, Predicate matches, const char* failure) {
    Frame found;
    require(waitUntil(3500,
                      [&] {
                          while (auto next = nextFrame(queue, after)) {
                              if (matches(next->pixels)) {
                                  found = *next;
                                  return true;
                              }
                          }
                          return false;
                      }),
            failure);
    return found;
}

SCStream* startObserver(CGDirectDisplayID displayId, CaptureStartupFrameObserver* observer) {
    __block SCShareableContent* content = nil;
    __block NSError* shareFailure = nil;
    auto gate = dispatch_semaphore_create(0);
    [SCShareableContent
        getShareableContentExcludingDesktopWindows:NO
                               onScreenWindowsOnly:YES
                                 completionHandler:^(SCShareableContent* value, NSError* error) {
                                   content = value;
                                   shareFailure = error;
                                   dispatch_semaphore_signal(gate);
                                 }];
    require(waitUntil(5000, [&] { return dispatch_semaphore_wait(gate, DISPATCH_TIME_NOW) == 0; }),
            "Timed out listing capture displays");
    if (!content) {
        if (shareFailure)
            std::cerr << shareFailure.localizedDescription.UTF8String << '\n';
        throw std::runtime_error("Could not list capture displays");
    }
    SCDisplay* display = nil;
    for (SCDisplay* candidate in content.displays) {
        if (candidate.displayID == displayId)
            display = candidate;
    }
    require(display != nil, "Display unavailable to compositor observer");

    auto* filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:@[]];
    auto* config = [SCStreamConfiguration new];
    // Observe the whole desktop without reading full-resolution frames back to the CPU.
    config.width = 480;
    config.height = static_cast<size_t>(std::lround(480.0 * static_cast<double>(display.height) /
                                                    static_cast<double>(display.width)));
    config.pixelFormat = kCVPixelFormatType_32BGRA;
    config.colorSpaceName = kCGColorSpaceSRGB;
    config.showsCursor = NO;
    config.queueDepth = 5;
    config.minimumFrameInterval = CMTimeMake(1, 240);
    auto* stream = [[SCStream alloc] initWithFilter:filter configuration:config delegate:nil];
    NSError* outputError = nil;
    require([stream addStreamOutput:observer
                               type:SCStreamOutputTypeScreen
                 sampleHandlerQueue:dispatch_queue_create("capture-startup-observer",
                                                          DISPATCH_QUEUE_SERIAL)
                              error:&outputError],
            "Could not register compositor observer");

    __block NSError* startFailure = nil;
    auto started = dispatch_semaphore_create(0);
    [stream startCaptureWithCompletionHandler:^(NSError* error) {
      startFailure = error;
      dispatch_semaphore_signal(started);
    }];
    require(
        waitUntil(5000, [&] { return dispatch_semaphore_wait(started, DISPATCH_TIME_NOW) == 0; }),
        "Timed out starting compositor observer");
    if (startFailure) {
        std::cerr << startFailure.localizedDescription.UTF8String << '\n';
        throw std::runtime_error("Could not start compositor observer");
    }
    return stream;
}

struct ObservedDisplay {
    explicit ObservedDisplay(CGDirectDisplayID displayId) : id(displayId), fixture(displayId) {
        observer = [CaptureStartupFrameObserver new];
        observer->queue.display = CGDisplayBounds(id);
        observer->queue.probes = fixture.probes();
        stream = startObserver(id, observer);
    }

    ~ObservedDisplay() {
        [stream stopCaptureWithCompletionHandler:nil];
    }

    Frame waitForDesktop(uint64_t after, const char* failure) {
        const auto colors = fixture.colors();
        return waitForFrame(
            observer->queue, after,
            [&](const Pixels& pixels) { return desktopMatches(pixels, colors); }, failure);
    }

    CGDirectDisplayID id;
    Fixture fixture;
    CaptureStartupFrameObserver* observer = nil;
    SCStream* stream = nil;
};

struct DisplayObservation {
    Frame desktop;
    Frame first;
    std::optional<Pixels> changed;
    bool complete = false;
    bool lateSelection = false;

    void verify(FrameQueue& queue, RevealExpectation expectation) {
        auto previous = first.pixels;
        auto mask = classifyOverlay(previous, desktop.pixels);
        complete = expectation.acceptsFirst(mask);
        while (auto later = nextFrame(queue, first.displayTime)) {
            if (desktopMatches(later->pixels, previous))
                continue;
            const auto nextMask = classifyOverlay(later->pixels, desktop.pixels);
            if (!expectation.allowsChange(mask, nextMask)) {
                changed = later->pixels;
                break;
            }
            lateSelection = true;
            previous = later->pixels;
            mask = nextMask;
        }
    }
};

int testDisplayObservation() {
    Pixels desktop;
    desktop.fill({200, 160, 120});
    Pixels masked;
    masked.fill({100, 80, 60});
    auto selected = masked;
    std::copy_n(desktop.begin(), 4, selected.begin());
    const auto observe = [&](RevealExpectation expectation, const Pixels& last) {
        FrameQueue queue;
        queue.frames = {{2, masked}, {3, selected}, {4, last}};
        DisplayObservation observation;
        observation.desktop = {0, desktop};
        observation.first = {1, masked};
        observation.verify(queue, expectation);
        return observation;
    };
    const auto late = observe({true, true}, selected);
    require(late.complete && late.lateSelection && !late.changed,
            "a timed-out target may appear once over the captured desktop");
    require(!observe({true, false}, selected).complete,
            "a fast selector must highlight the target immediately");
    require(observe({false, true}, selected).changed.has_value(),
            "a timeout must not authorize a highlight on a secondary display");
    auto changed = selected;
    changed.back() = desktop.back();
    require(observe({true, true}, masked).changed.has_value() &&
                observe({true, true}, changed).changed.has_value(),
            "the highlight and frozen background must remain stable after late selection");
    return 0;
}

void writeConfig(const QString& directory, const QString& mode, Target target,
                 const QString& history) {
    QFile config(QDir(directory).filePath(QStringLiteral("config.json")));
    require(config.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "Could not write fixture settings");
    const auto shortcut = target == Target::Window    ? QStringLiteral("screenshot_focused_window")
                          : target == Target::Monitor ? QStringLiteral("screenshot_full_screen")
                                                      : QStringLiteral("screenshot");
    const QJsonObject settings{
        {QStringLiteral("storage"), QJsonObject{{QStringLiteral("schema_version"), 11}}},
        {QStringLiteral("global_shortcuts"),
         QJsonObject{{shortcut, QJsonArray{QStringLiteral("Meta+Alt+Shift+9")}},
                     {QStringLiteral("screenshot_copy"), QJsonArray{}},
                     {QStringLiteral("pin_clipboard_content"), QJsonArray{}},
                     {QStringLiteral("restore_last_closed_windows"), QJsonArray{}}}},
        {QStringLiteral("updates"),
         QJsonObject{{QStringLiteral("mode"), QStringLiteral("manual")}}},
        {QStringLiteral("capture_history"),
         QJsonObject{{QStringLiteral("retention_mode"), history}}},
        {QStringLiteral("screenshot_selection"),
         QJsonObject{{QStringLiteral("smart_selection"), mode}}}};
    const auto encoded = QJsonDocument(settings).toJson();
    require(config.write(encoded) == encoded.size(), "Could not write fixture settings");
}

int run(const QCommandLineParser& parser) {
    const auto validateApp = [](const QString& path) {
        const QFileInfo app(path);
        require(app.isFile() && app.isExecutable(), "Expected a deployed Snow Shot executable");
        require(!app.dir().exists(QStringLiteral("__data_directory")),
                "The benchmark needs a bundle without a portable data directory");
        return app.absoluteFilePath();
    };
    const QString appPath = validateApp(parser.value(QStringLiteral("app")));
    const auto targetName = parser.value(QStringLiteral("target"));
    require(targetName == u"overlay" || targetName == u"monitor" || targetName == u"window",
            "Expected --target overlay, monitor or window");
    const auto target = targetName == u"monitor"  ? Target::Monitor
                        : targetName == u"window" ? Target::Window
                                                  : Target::Overlay;
    const auto history = parser.value(QStringLiteral("history"));
    require(history == u"disabled" || history == u"full", "Expected --history disabled or full");
    const QString comparison = parser.value(QStringLiteral("compare-app"));
    const QString candidatePath = comparison.isEmpty() ? QString{} : validateApp(comparison);
    const QString compareSetting = parser.value(QStringLiteral("compare-env"));
    const auto separator = compareSetting.indexOf(u'=');
    require(compareSetting.isEmpty() || separator > 0, "Expected --compare-env NAME=VALUE");
    const bool compare = !comparison.isEmpty() || !compareSetting.isEmpty();
    const auto mode = parser.value(QStringLiteral("mode"));
    const bool smartSelection = mode != QStringLiteral("disabled");
    require(mode == QStringLiteral("window_sub_element") || mode == QStringLiteral("window") ||
                !smartSelection,
            "Unknown smart selection mode");
    const auto launches = parser.value(QStringLiteral("launches")).toInt();
    const auto captures = parser.value(QStringLiteral("captures")).toInt();
    const auto startupMs = parser.value(QStringLiteral("startup-ms")).toInt();
    const auto settleMs = parser.value(QStringLiteral("settle-ms")).toInt();
    const auto idleMs = parser.value(QStringLiteral("idle-ms")).toInt();
    require(launches > 0 && captures > 0 && startupMs > 0 && settleMs >= 0 && idleMs > 0,
            "Invalid capture count or timing argument");
    require(CGPreflightScreenCaptureAccess() && CGPreflightPostEventAccess(),
            "The benchmark needs Screen Recording and keyboard-event permission");

    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSRunningApplication* previousApp = NSWorkspace.sharedWorkspace.frontmostApplication;
    const auto restoreActive = qScopeGuard([&] {
        if (target == Target::Window)
            [previousApp activateWithOptions:0];
    });
    auto* board = target == Target::Overlay ? nil : NSPasteboard.generalPasteboard;
    std::optional<PasteboardRestore> restoreClipboard;
    if (board)
        restoreClipboard.emplace(board);
    uint32_t count = 0;
    require(CGGetActiveDisplayList(0, nullptr, &count) == kCGErrorSuccess && count > 0,
            "Could not count active displays");
    const bool multiDisplay = parser.isSet(QStringLiteral("multi-display"));
    require(count == (multiDisplay ? 2u : 1u),
            "Use one active display, or enable --multi-display for two active displays");
    std::vector<CGDirectDisplayID> displayIds(count);
    uint32_t listed = 0;
    require(CGGetActiveDisplayList(count, displayIds.data(), &listed) == kCGErrorSuccess &&
                listed == count,
            "Could not list active displays");
    const auto cursorEvent = CGEventCreate(nullptr);
    require(cursorEvent != nullptr, "Could not read the cursor position");
    const auto cursor = CGEventGetLocation(cursorEvent);
    CFRelease(cursorEvent);
    const auto restoreCursor = qScopeGuard([&] { CGWarpMouseCursorPosition(cursor); });

    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShot"));
    QCoreApplication::setApplicationName(QStringLiteral("snow_shot-e2e-") + id);
    QDir profile(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));
    require(!profile.exists() && QDir().mkpath(profile.path()),
            "Could not create isolated profile");
    const auto removeProfile = qScopeGuard([&] { profile.removeRecursively(); });

    std::vector<std::unique_ptr<ObservedDisplay>> displays;
    displays.reserve(displayIds.size());
    for (const auto displayId : displayIds)
        displays.push_back(std::make_unique<ObservedDisplay>(displayId));
    // A stream can start with no complete frame until the desktop changes.
    const auto startTime = mach_absolute_time();
    for (const auto& display : displays)
        display->fixture.recolor(3);
    for (const auto& display : displays)
        display->waitForDesktop(startTime, "Fixture did not reach a display");

    auto writeRow = [](const QJsonObject& row) {
        std::cout << QJsonDocument(row).toJson(QJsonDocument::Compact).constData() << std::endl;
    };

    for (int launch = 0; launch < launches; ++launch) {
        writeConfig(profile.path(), mode, target, history);
        QProcess child;
        child.setStandardOutputFile(QProcess::nullDevice());
        child.setStandardErrorFile(parser.value(QStringLiteral("child-log")), QIODevice::Append);
        const bool insidePair = launch % 4 == 1 || launch % 4 == 2;
        const bool candidate = compare && (insidePair != ((launch / 4) % 2 != 0));
        const auto arm = candidate ? QStringLiteral("candidate") : QStringLiteral("baseline");
        auto environment = QProcessEnvironment::systemEnvironment();
        if (candidate && !compareSetting.isEmpty())
            environment.insert(compareSetting.left(separator), compareSetting.mid(separator + 1));
        const auto tracePath = profile.filePath(QStringLiteral("capture-%1.jsonl").arg(launch));
        if (target == Target::Overlay && smartSelection)
            environment.insert(QStringLiteral("SNOW_SHOT_CAPTURE_PERF_TRACE"), tracePath);
        child.setProcessEnvironment(environment);
        child.start(candidate && !candidatePath.isEmpty() ? candidatePath : appPath,
                    {QStringLiteral("--autostart"), QStringLiteral("--e2e-instance-id=") + id});
        const auto stop = qScopeGuard([&] {
            child.terminate();
            if (!child.waitForFinished(1000)) {
                child.kill();
                child.waitForFinished(1000);
            }
        });
        require(child.waitForStarted(3500), "Could not start Snow Shot");
        settle(startupMs);
        const auto idleBefore = residentBytes(child);
        const auto idleBeforeFootprint = processMemory(child.processId()).footprint;
        for (int capture = 0; capture < captures; ++capture) {
            @autoreleasepool {
                const auto preferred = static_cast<size_t>(capture) % displays.size();
                // Move the cursor only while the overlay is closed. Input during the capture
                // would initiate a separate smart-selection update.
                CGWarpMouseCursorPosition(displays[preferred]->fixture.cursor());
                const auto recolorTime = mach_absolute_time();
                // Adjacent baseline/candidate launches see the same fixture and input delay.
                const auto palette = (launch / 2 + capture) % 4;
                std::vector<DisplayObservation> observations(displays.size());
                // Use a different palette on the second display to detect swapped sources.
                for (size_t index = 0; index < displays.size(); ++index) {
                    displays[index]->fixture.raise();
                    displays[index]->fixture.recolor(palette + static_cast<int>(index));
                }
                for (size_t index = 0; index < displays.size(); ++index) {
                    observations[index].desktop = displays[index]->waitForDesktop(
                        recolorTime, "New capture fixture did not reach a display");
                }
                if (target == Target::Window) {
                    if (multiDisplay)
                        displays[preferred]->fixture.raise();
                    [NSApp activate];
                    require(waitUntil(500,
                                      [] {
                                          return NSWorkspace.sharedWorkspace.frontmostApplication
                                                     .processIdentifier ==
                                                 NSProcessInfo.processInfo.processIdentifier;
                                      }),
                            "The window fixture could not become frontmost");
                }
                settle(25 + ((launch / 2) * 13 + capture * 23) % 37);
                const auto changeCount = restoreClipboard ? restoreClipboard->prepareCapture() : 0;
                capturePeak = {};
                capturePid = child.processId();
                const auto endMemorySampling = qScopeGuard([] { capturePid = 0; });
                sampleCaptureMemory();
                const auto trigger = postKey(shortcutKey, shortcutModifiers);
                if (restoreClipboard) {
                    require(waitUntil(5000, [&] { return board.changeCount != changeCount; }),
                            "Direct screenshot did not publish to the clipboard");
                    const auto publication = mach_absolute_time();
                    std::optional<ClipboardImage> clipboardImage;
                    require(waitUntil(1000,
                                      [&] {
                                          clipboardImage = readClipboardImage(board, changeCount);
                                          return clipboardImage.has_value();
                                      }),
                            "Clipboard image data was not available");
                    const auto publishedImage = mach_absolute_time();
                    sampleCaptureMemory();
                    capturePid = 0;
                    const auto correct = clipboardMatches(
                        clipboardImage->data, target, displays[preferred]->fixture,
                        observations[preferred].desktop, CGDisplayBounds(displays[preferred]->id));
                    if (correct)
                        restoreClipboard->recordPublication(clipboardImage->revision);
                    writeRow(
                        {{QStringLiteral("launch"), launch + 1},
                         {QStringLiteral("capture"), capture + 1},
                         {QStringLiteral("arm"), arm},
                         {QStringLiteral("mode"), targetName},
                         {QStringLiteral("trigger_ticks"), static_cast<qint64>(trigger)},
                         {QStringLiteral("latency_ms"),
                          millisecondsBetween(trigger, publishedImage)},
                         {QStringLiteral("pasteboard_change_ms"),
                          millisecondsBetween(trigger, publication)},
                         {QStringLiteral("first_frame_ok"), correct},
                         {QStringLiteral("capture_peak_resident_bytes"), capturePeak.resident},
                         {QStringLiteral("capture_peak_footprint_bytes"), capturePeak.footprint},
                         {QStringLiteral("process_peak_footprint_bytes"),
                          capturePeak.peakFootprint}});
                    require(correct, "Incorrect direct screenshot, check clipboard pixels");
                    settle(settleMs);
                    continue;
                }
                for (size_t index = 0; index < displays.size(); ++index) {
                    auto& observation = observations[index];
                    observation.first = waitForFrame(
                        displays[index]->observer->queue, trigger,
                        [&](const Pixels& pixels) {
                            return !desktopMatches(pixels, observation.desktop.pixels);
                        },
                        "Screenshot overlay did not reach a display");
                }
                // Verify that each overlay remains frozen as its desktop changes underneath.
                for (size_t index = 0; index < displays.size(); ++index)
                    displays[index]->fixture.recolor(palette + static_cast<int>(index) + 2);
                settle(70);
                // A comparison binary without tracing keeps the strict first-frame contract.
                QJsonObject trace;
                bool expired = false;
                if (smartSelection && QFile::exists(tracePath)) {
                    require(waitUntil(3500,
                                      [&] {
                                          return capture_startup::traceLineCount(tracePath) >
                                                 capture;
                                      }),
                            "Capture trace sample timed out");
                    trace = capture_startup::readTraceLine(tracePath, capture + 1);
                    expired = capture_startup::selectionWaitExpired(trace);
                }
                for (size_t index = 0; index < displays.size(); ++index) {
                    observations[index].verify(displays[index]->observer->queue,
                                               {index == preferred && smartSelection, expired});
                }
                const bool complete =
                    std::ranges::all_of(observations, &DisplayObservation::complete);
                const bool frozen = std::ranges::none_of(observations, [](const auto& observation) {
                    return observation.changed.has_value();
                });
                sampleCaptureMemory();
                capturePid = 0;
                const auto escape = postKey(kVK_Escape);
                for (const auto& display : displays)
                    display->waitForDesktop(escape, "Escape did not close every overlay");

                const auto& selected = observations[preferred];
                QJsonObject row{
                    {QStringLiteral("launch"), launch + 1},
                    {QStringLiteral("capture"), capture + 1},
                    {QStringLiteral("arm"), arm},
                    {QStringLiteral("mode"), mode},
                    {QStringLiteral("trigger_ticks"), static_cast<qint64>(trigger)},
                    {QStringLiteral("first_frame_ticks"),
                     static_cast<qint64>(selected.first.displayTime)},
                    {QStringLiteral("latency_ms"),
                     millisecondsBetween(trigger, selected.first.displayTime)},
                    {QStringLiteral("capture_peak_resident_bytes"), capturePeak.resident},
                    {QStringLiteral("capture_peak_footprint_bytes"), capturePeak.footprint},
                    {QStringLiteral("process_peak_footprint_bytes"), capturePeak.peakFootprint},
                    {QStringLiteral("first_frame_ok"), complete && frozen},
                    {QStringLiteral("selection_wait_expired"), expired},
                    {QStringLiteral("reveal_late_selection"), selected.lateSelection},
                    {QStringLiteral("selection_and_capture_ok"), complete},
                    {QStringLiteral("frozen_ok"), frozen},
                    {QStringLiteral("changed_pixels"),
                     selected.changed ? jsonPixels(*selected.changed) : QJsonArray{}},
                    {QStringLiteral("first_frame_pixels"), jsonPixels(selected.first.pixels)},
                    {QStringLiteral("desktop_pixels"), jsonPixels(selected.desktop.pixels)}};
                if (!trace.isEmpty())
                    row.insert(QStringLiteral("trace"), trace);
                if (multiDisplay) {
                    QJsonArray displayResults;
                    for (size_t index = 0; index < displays.size(); ++index) {
                        const auto& observation = observations[index];
                        displayResults.append(QJsonObject{
                            {QStringLiteral("id"), static_cast<qint64>(displays[index]->id)},
                            {QStringLiteral("preferred"), index == preferred},
                            {QStringLiteral("latency_ms"),
                             millisecondsBetween(trigger, observation.first.displayTime)},
                            {QStringLiteral("first_frame_ok"),
                             observation.complete && !observation.changed},
                            {QStringLiteral("changed_pixels"),
                             observation.changed ? jsonPixels(*observation.changed) : QJsonArray{}},
                            {QStringLiteral("first_frame_pixels"),
                             jsonPixels(observation.first.pixels)},
                            {QStringLiteral("desktop_pixels"),
                             jsonPixels(observation.desktop.pixels)},
                        });
                    }
                    row.insert(QStringLiteral("displays"), displayResults);
                }
                writeRow(row);
                require(complete && frozen, "Incorrect first frame, see pixel probes");
                settle(settleMs);
            }
        }
        settle(idleMs);
        const auto idleAfter = residentBytes(child);
        const auto idleAfterFootprint = processMemory(child.processId()).footprint;
        settle(150);
        writeRow({{QStringLiteral("launch"), launch + 1},
                  {QStringLiteral("arm"), arm},
                  {QStringLiteral("idle_before_bytes"), idleBefore},
                  {QStringLiteral("idle_after_bytes"), idleAfter},
                  {QStringLiteral("idle_before_footprint_bytes"), idleBeforeFootprint},
                  {QStringLiteral("idle_after_footprint_bytes"), idleAfterFootprint},
                  {QStringLiteral("process_peak_footprint_bytes"),
                   processMemory(child.processId()).peakFootprint},
                  {QStringLiteral("idle_after_confirmation_bytes"), residentBytes(child)}});
    }
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        QCoreApplication app(argc, argv);
        QCommandLineParser parser;
        parser.setApplicationDescription(QStringLiteral(
            "Native macOS screenshot startup benchmark using WindowServer display timestamps"));
        parser.addHelpOption();
        parser.addOption(
            {QStringLiteral("self-test"), QStringLiteral("Run display probe self-tests.")});
        parser.addOption({QStringLiteral("app"), QStringLiteral("Deployed Snow Shot executable."),
                          QStringLiteral("path")});
        parser.addOption({QStringLiteral("compare-app"),
                          QStringLiteral("Alternate executables in balanced ABBA and BAAB blocks."),
                          QStringLiteral("path")});
        parser.addOption({QStringLiteral("multi-display"),
                          QStringLiteral("Validate the first frame on every active display.")});
        parser.addOption({QStringLiteral("compare-env"),
                          QStringLiteral("Set a child environment variable in the candidate arm."),
                          QStringLiteral("name=value")});
        parser.addOption({QStringLiteral("child-log"), QStringLiteral("Snow Shot stderr."),
                          QStringLiteral("path"), QProcess::nullDevice()});
        parser.addOption({QStringLiteral("mode"), QStringLiteral("Smart-selection mode."),
                          QStringLiteral("mode"), QStringLiteral("window_sub_element")});
        parser.addOption({QStringLiteral("target"), QStringLiteral("Capture target."),
                          QStringLiteral("target"), QStringLiteral("overlay")});
        parser.addOption({QStringLiteral("history"), QStringLiteral("Capture history mode."),
                          QStringLiteral("mode"), QStringLiteral("full")});
        parser.addOption({QStringLiteral("launches"), QStringLiteral("Fresh process count."),
                          QStringLiteral("count"), QStringLiteral("12")});
        parser.addOption({QStringLiteral("captures"), QStringLiteral("Captures per process."),
                          QStringLiteral("count"), QStringLiteral("4")});
        parser.addOption({QStringLiteral("startup-ms"), QStringLiteral("Startup settling time."),
                          QStringLiteral("ms"), QStringLiteral("1800")});
        parser.addOption({QStringLiteral("settle-ms"), QStringLiteral("Time between captures."),
                          QStringLiteral("ms"), QStringLiteral("400")});
        parser.addOption({QStringLiteral("idle-ms"),
                          QStringLiteral("Settling time before final RSS."), QStringLiteral("ms"),
                          QStringLiteral("2800")});
        QCommandLineOption testClipboard(QStringLiteral("test-clipboard"));
        testClipboard.setFlags(QCommandLineOption::HiddenFromHelp);
        parser.addOption(testClipboard);
        parser.process(app);
        try {
            if (parser.isSet(QStringLiteral("self-test")))
                return testDisplayObservation();
            if (parser.isSet(testClipboard))
                return testClipboardPublication();
            return run(parser);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
}
