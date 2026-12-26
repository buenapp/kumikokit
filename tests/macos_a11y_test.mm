// Checks that the Cocoa content view vends stable, retained AX elements
// across autorelease pools and invalidates elements whose nodes are gone.
#import <Cocoa/Cocoa.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

#include "kumikokit/a11y.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/checkbox.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

class CountingLabel final : public kumiko::View {
 public:
  CountingLabel(std::string name, int* snapshots)
      : name_(std::move(name)), snapshots_(snapshots) {}
  bool a11y_exposed() const override { return true; }
  kumiko::a11y::Role a11y_role() const override {
    return kumiko::a11y::Role::StaticText;
  }
  std::string a11y_name() const override {
    ++*snapshots_;
    return name_;
  }

 private:
  std::string name_;
  int* snapshots_;
};

class MenuItemView final : public kumiko::View {
 public:
  MenuItemView(std::string name, bool checked)
      : name_(std::move(name)), checked_(checked) {}
  bool a11y_exposed() const override { return true; }
  kumiko::a11y::Role a11y_role() const override {
    return kumiko::a11y::Role::MenuItem;
  }
  std::string a11y_name() const override { return name_; }
  bool a11y_checkable() const override { return true; }
  bool a11y_checked() const override { return checked_; }

 private:
  std::string name_;
  bool checked_;
};

class TallPanel final : public kumiko::View {
 public:
  float preferred_height_for_width(float) const override { return 200.0f; }
};

class PaintProbe final : public kumiko::View {
 public:
  explicit PaintProbe(int* paints) : paints_(paints) {}
  void on_paint(kumiko::Canvas&) override { ++*paints_; }

 private:
  int* paints_;
};

bool wait_for_paint(int* paints, int before, NSTimeInterval timeout) {
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:timeout];
  while (*paints == before && [deadline timeIntervalSinceNow] > 0) {
    [[NSRunLoop currentRunLoop]
        runMode:NSDefaultRunLoopMode
     beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
  }
  return *paints > before;
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  @autoreleasepool {
    const char* title = "kumiko macos a11y test";
    kumiko::WindowDesc desc;
    desc.title = title;
    desc.width = 360;
    desc.height = 220;
    auto widget = kumiko::Widget::create(desc);
    if (!widget) {
      std::printf("no display, skipped\n");
      return 77;
    }
    auto* box =
        widget->set_contents(std::make_unique<kumiko::View>());
    auto* check = box->add_child(
        std::make_unique<kumiko::CheckBox>("Read-only browsing", false));
    check->set_bounds({10, 10, 220, 24});
    int snapshots = 0;
    auto* label = box->add_child(
        std::make_unique<CountingLabel>("Save this profile", &snapshots));
    label->set_bounds({10, 44, 220, 22});
    auto* one = box->add_child(std::make_unique<kumiko::Button>("One"));
    one->set_bounds({10, 140, 80, 28});
    auto* two = box->add_child(std::make_unique<kumiko::Button>("Two"));
    two->set_bounds({100, 140, 80, 28});
    int focus_paints = 0;
    auto* focus_probe = box->add_child(
        std::make_unique<PaintProbe>(&focus_paints));
    focus_probe->set_bounds({340, 200, 10, 10});
    widget->show();

    NSWindow* window = nil;
    NSString* wanted = [NSString stringWithUTF8String:title];
    for (NSWindow* candidate in [NSApp windows]) {
      if ([[candidate title] isEqualToString:wanted]) {
        window = candidate;
        break;
      }
    }
    CHECK(window != nil);
    NSView* view = [window contentView];
    CHECK(view != nil);

    auto focused_label = [](id focused) -> NSString* {
      if (focused == nil ||
          ![focused isKindOfClass:[NSAccessibilityElement class]])
        return nil;
      return [(NSAccessibilityElement*)focused accessibilityLabel];
    };
    auto focused_role = [](id focused) -> NSString* {
      if (focused == nil ||
          ![focused isKindOfClass:[NSAccessibilityElement class]])
        return nil;
      return [(NSAccessibilityElement*)focused accessibilityRole];
    };

    @autoreleasepool {
      // The first accessibility question is focused element, before children.
      widget->root().set_focus(one);
      id focus_one = [view accessibilityFocusedUIElement];
      CHECK([focused_label(focus_one) isEqualToString:@"One"]);
      CHECK([focused_role(focus_one)
                isEqualToString:NSAccessibilityButtonRole]);

      // A paint marks the tree stale; the next question refreshes once.
      const int before_paint = focus_paints;
      [view setNeedsDisplay:YES];
      CHECK(wait_for_paint(&focus_paints, before_paint, 5.0));
      const int before_focus_refresh = snapshots;
      id refreshed_one = [view accessibilityFocusedUIElement];
      CHECK(snapshots == before_focus_refresh + 1);
      CHECK([focused_label(refreshed_one) isEqualToString:@"One"]);
      const int before_cached_focus = snapshots;
      id cached_one = [view accessibilityFocusedUIElement];
      CHECK(snapshots == before_cached_focus);
      CHECK(cached_one == refreshed_one);

      widget->root().set_focus(two);
      kumiko::a11y::flush_changes();
      id focus_two = [view accessibilityFocusedUIElement];
      CHECK([focused_label(focus_two) isEqualToString:@"Two"]);
      CHECK([focused_role(focus_two)
                isEqualToString:NSAccessibilityButtonRole]);

      // A highlighted menu item is the focused element.
      kumiko::Menu context;
      context.title = "Context";
      kumiko::MenuItem first_item;
      first_item.id = 1;
      first_item.label = "First";
      kumiko::MenuItem second_item;
      second_item.id = 2;
      second_item.label = "Second";
      context.add(first_item);
      context.add(second_item);
      widget->show_context_menu(context, {10, 150}, [](int) {});
      kumiko::a11y::flush_changes();
      auto key_down = [](uint32_t vk) {
        return kumiko::KeyEvent{kumiko::KeyKind::Down, 0, vk, false,
                                false, false, false};
      };
      widget->root().dispatch_key(key_down(kumiko::kKeyDown));
      widget->root().dispatch_key(key_down(kumiko::kKeyDown));
      kumiko::a11y::flush_changes();
      id menu_focus = [view accessibilityFocusedUIElement];
      CHECK([focused_label(menu_focus) isEqualToString:@"Second"]);
      CHECK([focused_role(menu_focus)
                isEqualToString:NSAccessibilityMenuItemRole]);

      // Closing the menu returns the focus answer to the previous widget.
      widget->root().dispatch_key(key_down(kumiko::kKeyEscape));
      kumiko::a11y::flush_changes();
      id after_menu = [view accessibilityFocusedUIElement];
      CHECK([focused_label(after_menu) isEqualToString:@"Two"]);

      // Nothing focused uses AppKit's default answer.
      widget->root().set_focus(nullptr);
      kumiko::a11y::flush_changes();
      id no_focus = [view accessibilityFocusedUIElement];
      CHECK(focused_label(no_focus) == nil);
      CHECK(no_focus == window ||
            no_focus == NSAccessibilityUnignoredAncestor(view));

      widget->root().set_focus(two);
      kumiko::a11y::flush_changes();
      id two_focus = [view accessibilityFocusedUIElement];
      CHECK(two_focus == after_menu);

      // Removing the focused widget clears the answer.
      auto removed_two = box->remove_child(two);
      removed_two.reset();
      kumiko::a11y::flush_changes();
      id after_removed = [view accessibilityFocusedUIElement];
      CHECK(after_removed != two_focus);
      CHECK(focused_label(after_removed) == nil);
      CHECK(after_removed == window ||
            after_removed == NSAccessibilityUnignoredAncestor(view));
      auto removed_one = box->remove_child(one);
      removed_one.reset();
      kumiko::a11y::flush_changes();
      id still_none = [view accessibilityFocusedUIElement];
      CHECK(focused_label(still_none) == nil);
      CHECK(still_none == window ||
            still_none == NSAccessibilityUnignoredAncestor(view));
    }

    CHECK(![view isAccessibilityElement]);

    __weak NSAccessibilityElement* weak_element = nil;
    NSUInteger first_count = 0;
    @autoreleasepool {
      NSArray* first = [view accessibilityChildren];
      first_count = first.count;
      CHECK(first_count == 2);
      CHECK(snapshots > 0);
      weak_element = (NSAccessibilityElement*)first.firstObject;
    }
    // The view must own its cached elements past the pool.
    CHECK(weak_element != nil);
    NSAccessibilityElement* element = weak_element;
    CHECK(element != nil);
    if (element) {
      CHECK([element isAccessibilityElement]);
      CHECK([[element accessibilityRole]
                isEqualToString:NSAccessibilityCheckBoxRole]);
      CHECK([[element accessibilityLabel]
                isEqualToString:@"Read-only browsing"]);
      NSNumber* initial_value = (NSNumber*)[element accessibilityValue];
      CHECK(initial_value != nil && [initial_value intValue] == 0);
      id parent = [element accessibilityParent];
      CHECK(parent != nil);
      CHECK(parent != view);
      CHECK(parent == window ||
            parent == NSAccessibilityUnignoredAncestor(view));
    }

    __weak NSAccessibilityElement* weak_label = nil;
    @autoreleasepool {
      int before = snapshots;
      NSArray* second = [view accessibilityChildren];
      CHECK(snapshots == before);
      CHECK(second.count == first_count);
      if (second.count > 0) {
        CHECK(second.firstObject == element);
        CHECK(second.firstObject == weak_element);
      }
      if (second.count > 1) {
        weak_label = (NSAccessibilityElement*)[second objectAtIndex:1];
        NSAccessibilityElement* label_view = weak_label;
        before = snapshots;
        CHECK([[label_view accessibilityChildren] count] == 0);
        CHECK(snapshots == before);
      }
      // The element follows the reported change while keeping its identity.
      before = snapshots;
      check->set_checked(true);
      kumiko::a11y::flush_changes();
      CHECK(snapshots > before);
      before = snapshots;
      NSArray* updated = [view accessibilityChildren];
      CHECK(snapshots == before);
      CHECK(updated.firstObject == element);
      NSNumber* checked_value = (NSNumber*)[element accessibilityValue];
      CHECK(element != nil && checked_value != nil &&
            [checked_value intValue] == 1);
      if (element) {
        CHECK([element accessibilityPerformPress]);
        before = snapshots;
        kumiko::a11y::flush_changes();
        CHECK(snapshots > before);
        NSArray* after_press = [view accessibilityChildren];
        CHECK(after_press.firstObject == element);
        NSNumber* pressed_value = (NSNumber*)[element accessibilityValue];
        CHECK(pressed_value != nil && [pressed_value intValue] == 0);
      }
    }

    CHECK(weak_label != nil);
    NSAccessibilityElement* label_element = weak_label;
    if (label_element) {
      auto removed = box->remove_child(label);
      removed.reset();
      kumiko::a11y::flush_changes();
      @autoreleasepool {
        NSArray* remaining = [view accessibilityChildren];
        CHECK(remaining.count == 1);
        CHECK(remaining.firstObject == element);
      }
      CHECK(![label_element isAccessibilityElement]);
      CHECK([label_element accessibilityRole] == nil);
      CHECK([label_element accessibilityLabel] == nil);
      CHECK([[label_element accessibilityChildren] count] == 0);
    }

    // Retired elements are kept for only the latest refresh batches.
    label_element = nil;
    for (int i = 0; i < 3; ++i) {
      @autoreleasepool {
        check->set_checked(i % 2 == 0);
        kumiko::a11y::flush_changes();
        (void)[view accessibilityChildren];
      }
    }
    CHECK(weak_label == nil);

    // Menu items expose their check mark through the AX attribute the
    // system reads, including when asked through the generic attribute API.
    auto* checked_item_view = box->add_child(
        std::make_unique<MenuItemView>("Show hidden", true));
    checked_item_view->set_bounds({10, 80, 220, 22});
    auto* unchecked_item_view = box->add_child(
        std::make_unique<MenuItemView>("Refresh", false));
    unchecked_item_view->set_bounds({10, 106, 220, 22});
    kumiko::a11y::flush_changes();
    @autoreleasepool {
      NSArray* items = [view accessibilityChildren];
      NSAccessibilityElement* checked_item = nil;
      NSAccessibilityElement* unchecked_item = nil;
      for (NSAccessibilityElement* candidate in items) {
        NSString* label = [candidate accessibilityLabel];
        if ([label isEqualToString:@"Show hidden"]) checked_item = candidate;
        if ([label isEqualToString:@"Refresh"]) unchecked_item = candidate;
      }
      CHECK(checked_item != nil);
      CHECK(unchecked_item != nil);
      if (checked_item) {
        NSArray* names = [checked_item accessibilityAttributeNames];
        CHECK([names containsObject:@"AXMenuItemMarkChar"]);
        CHECK([checked_item
            isAccessibilitySelectorAllowed:@selector(accessibilityAttributeValue:)]);
        id mark =
            [checked_item accessibilityAttributeValue:@"AXMenuItemMarkChar"];
        CHECK(mark != nil && [mark isEqualToString:@"✓"]);
      }
      if (unchecked_item) {
        CHECK([unchecked_item
            isAccessibilitySelectorAllowed:@selector(accessibilityAttributeValue:)]);
        id mark =
            [unchecked_item accessibilityAttributeValue:@"AXMenuItemMarkChar"];
        CHECK(mark == nil || [mark length] == 0);
      }
    }

    // A paint marks positions stale; the next client request refreshes once.
    auto* moving = box->add_child(
        std::make_unique<kumiko::Button>("Moved"));
    moving->set_bounds({10, 132, 100, 28});
    auto* scroll = box->add_child(std::make_unique<kumiko::ScrollView>());
    scroll->set_bounds({10, 170, 220, 40});
    auto content = std::make_unique<TallPanel>();
    auto* scrolled = content->add_child(
        std::make_unique<kumiko::Button>("Scrolled"));
    scrolled->set_bounds({10, 20, 100, 28});
    scroll->set_contents(std::move(content));
    auto* counter = box->add_child(
        std::make_unique<CountingLabel>("Counter", &snapshots));
    counter->set_bounds({10, 160, 220, 8});
    int paints = 0;
    auto* paint_probe = box->add_child(std::make_unique<PaintProbe>(&paints));
    paint_probe->set_bounds({340, 200, 10, 10});
    kumiko::a11y::flush_changes();
    @autoreleasepool {
      NSArray* items = [view accessibilityChildren];
      NSAccessibilityElement* moved_item = nil;
      NSAccessibilityElement* scrolled_item = nil;
      for (NSAccessibilityElement* candidate in items) {
        NSString* label = [candidate accessibilityLabel];
        if ([label isEqualToString:@"Moved"]) moved_item = candidate;
        if ([label isEqualToString:@"Scrolled"]) scrolled_item = candidate;
      }
      CHECK(moved_item != nil);
      CHECK(scrolled_item != nil);
      if (moved_item && scrolled_item) {
        NSRect moved_before = [moved_item accessibilityFrame];
        NSRect scrolled_before = [scrolled_item accessibilityFrame];

        const int before_move_paint = paints;
        moving->set_bounds({10, 172, 100, 28});
        [view setNeedsDisplay:YES];
        CHECK(wait_for_paint(&paints, before_move_paint, 5.0));
        const int after_move_paint = snapshots;
        NSRect moved_after = [moved_item accessibilityFrame];
        CHECK(snapshots == after_move_paint + 1);
        CHECK(std::fabs(moved_after.origin.x - moved_before.origin.x) < 0.5);
        CHECK(std::fabs((moved_before.origin.y - moved_after.origin.y) -
                        40.0) < 0.5);
        NSRect scrolled_cached = [scrolled_item accessibilityFrame];
        CHECK(snapshots == after_move_paint + 1);
        CHECK(std::fabs(scrolled_cached.origin.y - scrolled_before.origin.y) <
              0.5);

        const int before_scroll_paint = paints;
        scroll->set_scroll_offset(10.0f);
        [view setNeedsDisplay:YES];
        CHECK(wait_for_paint(&paints, before_scroll_paint, 5.0));
        const int after_scroll_paint = snapshots;
        NSRect scrolled_after = [scrolled_item accessibilityFrame];
        CHECK(snapshots == after_scroll_paint + 1);
        CHECK(std::fabs(scrolled_after.origin.y - scrolled_before.origin.y -
                        10.0) < 0.5);
        NSRect moved_cached = [moved_item accessibilityFrame];
        CHECK(snapshots == after_scroll_paint + 1);
        CHECK(std::fabs(moved_cached.origin.y - moved_after.origin.y) < 0.5);
      }
    }

    // Avoid AppKit terminating the process during widget teardown outside
    // a running event loop; the process exits immediately afterwards.
    (void)widget.release();
    if (g_failures == 0) std::printf("macos a11y: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
  }
}
