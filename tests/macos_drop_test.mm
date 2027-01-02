// Native macOS drag-and-drop coverage: the URL and pasteboard helpers without
// a window, then KumikoView NSDraggingDestination methods with a fake
// NSDraggingInfo and private pasteboards for files, text, both, refusal,
// copy-only masks, failed and oversized reads, draggingEnded cleanup,
// window closure during enter and drop, and a second drag afterwards.

#import <Cocoa/Cocoa.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/drop_utils.h"
#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/drop.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"
#include "kumikokit/window.h"
#include "platform/macos/macos_drop.h"

namespace {

using namespace kumiko;

constexpr int kSkipped = 77;
std::atomic<int> g_failures{0};

#define CHECK(cond)                                               \
  do {                                                            \
    if (!(cond)) {                                                \
      g_failures.fetch_add(1);                                    \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                             \
  } while (0)

struct Event {
  std::string action;
  kumiko::Point position;
  bool files = false;
  bool text = false;
  DropKind kind = DropKind::None;
  std::vector<std::string> dropped_files;
  std::string dropped_text;
};

class DropView final : public View {
 public:
  explicit DropView(std::vector<Event>* log) : log_(log) {}

  DropKind accept = DropKind::None;
  std::function<void()> on_enter_action;
  std::function<void()> on_drop_action;

  DropKind accepts_drop(const DragInfo&) const override { return accept; }

  void on_drag_enter(const DragInfo& info) override {
    record("enter", info);
    if (on_enter_action) on_enter_action();
  }

  void on_drag_move(const DragInfo& info) override { record("move", info); }

  void on_drag_leave() override {
    Event event;
    event.action = "leave";
    if (log_) log_->push_back(std::move(event));
  }

  void on_drop(const DropEvent& drop) override {
    if (log_) {
      Event event;
      event.action = "drop";
      event.position = drop.position;
      event.kind = drop.kind;
      event.dropped_files = drop.files;
      event.dropped_text = drop.text;
      log_->push_back(std::move(event));
    }
    if (on_drop_action) on_drop_action();
  }

 private:
  void record(const char* action, const DragInfo& info) {
    if (!log_) return;
    Event event;
    event.action = action;
    event.position = info.position;
    event.files = info.files;
    event.text = info.text;
    log_->push_back(std::move(event));
  }

  std::vector<Event>* log_ = nullptr;
};

class RawDelegate final : public WindowDelegate {
 public:
  void on_paint(Canvas&) override {}
  DropKind on_drag(const DragInfo& info) override {
    last_drag = info;
    ++drag_calls;
    if (info.position.x > 250.0f) return DropKind::None;
    return DropKind::Files;
  }
  void on_drag_leave() override { ++leaves; }
  void on_drop(const DropEvent& event) override {
    dropped = event;
    ++drops;
  }

  DragInfo last_drag;
  DropEvent dropped;
  int drag_calls = 0;
  int leaves = 0;
  int drops = 0;
};

std::string sequence(const std::vector<Event>& log) {
  std::string out;
  for (const Event& event : log) {
    if (!out.empty()) out += ",";
    out += event.action;
  }
  return out;
}

bool near(float a, float b, float tolerance = 0.05f) {
  return std::fabs(a - b) <= tolerance;
}

bool event_at(const Event& event, const char* action, float x, float y) {
  return event.action == action && near(event.position.x, x) &&
         near(event.position.y, y);
}

}  // namespace

@interface FakeDraggingInfo : NSObject {
 @public
  NSPasteboard* pasteboard_;
  NSPoint location_;
  NSDragOperation mask_;
}
- (NSPasteboard*)draggingPasteboard;
- (NSPoint)draggingLocation;
- (NSDragOperation)draggingSourceOperationMask;
- (NSWindow*)draggingDestinationWindow;
- (id)draggingSource;
- (NSInteger)draggingSequenceNumber;
- (void)slideDraggedImageTo:(NSPoint)screenPoint;
@end

@implementation FakeDraggingInfo
- (NSPasteboard*)draggingPasteboard {
  return pasteboard_;
}
- (NSPoint)draggingLocation {
  return location_;
}
- (NSDragOperation)draggingSourceOperationMask {
  return mask_;
}
- (NSWindow*)draggingDestinationWindow {
  return nil;
}
- (id)draggingSource {
  return nil;
}
- (NSInteger)draggingSequenceNumber {
  return 1;
}
- (void)slideDraggedImageTo:(NSPoint)screenPoint {
  (void)screenPoint;
}
@end

@interface FakePasteboard : NSObject {
 @public
  BOOL files_;
  BOOL text_;
  BOOL fail_files_;
  BOOL fail_text_;
  NSString* string_;
}
@end

@implementation FakePasteboard
- (NSPasteboardType)availableTypeFromArray:(NSArray<NSPasteboardType>*)types {
  for (NSPasteboardType type in types) {
    if ([type isEqualToString:NSPasteboardTypeFileURL] && files_) return type;
    if ([type isEqualToString:NSPasteboardTypeString] && text_) return type;
  }
  return nil;
}
- (NSString*)stringForType:(NSPasteboardType)type {
  if ([type isEqualToString:NSPasteboardTypeString] && text_ && !fail_text_)
    return string_;
  return nil;
}
- (NSArray*)readObjectsForClasses:(NSArray<Class>*)classes
                          options:(NSDictionary*)options {
  (void)classes;
  (void)options;
  if (fail_files_) return @[];
  return @[];
}
@end

namespace {

NSWindow* find_window(const char* title) {
  NSString* wanted = [NSString stringWithUTF8String:title];
  for (NSWindow* window in [NSApp windows]) {
    if (window.visible && [[window title] isEqualToString:wanted])
      return window;
  }
  return nil;
}

NSPasteboard* make_drag_pasteboard(NSArray<NSURL*>* urls, NSString* text) {
  NSPasteboard* pasteboard = [NSPasteboard pasteboardWithUniqueName];
  [pasteboard clearContents];
  NSMutableArray<NSPasteboardItem*>* items = [NSMutableArray array];
  BOOL text_added = NO;
  for (NSURL* url in urls) {
    NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
    NSString* value = [url absoluteString];
    if (value) {
      [item setString:value forType:NSPasteboardTypeFileURL];
      if (text && !text_added) {
        [item setString:text forType:NSPasteboardTypeString];
        text_added = YES;
      }
      [items addObject:item];
    }
  }
  if (text && !text_added) {
    NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
    [item setString:text forType:NSPasteboardTypeString];
    [items addObject:item];
  }
  [pasteboard writeObjects:items];
  return pasteboard;
}

NSPasteboard* make_files_pasteboard(NSArray<NSURL*>* urls) {
  return make_drag_pasteboard(urls, nil);
}

NSPasteboard* make_text_pasteboard(NSString* text) {
  return make_drag_pasteboard(@[], text);
}

NSPasteboard* make_both_pasteboard(NSArray<NSURL*>* urls, NSString* text) {
  return make_drag_pasteboard(urls, text);
}

NSPoint window_point_for(NSView* view, float x, float y) {
  return [view convertPoint:NSMakePoint(x, y) toView:nil];
}

NSDragOperation drag_enter(id<NSDraggingDestination> destination,
                           NSPasteboard* pasteboard, NSPoint location,
                           NSDragOperation mask) {
  FakeDraggingInfo* info = [[FakeDraggingInfo alloc] init];
  info->pasteboard_ = pasteboard;
  info->location_ = location;
  info->mask_ = mask;
  return [destination draggingEntered:(id<NSDraggingInfo>)info];
}

NSDragOperation drag_update(id<NSDraggingDestination> destination,
                            NSPasteboard* pasteboard, NSPoint location,
                            NSDragOperation mask) {
  FakeDraggingInfo* info = [[FakeDraggingInfo alloc] init];
  info->pasteboard_ = pasteboard;
  info->location_ = location;
  info->mask_ = mask;
  return [destination draggingUpdated:(id<NSDraggingInfo>)info];
}

void drag_exit(id<NSDraggingDestination> destination,
               NSPasteboard* pasteboard, NSPoint location,
               NSDragOperation mask) {
  FakeDraggingInfo* info = [[FakeDraggingInfo alloc] init];
  info->pasteboard_ = pasteboard;
  info->location_ = location;
  info->mask_ = mask;
  [destination draggingExited:(id<NSDraggingInfo>)info];
}

void drag_end(id<NSDraggingDestination> destination,
              NSPasteboard* pasteboard, NSPoint location,
              NSDragOperation mask) {
  FakeDraggingInfo* info = [[FakeDraggingInfo alloc] init];
  info->pasteboard_ = pasteboard;
  info->location_ = location;
  info->mask_ = mask;
  [destination draggingEnded:(id<NSDraggingInfo>)info];
}

BOOL prepare_drop(id<NSDraggingDestination> destination,
                  NSPasteboard* pasteboard, NSPoint location,
                  NSDragOperation mask) {
  FakeDraggingInfo* info = [[FakeDraggingInfo alloc] init];
  info->pasteboard_ = pasteboard;
  info->location_ = location;
  info->mask_ = mask;
  return [destination prepareForDragOperation:(id<NSDraggingInfo>)info];
}

BOOL perform_drop(id<NSDraggingDestination> destination,
                  NSPasteboard* pasteboard, NSPoint location,
                  NSDragOperation mask) {
  FakeDraggingInfo* info = [[FakeDraggingInfo alloc] init];
  info->pasteboard_ = pasteboard;
  info->location_ = location;
  info->mask_ = mask;
  return [destination performDragOperation:(id<NSDraggingInfo>)info];
}

int drop_failures() { return g_failures.load(); }

std::unique_ptr<Widget> make_widget(const char* title, DropKind accept,
                                    std::vector<Event>* log,
                                    DropView** out_view) {
  WindowDesc desc;
  desc.title = title;
  desc.width = 360;
  desc.height = 240;
  auto widget = Widget::create(desc);
  if (!widget) return nullptr;
  auto view = std::make_unique<DropView>(log);
  view->accept = accept;
  view->set_bounds({10, 20, 240, 180});
  DropView* raw = widget->root().add_child(std::move(view));
  if (out_view) *out_view = raw;
  widget->show();
  return widget;
}

NSString* make_temp_directory(NSString* prefix) {
  NSString* directory = [NSTemporaryDirectory()
      stringByAppendingPathComponent:
          [NSString stringWithFormat:@"%@-%@", prefix,
                                     [[NSUUID UUID] UUIDString]]];
  [[NSFileManager defaultManager] createDirectoryAtPath:directory
     withIntermediateDirectories:YES attributes:nil error:nil];
  char resolved[PATH_MAX];
  if (realpath([directory fileSystemRepresentation], resolved)) {
    NSString* path = [NSString stringWithUTF8String:resolved];
    if (path) return path;
  }
  return directory;
}

NSMutableArray<NSURL*>* make_temp_files(NSString* directory,
                                       NSMutableArray<NSString*>** paths_out) {
  const char* non_latin =
      "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E %.txt";
  NSArray<NSString*>* names = @[
    @"two words.txt", @"100%.txt",
    [NSString stringWithUTF8String:non_latin]
  ];
  NSMutableArray<NSURL*>* urls = [NSMutableArray array];
  NSMutableArray<NSString*>* paths = [NSMutableArray array];
  for (NSString* name in names) {
    NSString* path = [directory stringByAppendingPathComponent:name];
    [[NSData data] writeToFile:path options:0 error:nil];
    [paths addObject:path];
    [urls addObject:[NSURL fileURLWithPath:path]];
  }
  if (paths_out) *paths_out = paths;
  return urls;
}

void test_helpers() {
  NSString* base = make_temp_directory(@"kk-drop-helpers");
  NSMutableArray<NSString*>* paths = nil;
  NSMutableArray<NSURL*>* urls = make_temp_files(base, &paths);
  NSURL* reference = [[urls lastObject] fileReferenceURL];
  CHECK(reference != nil);

  NSMutableArray* input = [NSMutableArray array];
  [input addObject:urls[0]];
  [input addObject:urls[1]];
  [input addObject:reference ? reference : urls[2]];
  [input addObject:[NSURL URLWithString:@"https://example.test/a"]];

  const std::vector<std::string> files =
      macos_drop::files_from_urls((NSArray<NSURL*>*)input);
  CHECK(files.size() == 3);
  if (files.size() == 3) {
    CHECK(files[0] == std::string([urls[0] fileSystemRepresentation]));
    CHECK(files[1] == std::string([urls[1] fileSystemRepresentation]));
    CHECK(files[2] == std::string([urls[2] fileSystemRepresentation]));
  }
  CHECK(macos_drop::files_from_urls(nil).empty());

  const char* text_utf8 =
      "h\xC3\xA9llo \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 "
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
  NSString* text = [NSString stringWithUTF8String:text_utf8];
  NSPasteboard* pasteboard = make_text_pasteboard(text);
  std::string out;
  CHECK(macos_drop::text_from_pasteboard(pasteboard, out));
  CHECK(out == text_utf8);

  [[NSFileManager defaultManager] removeItemAtPath:base error:nil];
}

bool test_normal_drops() {
  const char* text_utf8 =
      "h\xC3\xA9llo \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 "
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";

  NSString* base = make_temp_directory(@"kk-drop-main");
  NSMutableArray<NSString*>* paths = nil;
  NSMutableArray<NSURL*>* urls = make_temp_files(base, &paths);
  NSString* text = [NSString stringWithUTF8String:text_utf8];

  std::vector<Event> log;
  DropView* view = nullptr;
  auto widget = make_widget("kk drop main", DropKind::Files, &log, &view);
  if (!widget) {
    [[NSFileManager defaultManager] removeItemAtPath:base error:nil];
    std::printf("no display, skipped\n");
    return false;
  }
  NSWindow* window = find_window("kk drop main");
  CHECK(window != nil);
  NSView* content = window ? window.contentView : nil;
  CHECK(content != nil);
  if (!window || !content) {
    [[NSFileManager defaultManager] removeItemAtPath:base error:nil];
    // Avoid AppKit terminating the process during widget teardown outside
    // a running event loop; the process exits immediately afterwards.
    (void)widget.release();
    return true;
  }
  id<NSDraggingDestination> destination =
      (id<NSDraggingDestination>)content;
  NSArray* types = [content registeredDraggedTypes];
  CHECK([types containsObject:NSPasteboardTypeFileURL]);
  CHECK([types containsObject:NSPasteboardTypeString]);
  CHECK([destination wantsPeriodicDraggingUpdates] == NO);

  const NSPoint enter_location = window_point_for(content, 60, 70);
  const NSPoint move_location = window_point_for(content, 80, 90);

  // Files with spaces, percent signs and non-Latin names.
  {
    log.clear();
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(log.size() == 1);
    if (log.size() == 1) {
      CHECK(event_at(log[0], "enter", 50, 50));
      CHECK(log[0].files && !log[0].text);
    }
    CHECK(drag_update(destination, pasteboard, move_location,
                      NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(log.size() == 2);
    if (log.size() == 2) CHECK(event_at(log[1], "move", 70, 70));
    CHECK(prepare_drop(destination, pasteboard, move_location,
                       NSDragOperationCopy));
    CHECK(perform_drop(destination, pasteboard, move_location,
                       NSDragOperationCopy));
    CHECK(log.size() == 3);
    if (log.size() == 3) {
      CHECK(log[2].action == "drop" && log[2].kind == DropKind::Files);
      CHECK(event_at(log[2], "drop", 70, 70));
      const std::vector<std::string> expected = {
          std::string([paths[0] fileSystemRepresentation]),
          std::string([paths[1] fileSystemRepresentation]),
          std::string([paths[2] fileSystemRepresentation])};
      CHECK(log[2].dropped_files == expected);
    }
    drag_end(destination, pasteboard, move_location, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,move,drop");
  }

  // Text with non-Latin characters.
  {
    log.clear();
    view->accept = DropKind::Text;
    NSPasteboard* pasteboard = make_text_pasteboard(text);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(log.size() == 1 && log[0].text && !log[0].files);
    CHECK(prepare_drop(destination, pasteboard, enter_location,
                       NSDragOperationCopy));
    CHECK(perform_drop(destination, pasteboard, enter_location,
                       NSDragOperationCopy));
    CHECK(log.size() == 2);
    if (log.size() == 2) {
      CHECK(log[1].action == "drop" && log[1].kind == DropKind::Text);
      CHECK(log[1].dropped_text == text_utf8);
    }
  }

  // Both offered: the view decides which kind wins.
  {
    log.clear();
    view->accept = DropKind::Text;
    NSPasteboard* pasteboard = make_both_pasteboard(urls, text);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(log.size() == 1 && log[0].files && log[0].text);
    CHECK(perform_drop(destination, pasteboard, enter_location,
                       NSDragOperationCopy));
    CHECK(log.size() == 2 && log[1].kind == DropKind::Text);
    CHECK(log.size() == 2 && log[1].dropped_text == text_utf8);
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_both_pasteboard(urls, text);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(log.size() == 1 && log[0].files && log[0].text);
    CHECK(perform_drop(destination, pasteboard, enter_location,
                       NSDragOperationCopy));
    CHECK(log.size() == 2 && log[1].kind == DropKind::Files);
    CHECK(log.size() == 2 &&
          log[1].dropped_files ==
              std::vector<std::string>(
                  {std::string([paths[0] fileSystemRepresentation]),
                   std::string([paths[1] fileSystemRepresentation]),
                   std::string([paths[2] fileSystemRepresentation])}));
  }

  // performDragOperation: asks the view again at the drop location.
  {
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    const NSPoint drop_point = window_point_for(content, 120, 100);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(drag_update(destination, pasteboard, move_location,
                      NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(sequence(log) == "enter,move");
    CHECK(perform_drop(destination, pasteboard, drop_point,
                       NSDragOperationCopy));
    CHECK(sequence(log) == "enter,move,move,drop");
    if (log.size() == 4) {
      CHECK(event_at(log[2], "move", 110, 80));
      CHECK(event_at(log[3], "drop", 110, 80));
      CHECK(log[3].dropped_files ==
            std::vector<std::string>(
                {std::string([paths[0] fileSystemRepresentation]),
                 std::string([paths[1] fileSystemRepresentation]),
                 std::string([paths[2] fileSystemRepresentation])}));
    }
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    const NSPoint refuse_point = window_point_for(content, 300, 100);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(sequence(log) == "enter");
    CHECK(!perform_drop(destination, pasteboard, refuse_point,
                        NSDragOperationCopy));
    CHECK(sequence(log) == "enter,leave");
    drag_end(destination, pasteboard, refuse_point, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,leave");
  }

  // Refused view, copy mask missing, leaving without drop, draggingEnded
  // without draggingExited, and blocked input.
  {
    log.clear();
    view->accept = DropKind::None;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationNone);
    CHECK(log.empty());
    drag_exit(destination, pasteboard, enter_location, NSDragOperationCopy);
    CHECK(log.empty());
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationMove) == NSDragOperationNone);
    CHECK(log.empty());
    CHECK(drag_update(destination, pasteboard, move_location,
                      NSDragOperationMove) == NSDragOperationNone);
    CHECK(log.empty());
    drag_exit(destination, pasteboard, move_location, NSDragOperationMove);
    CHECK(log.empty());
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(sequence(log) == "enter");
    drag_exit(destination, pasteboard, enter_location, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,leave");
    drag_end(destination, pasteboard, enter_location, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,leave");
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(sequence(log) == "enter");
    drag_end(destination, pasteboard, enter_location, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,leave");
    drag_end(destination, pasteboard, enter_location, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,leave");
  }
  {
    log.clear();
    view->accept = DropKind::Files;
    widget->set_input_blocked(true);
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationNone);
    CHECK(log.empty());
    drag_exit(destination, pasteboard, enter_location, NSDragOperationCopy);
    widget->set_input_blocked(false);
  }

  // Failed and oversized reads each send one leave.
  {
    log.clear();
    view->accept = DropKind::Files;
    FakePasteboard* fake = [[FakePasteboard alloc] init];
    fake->files_ = YES;
    fake->fail_files_ = YES;
    NSPasteboard* pasteboard = (NSPasteboard*)fake;
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(sequence(log) == "enter");
    CHECK(!perform_drop(destination, pasteboard, enter_location,
                        NSDragOperationCopy));
    CHECK(sequence(log) == "enter,leave");
    drag_end(destination, pasteboard, enter_location, NSDragOperationCopy);
    CHECK(sequence(log) == "enter,leave");
  }
  {
    log.clear();
    view->accept = DropKind::Text;
    FakePasteboard* fake = [[FakePasteboard alloc] init];
    fake->text_ = YES;
    fake->string_ = [@"a"
        stringByPaddingToLength:static_cast<NSUInteger>(
                                    drop_detail::kMaxDropBytes + 1)
                     withString:@"a"
                startingAtIndex:0];
    CHECK(fake->string_ != nil);
    NSPasteboard* pasteboard = (NSPasteboard*)fake;
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(sequence(log) == "enter");
    CHECK(!perform_drop(destination, pasteboard, enter_location,
                        NSDragOperationCopy));
    CHECK(sequence(log) == "enter,leave");
  }

  // Closing the window during on_drag_enter gives no leave.
  {
    std::vector<Event> temp_log;
    WindowDesc desc;
    desc.title = "kk drop enter close";
    desc.width = 240;
    desc.height = 160;
    auto temp = Widget::create(desc);
    CHECK(temp != nullptr);
    if (temp) {
      auto view_up = std::make_unique<DropView>(&temp_log);
      view_up->accept = DropKind::Files;
      view_up->set_bounds({0, 0, 240, 160});
      DropView* temp_view = temp->root().add_child(std::move(view_up));
      temp_view->on_enter_action = [&temp] {
        if (temp && temp->window()) temp->window()->close();
      };
      temp->show();
      NSWindow* temp_window = find_window("kk drop enter close");
      CHECK(temp_window != nil);
      if (temp_window) {
        NSView* temp_content = temp_window.contentView;
        id<NSDraggingDestination> temp_destination =
            (id<NSDraggingDestination>)temp_content;
        const NSPoint location = window_point_for(temp_content, 150, 100);
        NSPasteboard* pasteboard = make_files_pasteboard(urls);
        CHECK(drag_enter(temp_destination, pasteboard, location,
                         NSDragOperationCopy) == NSDragOperationNone);
        CHECK(sequence(temp_log) == "enter");
        drag_end(temp_destination, pasteboard, location,
                 NSDragOperationCopy);
        CHECK(sequence(temp_log) == "enter");
      }
      temp.reset();
      CHECK(!temp);
    }
    log.clear();
    view->accept = DropKind::Files;
    NSPasteboard* pasteboard = make_files_pasteboard(urls);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(perform_drop(destination, pasteboard, enter_location,
                       NSDragOperationCopy));
    CHECK(sequence(log) == "enter,drop");
  }

  // Deleting the window during on_drop delivers the drop and no leave.
  {
    std::vector<Event> temp_log;
    WindowDesc desc;
    desc.title = "kk drop drop close";
    desc.width = 240;
    desc.height = 160;
    auto temp = Widget::create(desc);
    CHECK(temp != nullptr);
    if (temp) {
      auto view_up = std::make_unique<DropView>(&temp_log);
      view_up->accept = DropKind::Files;
      view_up->set_bounds({0, 0, 240, 160});
      DropView* temp_view = temp->root().add_child(std::move(view_up));
      temp_view->on_drop_action = [&temp] { temp.reset(); };
      temp->show();
      NSWindow* temp_window = find_window("kk drop drop close");
      CHECK(temp_window != nil);
      if (temp_window) {
        NSView* temp_content = temp_window.contentView;
        id<NSDraggingDestination> temp_destination =
            (id<NSDraggingDestination>)temp_content;
        const NSPoint location = window_point_for(temp_content, 150, 100);
        NSPasteboard* pasteboard = make_files_pasteboard(urls);
        CHECK(drag_enter(temp_destination, pasteboard, location,
                         NSDragOperationCopy) == NSDragOperationCopy);
        CHECK(perform_drop(temp_destination, pasteboard, location,
                           NSDragOperationCopy));
        CHECK(!temp);
        CHECK(sequence(temp_log) == "enter,drop");
        CHECK(temp_log.size() == 2 &&
              temp_log[1].dropped_files ==
                  std::vector<std::string>(
                      {std::string([paths[0] fileSystemRepresentation]),
                       std::string([paths[1] fileSystemRepresentation]),
                       std::string([paths[2] fileSystemRepresentation])}));
        drag_end(temp_destination, pasteboard, location,
                 NSDragOperationCopy);
        CHECK(sequence(temp_log) == "enter,drop");
      }
    }
    log.clear();
    view->accept = DropKind::Text;
    NSPasteboard* pasteboard = make_text_pasteboard(text);
    CHECK(drag_enter(destination, pasteboard, enter_location,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(perform_drop(destination, pasteboard, enter_location,
                       NSDragOperationCopy));
    CHECK(sequence(log) == "enter,drop");
    if (log.size() == 2) CHECK(log[1].dropped_text == text_utf8);
  }

  // A raw WindowDelegate without hooks gets the X11 leave behavior.
  {
    RawDelegate raw;
    WindowDesc raw_desc;
    raw_desc.title = "kk drop raw";
    raw_desc.width = 360;
    raw_desc.height = 240;
    auto raw_window = Window::create(raw_desc, raw);
    CHECK(raw_window != nullptr);
    if (raw_window) {
      raw_window->show();
      NSWindow* raw_ns = find_window("kk drop raw");
      CHECK(raw_ns != nil);
      if (raw_ns) {
        NSView* raw_content = raw_ns.contentView;
        CHECK(raw_content != nil);
        if (raw_content) {
          id<NSDraggingDestination> raw_destination =
              (id<NSDraggingDestination>)raw_content;
          NSPasteboard* pasteboard = make_files_pasteboard(urls);
          const NSPoint raw_enter = window_point_for(raw_content, 60, 70);
          const NSPoint raw_drop = window_point_for(raw_content, 120, 100);
          const NSPoint raw_refuse = window_point_for(raw_content, 300, 100);

          CHECK(drag_enter(raw_destination, pasteboard, raw_enter,
                           NSDragOperationCopy) == NSDragOperationCopy);
          CHECK(raw.drag_calls == 1 && raw.leaves == 0);
          CHECK(near(raw.last_drag.position.x, 60.0f));
          CHECK(near(raw.last_drag.position.y, 70.0f));
          drag_exit(raw_destination, pasteboard, raw_enter,
                    NSDragOperationCopy);
          CHECK(raw.leaves == 1);
          drag_end(raw_destination, pasteboard, raw_enter,
                   NSDragOperationCopy);
          CHECK(raw.leaves == 1);

          raw.leaves = 0;
          raw.drops = 0;
          CHECK(drag_enter(raw_destination, pasteboard, raw_enter,
                           NSDragOperationCopy) == NSDragOperationCopy);
          CHECK(perform_drop(raw_destination, pasteboard, raw_drop,
                             NSDragOperationCopy));
          CHECK(raw.drops == 1 && raw.leaves == 0);
          CHECK(raw.dropped.kind == DropKind::Files);
          CHECK(near(raw.dropped.position.x, 120.0f));
          CHECK(near(raw.dropped.position.y, 100.0f));
          CHECK(raw.dropped.files ==
                std::vector<std::string>(
                    {std::string([urls[0] fileSystemRepresentation]),
                     std::string([urls[1] fileSystemRepresentation]),
                     std::string([urls[2] fileSystemRepresentation])}));
          drag_end(raw_destination, pasteboard, raw_drop,
                   NSDragOperationCopy);
          CHECK(raw.leaves == 0);

          raw.leaves = 0;
          raw.drops = 0;
          FakePasteboard* fail_raw = [[FakePasteboard alloc] init];
          fail_raw->files_ = YES;
          fail_raw->fail_files_ = YES;
          NSPasteboard* fail_pasteboard = (NSPasteboard*)fail_raw;
          CHECK(drag_enter(raw_destination, fail_pasteboard, raw_enter,
                           NSDragOperationCopy) == NSDragOperationCopy);
          CHECK(raw.leaves == 0);
          CHECK(!perform_drop(raw_destination, fail_pasteboard, raw_enter,
                              NSDragOperationCopy));
          CHECK(raw.leaves == 1 && raw.drops == 0);
          drag_end(raw_destination, fail_pasteboard, raw_enter,
                   NSDragOperationCopy);
          CHECK(raw.leaves == 1);

          raw.leaves = 0;
          raw.drops = 0;
          CHECK(drag_enter(raw_destination, pasteboard, raw_enter,
                           NSDragOperationCopy) == NSDragOperationCopy);
          CHECK(raw.leaves == 0);
          CHECK(!perform_drop(raw_destination, pasteboard, raw_refuse,
                              NSDragOperationCopy));
          CHECK(raw.leaves == 1 && raw.drops == 0);
          drag_end(raw_destination, pasteboard, raw_refuse,
                   NSDragOperationCopy);
          CHECK(raw.leaves == 1);

          raw.leaves = 0;
          CHECK(drag_enter(raw_destination, pasteboard, raw_refuse,
                           NSDragOperationCopy) == NSDragOperationNone);
          drag_exit(raw_destination, pasteboard, raw_refuse,
                    NSDragOperationCopy);
          CHECK(raw.leaves == 1);
        }
      }
      raw_window.reset();
    }
  }

  // Retina backing scale keeps positions in points.
  if (window.backingScaleFactor > 1.0) {
    log.clear();
    view->accept = DropKind::Text;
    NSPasteboard* pasteboard = make_text_pasteboard(text);
    const NSPoint scaled = window_point_for(content, 100, 80);
    CHECK(drag_enter(destination, pasteboard, scaled,
                     NSDragOperationCopy) == NSDragOperationCopy);
    CHECK(perform_drop(destination, pasteboard, scaled,
                       NSDragOperationCopy));
    CHECK(log.size() == 2 && event_at(log[1], "drop", 90, 60));
  }

  [[NSFileManager defaultManager] removeItemAtPath:base error:nil];
  // Avoid AppKit terminating the process during widget teardown outside
  // a running event loop; the process exits immediately afterwards.
  (void)widget.release();
  return true;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  bool ran = true;
  @autoreleasepool {
    test_helpers();
    ran = test_normal_drops();
  }
  if (!ran) return kSkipped;
  if (drop_failures() == 0) {
    std::printf("PASS: macos_drop_test\n");
    return 0;
  }
  std::printf("FAIL: %d failure(s)\n", drop_failures());
  return 1;
}
