// Checks that the Cocoa content view vends stable, retained AX elements
// across autorelease pools and invalidates elements whose nodes are gone.
#import <Cocoa/Cocoa.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/a11y.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/checkbox.h"
#include "kumikokit/ui/combobox.h"
#include "kumikokit/ui/dialog.h"
#include "kumikokit/ui/groupbox.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/menubar.h"
#include "kumikokit/ui/radio.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/slider.h"
#include "kumikokit/ui/switch.h"
#include "kumikokit/ui/tab_strip.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

extern "C" void kumiko_mac_a11y_set_post_hook_for_test(
    void (*hook)(void* context, void* element, void* notification,
                 void* user_info),
    void* context);

namespace {

int g_failures = 0;

struct RecordedA11yNotification {
  bool layout_changed = false;
  bool selected_text_changed = false;
  bool value_changed = false;
  bool focus_changed = false;
  bool announcement_requested = false;
  std::string announcement_text;
  bool has_priority = false;
  long priority = 0;
  void* element = nullptr;
  bool has_ui_elements = false;
  std::vector<void*> ui_elements;
};

std::vector<RecordedA11yNotification> g_a11y_notifications;

void record_a11y_notification(void*, void* element, void* notification,
                              void* user_info) {
  RecordedA11yNotification recorded;
  NSString* name = notification ? (__bridge NSString*)notification : nil;
  recorded.layout_changed =
      [name isEqualToString:NSAccessibilityLayoutChangedNotification];
  recorded.selected_text_changed =
      [name isEqualToString:NSAccessibilitySelectedTextChangedNotification];
  recorded.value_changed =
      [name isEqualToString:NSAccessibilityValueChangedNotification];
  recorded.focus_changed =
      [name isEqualToString:NSAccessibilityFocusedUIElementChangedNotification];
  recorded.announcement_requested =
      [name isEqualToString:NSAccessibilityAnnouncementRequestedNotification];
  recorded.element = element;
  NSDictionary* info = user_info ? (__bridge NSDictionary*)user_info : nil;
  if (info) {
    id elements = [info objectForKey:NSAccessibilityUIElementsKey];
    if ([elements isKindOfClass:[NSArray class]]) {
      recorded.has_ui_elements = true;
      for (id item in (NSArray*)elements)
        recorded.ui_elements.push_back((__bridge void*)item);
    }
    id announcement = [info objectForKey:NSAccessibilityAnnouncementKey];
    if ([announcement isKindOfClass:[NSString class]]) {
      const char* utf8 = [(NSString*)announcement UTF8String];
      if (utf8) recorded.announcement_text = utf8;
    }
    id priority = [info objectForKey:NSAccessibilityPriorityKey];
    if ([priority isKindOfClass:[NSNumber class]]) {
      recorded.has_priority = true;
      recorded.priority = [(NSNumber*)priority longValue];
    }
  }
  g_a11y_notifications.push_back(std::move(recorded));
}

int focused_tab_layout_update_count(void* focused) {
  int count = 0;
  for (const RecordedA11yNotification& recorded : g_a11y_notifications) {
    if (!recorded.layout_changed || recorded.element != focused ||
        !recorded.has_ui_elements || recorded.ui_elements.size() != 1 ||
        recorded.ui_elements[0] != focused)
      continue;
    ++count;
  }
  return count;
}

size_t announcement_count() {
  size_t count = 0;
  for (const RecordedA11yNotification& recorded : g_a11y_notifications) {
    if (recorded.announcement_requested) ++count;
  }
  return count;
}

const RecordedA11yNotification* last_announcement() {
  const RecordedA11yNotification* result = nullptr;
  for (const RecordedA11yNotification& recorded : g_a11y_notifications) {
    if (recorded.announcement_requested) result = &recorded;
  }
  return result;
}

bool wait_for_announcement_count(size_t expected, NSTimeInterval timeout) {
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:timeout];
  while (announcement_count() < expected &&
         [deadline timeIntervalSinceNow] > 0) {
    [[NSRunLoop currentRunLoop]
        runMode:NSDefaultRunLoopMode
     beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
  }
  return announcement_count() >= expected;
}

void spin_run_loop(NSTimeInterval seconds) {
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
  while ([deadline timeIntervalSinceNow] > 0) {
    [[NSRunLoop currentRunLoop]
        runMode:NSDefaultRunLoopMode
     beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
  }
}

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

class ToggleExpandableView final : public kumiko::View {
 public:
  ToggleExpandableView(std::string name, kumiko::a11y::Role role)
      : name_(std::move(name)), role_(role) {}
  void set_state(bool expandable, bool expanded) {
    if (expandable_ == expandable && expanded_ == expanded) return;
    expandable_ = expandable;
    expanded_ = expanded;
    kumiko::a11y::notify(*this, kumiko::a11y::Change::Structure);
  }
  bool a11y_exposed() const override { return true; }
  kumiko::a11y::Role a11y_role() const override { return role_; }
  std::string a11y_name() const override { return name_; }
  bool a11y_expandable() const override { return expandable_; }
  bool a11y_expanded() const override { return expanded_; }

 private:
  std::string name_;
  kumiko::a11y::Role role_;
  bool expandable_ = false;
  bool expanded_ = false;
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
    desc.height = 320;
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

    // Tabs report selection through their value, and the tab group lists
    // them in order through accessibilityTabs so VoiceOver can announce
    // their position. Close and add buttons are not tabs. An empty focused
    // strip reports the tab group itself. A plain radio button keeps its
    // checked value and radio role.
    @autoreleasepool {
      auto* tabs = box->add_child(std::make_unique<kumiko::TabStrip>());
      tabs->set_bounds({10, 236, 220, 30});
      tabs->set_accessible_name("Document tabs");
      tabs->set_on_close([](int) {});
      tabs->set_on_add([] {});
      tabs->set_items({"First", "Second", "Third"});
      tabs->set_selected(1);
      auto* radio = box->add_child(
          std::make_unique<kumiko::RadioButton>("Radio stays radio", true));
      radio->set_bounds({10, 276, 220, 24});
      widget->root().set_focus(tabs);
      kumiko::a11y::flush_changes();

      NSArray* top = [view accessibilityChildren];
      NSAccessibilityElement* group = nil;
      NSAccessibilityElement* radio_element = nil;
      for (NSAccessibilityElement* candidate in top) {
        NSString* label = [candidate accessibilityLabel];
        if ([label isEqualToString:@"Document tabs"]) group = candidate;
        if ([label isEqualToString:@"Radio stays radio"])
          radio_element = candidate;
      }
      CHECK(group != nil);
      CHECK(radio_element != nil);
      NSAccessibilityElement* first = nil;
      NSAccessibilityElement* second = nil;
      NSAccessibilityElement* third = nil;
      if (group) {
        CHECK([[group accessibilityRole]
                  isEqualToString:NSAccessibilityTabGroupRole]);
        CHECK([group isAccessibilitySelectorAllowed:
                         @selector(accessibilityTabs)]);
        NSArray* children = [group accessibilityChildren];
        for (NSAccessibilityElement* candidate in children) {
          NSString* label = [candidate accessibilityLabel];
          if ([label isEqualToString:@"First"]) first = candidate;
          if ([label isEqualToString:@"Second"]) second = candidate;
          if ([label isEqualToString:@"Third"]) third = candidate;
        }
        CHECK(first != nil);
        CHECK(second != nil);
        CHECK(third != nil);
        if (first) {
          CHECK([[first accessibilityRole]
                    isEqualToString:NSAccessibilityRadioButtonRole]);
          id value = [first accessibilityValue];
          CHECK([value isKindOfClass:[NSNumber class]] &&
                [value intValue] == 0);
        }
        if (second) {
          CHECK([[second accessibilityRole]
                    isEqualToString:NSAccessibilityRadioButtonRole]);
          id value = [second accessibilityValue];
          CHECK([value isKindOfClass:[NSNumber class]] &&
                [value intValue] == 1);
        }
        NSArray* names = [group accessibilityAttributeNames];
        CHECK([names containsObject:NSAccessibilityTabsAttribute]);
        NSArray* ax_tabs = nil;
        if ([group respondsToSelector:@selector(accessibilityTabs)])
          ax_tabs = [group accessibilityTabs];
        CHECK(ax_tabs != nil);
        CHECK(ax_tabs.count == 3);
        if (ax_tabs.count == 3) {
          CHECK([ax_tabs objectAtIndex:0] == first);
          CHECK([ax_tabs objectAtIndex:1] == second);
          CHECK([ax_tabs objectAtIndex:2] == third);
          CHECK([[(NSAccessibilityElement*)[ax_tabs objectAtIndex:0]
                     accessibilityLabel] isEqualToString:@"First"]);
          CHECK([[(NSAccessibilityElement*)[ax_tabs objectAtIndex:1]
                     accessibilityLabel] isEqualToString:@"Second"]);
          CHECK([[(NSAccessibilityElement*)[ax_tabs objectAtIndex:2]
                     accessibilityLabel] isEqualToString:@"Third"]);
        }
        id attr_tabs = nil;
        if ([group isAccessibilitySelectorAllowed:
                       @selector(accessibilityAttributeValue:)]) {
          attr_tabs = [group
              accessibilityAttributeValue:NSAccessibilityTabsAttribute];
        }
        CHECK([attr_tabs isKindOfClass:[NSArray class]]);
        CHECK([(NSArray*)attr_tabs count] == 3);
      }
      if (radio_element) {
        CHECK([[radio_element accessibilityRole]
                  isEqualToString:NSAccessibilityRadioButtonRole]);
        id value = [radio_element accessibilityValue];
        CHECK([value isKindOfClass:[NSNumber class]] &&
              [value intValue] == 1);
      }

      // Closing a selected middle tab selects the next tab at the same
      // position. It must be a different accessibility element so the focus
      // change is announced, and the ordered tabs list shows its new
      // position.
      tabs->set_tabs({{"one", "First"},
                      {"two", "Second"},
                      {"three", "Third"},
                      {"four", "Fourth"}},
                     2);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* middle_focus_before =
          [view accessibilityFocusedUIElement];
      CHECK([focused_label(middle_focus_before) isEqualToString:@"Third"]);
      tabs->set_tabs({{"one", "First"}, {"two", "Second"}, {"four", "Fourth"}},
                     2);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* middle_focus_after =
          [view accessibilityFocusedUIElement];
      CHECK(middle_focus_before != nil);
      CHECK(middle_focus_after != nil);
      CHECK(middle_focus_before != middle_focus_after);
      CHECK([focused_label(middle_focus_after) isEqualToString:@"Fourth"]);
      CHECK([focused_role(middle_focus_after)
                isEqualToString:NSAccessibilityRadioButtonRole]);
      if (group) {
        NSArray* after_close_tabs = nil;
        if ([group respondsToSelector:@selector(accessibilityTabs)])
          after_close_tabs = [group accessibilityTabs];
        CHECK(after_close_tabs != nil);
        CHECK(after_close_tabs.count == 3);
        if (after_close_tabs.count == 3) {
          CHECK([[(NSAccessibilityElement*)[after_close_tabs
                     objectAtIndex:0] accessibilityLabel]
                    isEqualToString:@"First"]);
          CHECK([[(NSAccessibilityElement*)[after_close_tabs
                     objectAtIndex:1] accessibilityLabel]
                    isEqualToString:@"Second"]);
          CHECK([[(NSAccessibilityElement*)[after_close_tabs
                     objectAtIndex:2] accessibilityLabel]
                    isEqualToString:@"Fourth"]);
          CHECK([after_close_tabs objectAtIndex:2] == middle_focus_after);
        }
      }

      // Closing a tab before the selected one keeps the same focused tab
      // element and moves it to a new position. VoiceOver needs a layout
      // change for that focused element with the new ordered position.
      kumiko_mac_a11y_set_post_hook_for_test(&record_a11y_notification,
                                             nullptr);
      tabs->set_tabs({{"one", "One"}, {"two", "Two"}, {"three", "Logs"}},
                     2);
      widget->root().set_focus(tabs);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* position_focus =
          [view accessibilityFocusedUIElement];
      CHECK([focused_label(position_focus) isEqualToString:@"Logs"]);
      g_a11y_notifications.clear();

      tabs->set_tabs({{"two", "Two"}, {"three", "Logs"}}, 1);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* moved_focus =
          [view accessibilityFocusedUIElement];
      CHECK(moved_focus == position_focus);
      CHECK(focused_tab_layout_update_count(
                (__bridge void*)moved_focus) == 1);
      if (group) {
        NSArray* moved_tabs = nil;
        if ([group respondsToSelector:@selector(accessibilityTabs)])
          moved_tabs = [group accessibilityTabs];
        CHECK(moved_tabs != nil);
        CHECK(moved_tabs.count == 2);
        if (moved_tabs.count == 2)
          CHECK([moved_tabs objectAtIndex:1] == moved_focus);
      }

      // Renaming another tab (changing its width and shifting the selected
      // one) keeps the same index and stays silent.
      g_a11y_notifications.clear();
      tabs->set_tabs({{"two", "Two with a wider title"},
                      {"three", "Logs"}},
                     1);
      kumiko::a11y::flush_changes();
      CHECK([view accessibilityFocusedUIElement] == position_focus);
      CHECK(focused_tab_layout_update_count(
                (__bridge void*)position_focus) == 0);

      // Closing a tab after the selected one leaves its index unchanged and
      // stays silent.
      tabs->set_tabs({{"one", "One"},
                      {"two", "Two with a wider title"},
                      {"three", "Logs"},
                      {"four", "Four"}},
                     2);
      kumiko::a11y::flush_changes();
      g_a11y_notifications.clear();
      NSAccessibilityElement* after_focus =
          [view accessibilityFocusedUIElement];
      CHECK([focused_label(after_focus) isEqualToString:@"Logs"]);
      tabs->set_tabs({{"one", "One"},
                      {"two", "Two with a wider title"},
                      {"three", "Logs"}},
                     2);
      kumiko::a11y::flush_changes();
      CHECK([view accessibilityFocusedUIElement] == after_focus);
      CHECK(focused_tab_layout_update_count(
                (__bridge void*)after_focus) == 0);

      // Losing focus updates the last reported focus; a position change
      // while unfocused and returning focus must not announce it.
      tabs->set_tabs({{"one", "One"}, {"two", "Two"}, {"three", "Logs"}}, 2);
      kumiko::a11y::flush_changes();
      g_a11y_notifications.clear();
      widget->root().set_focus(nullptr);
      kumiko::a11y::flush_changes();
      tabs->set_tabs({{"two", "Two"}, {"three", "Logs"}}, 1);
      kumiko::a11y::flush_changes();
      g_a11y_notifications.clear();
      widget->root().set_focus(tabs);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* refocused =
          [view accessibilityFocusedUIElement];
      CHECK([focused_label(refocused) isEqualToString:@"Logs"]);
      CHECK(focused_tab_layout_update_count(
                (__bridge void*)refocused) == 0);
      kumiko_mac_a11y_set_post_hook_for_test(nullptr, nullptr);

      // Removing the last tab keeps the strip focused. It reports the tab
      // group itself as the focused element and lists no tabs.
      tabs->set_items({}, -1);
      kumiko::a11y::flush_changes();
      id empty_focus = [view accessibilityFocusedUIElement];
      CHECK([focused_label(empty_focus) isEqualToString:@"Document tabs"]);
      CHECK([focused_role(empty_focus)
                isEqualToString:NSAccessibilityTabGroupRole]);
      CHECK(group != nil && empty_focus == group);
      if (group) {
        NSArray* empty_tabs = nil;
        if ([group respondsToSelector:@selector(accessibilityTabs)])
          empty_tabs = [group accessibilityTabs];
        CHECK(empty_tabs != nil);
        CHECK(empty_tabs.count == 0);
        id attr_empty = nil;
        if ([group isAccessibilitySelectorAllowed:
                       @selector(accessibilityAttributeValue:)]) {
          attr_empty = [group
              accessibilityAttributeValue:NSAccessibilityTabsAttribute];
        }
        CHECK([attr_empty isKindOfClass:[NSArray class]]);
        CHECK([(NSArray*)attr_empty count] == 0);
      }
    }

    // Dialog roles, names, descriptions and modal state.
    @autoreleasepool {
      auto* confirm = kumiko::show_confirm(
          widget->root(), "Confirm delete", "Delete key?",
          {.ok_label = "Delete", .cancel_label = "Cancel"});
      kumiko::a11y::flush_changes();
      auto find_dialog_element = [&]() -> NSAccessibilityElement* {
        for (NSAccessibilityElement* candidate in
             [view accessibilityChildren]) {
          NSString* subrole = [candidate accessibilitySubrole];
          if ([subrole isEqualToString:NSAccessibilityDialogSubrole])
            return candidate;
        }
        return nil;
      };
      NSAccessibilityElement* dialog_element = find_dialog_element();
      CHECK(dialog_element != nil);
      if (dialog_element) {
        CHECK([[dialog_element accessibilityRole]
                  isEqualToString:NSAccessibilityGroupRole]);
        CHECK([[dialog_element accessibilitySubrole]
                  isEqualToString:NSAccessibilityDialogSubrole]);
        CHECK([[dialog_element accessibilityLabel]
                  isEqualToString:@"Confirm delete"]);
        CHECK([[dialog_element accessibilityHelp]
                  isEqualToString:@"Delete key?"]);
        CHECK([dialog_element isAccessibilityModal]);
      }
      confirm->close();
      kumiko::a11y::flush_changes();
      CHECK(find_dialog_element() == nil);

      kumiko::DialogLayer::Options opts;
      opts.panel_size = {220, 90};
      opts.name = "Custom dialog";
      opts.description = "Custom description";
      auto panel = std::make_unique<kumiko::View>();
      panel->add_child(std::make_unique<kumiko::Button>("Panel OK"));
      kumiko::DialogLayer* custom = kumiko::DialogLayer::show(
          widget->root(), std::move(panel), opts);
      kumiko::a11y::flush_changes();
      dialog_element = find_dialog_element();
      CHECK(dialog_element != nil);
      if (dialog_element) {
        CHECK([[dialog_element accessibilityLabel]
                  isEqualToString:@"Custom dialog"]);
        CHECK([[dialog_element accessibilityHelp]
                  isEqualToString:@"Custom description"]);
        CHECK([dialog_element isAccessibilityModal]);
        custom->set_accessible_name("Renamed dialog");
        custom->set_accessible_description("Renamed description");
        kumiko::a11y::flush_changes();
        CHECK([[dialog_element accessibilityLabel]
                  isEqualToString:@"Renamed dialog"]);
        CHECK([[dialog_element accessibilityHelp]
                  isEqualToString:@"Renamed description"]);
      }
      custom->close();
      kumiko::a11y::flush_changes();

      kumiko::DialogLayer* unnamed = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(),
          kumiko::DialogLayer::Options{});
      kumiko::a11y::flush_changes();
      dialog_element = find_dialog_element();
      CHECK(dialog_element != nil);
      if (dialog_element) {
        CHECK([[dialog_element accessibilityRole]
                  isEqualToString:NSAccessibilityGroupRole]);
        CHECK([[dialog_element accessibilitySubrole]
                  isEqualToString:NSAccessibilityDialogSubrole]);
        CHECK([dialog_element accessibilityLabel] == nil);
        CHECK([dialog_element accessibilityHelp] == nil);
        CHECK([dialog_element isAccessibilityModal]);
      }
      unnamed->close();
      kumiko::a11y::flush_changes();

      auto find_labeled = [&](NSString* label) -> NSAccessibilityElement* {
        for (NSAccessibilityElement* candidate in
             [view accessibilityChildren]) {
          if ([[candidate accessibilityLabel] isEqualToString:label])
            return candidate;
        }
        return nil;
      };
      kumiko::DialogLayer::Options outer_opts;
      outer_opts.panel_size = {240, 110};
      outer_opts.name = "Outer dialog";
      outer_opts.description = "Outer description";
      kumiko::DialogLayer* outer = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(), outer_opts);
      kumiko::DialogLayer::Options inner_opts;
      inner_opts.panel_size = {180, 80};
      inner_opts.name = "Inner dialog";
      inner_opts.description = "Inner description";
      kumiko::DialogLayer* inner = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(), inner_opts);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* outer_element = find_labeled(@"Outer dialog");
      NSAccessibilityElement* inner_element = find_labeled(@"Inner dialog");
      CHECK(outer_element != nil);
      CHECK(inner_element != nil);
      if (outer_element) {
        CHECK([[outer_element accessibilitySubrole]
                  isEqualToString:NSAccessibilityDialogSubrole]);
        CHECK([[outer_element accessibilityHelp]
                  isEqualToString:@"Outer description"]);
        CHECK([outer_element isAccessibilityModal]);
      }
      if (inner_element) {
        CHECK([[inner_element accessibilitySubrole]
                  isEqualToString:NSAccessibilityDialogSubrole]);
        CHECK([[inner_element accessibilityHelp]
                  isEqualToString:@"Inner description"]);
        CHECK([inner_element isAccessibilityModal]);
        CHECK([inner_element isAccessibilityFocused]);
      }
      inner->close();
      outer->close();
      kumiko::a11y::flush_changes();
      CHECK(find_dialog_element() == nil);
    }

    // Dialog announcements are posted after the focus notification settles.
    @autoreleasepool {
      (void)[view accessibilityChildren];
      kumiko::a11y::flush_changes();
      kumiko_mac_a11y_set_post_hook_for_test(&record_a11y_notification,
                                             nullptr);
      NSString* role_description = NSAccessibilityRoleDescription(
          NSAccessibilityWindowRole, NSAccessibilityDialogSubrole);
      CHECK(role_description != nil && [role_description length] > 0);
      const char* role_utf8 =
          role_description ? [role_description UTF8String] : nullptr;
      const std::string role_text = role_utf8 ? role_utf8 : "";

      g_a11y_notifications.clear();
      auto* confirm = kumiko::show_confirm(
          widget->root(), "Confirm delete", "Delete key?",
          {.ok_label = "Delete", .cancel_label = "Cancel"});
      kumiko::a11y::flush_changes();
      CHECK(wait_for_announcement_count(1, 2.0));
      spin_run_loop(0.4);
      CHECK(announcement_count() == 1);
      const size_t focus_index = [&]() {
        for (size_t i = 0; i < g_a11y_notifications.size(); ++i)
          if (g_a11y_notifications[i].focus_changed) return i;
        return g_a11y_notifications.size();
      }();
      const size_t announcement_index = [&]() {
        for (size_t i = 0; i < g_a11y_notifications.size(); ++i)
          if (g_a11y_notifications[i].announcement_requested) return i;
        return g_a11y_notifications.size();
      }();
      CHECK(focus_index < announcement_index);
      if (announcement_index < g_a11y_notifications.size()) {
        const RecordedA11yNotification& announced =
            g_a11y_notifications[announcement_index];
        CHECK(announced.element == (__bridge void*)window);
        CHECK(announced.has_priority &&
              announced.priority ==
                  static_cast<long>(NSAccessibilityPriorityMedium));
        CHECK(announced.announcement_text.find("Confirm delete") !=
              std::string::npos);
        CHECK(announced.announcement_text.find("Delete key?") !=
              std::string::npos);
        if (!role_text.empty())
          CHECK(announced.announcement_text.find(role_text) !=
                std::string::npos);
      }

      const size_t before_tab = announcement_count();
      widget->root().dispatch_key(
          {kumiko::KeyKind::Down, 0, kumiko::kKeyTab});
      kumiko::a11y::flush_changes();
      CHECK([focused_label([view accessibilityFocusedUIElement])
                isEqualToString:@"Cancel"]);
      spin_run_loop(0.5);
      CHECK(announcement_count() == before_tab);
      confirm->set_accessible_name("Confirm renamed");
      kumiko::a11y::flush_changes();
      spin_run_loop(0.5);
      CHECK(announcement_count() == before_tab);
      confirm->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.1);

      g_a11y_notifications.clear();
      kumiko::DialogLayer::Options outer_opts;
      outer_opts.panel_size = {240, 120};
      outer_opts.name = "Outer announcement";
      outer_opts.description = "Outer description";
      auto outer_panel = std::make_unique<kumiko::View>();
      auto* outer_button =
          outer_panel->add_child(std::make_unique<kumiko::Button>("Outer OK"));
      outer_button->set_bounds({10, 10, 100, 24});
      kumiko::DialogLayer* outer = kumiko::DialogLayer::show(
          widget->root(), std::move(outer_panel), outer_opts);
      kumiko::a11y::flush_changes();
      CHECK(wait_for_announcement_count(1, 2.0));
      spin_run_loop(0.4);
      CHECK(announcement_count() == 1);

      g_a11y_notifications.clear();
      kumiko::DialogLayer::Options nested_opts;
      nested_opts.panel_size = {180, 80};
      nested_opts.name = "Nested announcement";
      nested_opts.description = "Nested description";
      kumiko::DialogLayer* nested = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(), nested_opts);
      kumiko::a11y::flush_changes();
      CHECK(wait_for_announcement_count(1, 2.0));
      spin_run_loop(0.4);
      CHECK(announcement_count() == 1);
      const RecordedA11yNotification* nested_announcement =
          last_announcement();
      CHECK(nested_announcement != nullptr);
      if (nested_announcement) {
        CHECK(nested_announcement->announcement_text.find(
                  "Nested announcement") != std::string::npos);
        CHECK(nested_announcement->announcement_text.find(
                  "Nested description") != std::string::npos);
        CHECK(nested_announcement->announcement_text.find(
                  "Outer announcement") == std::string::npos);
      }
      g_a11y_notifications.clear();
      nested->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.5);
      CHECK(announcement_count() == 0);
      outer->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.1);

      g_a11y_notifications.clear();
      kumiko::DialogLayer::Options brief_opts;
      brief_opts.panel_size = {200, 90};
      brief_opts.name = "Brief dialog";
      brief_opts.description = "Brief description";
      kumiko::DialogLayer* brief = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(), brief_opts);
      kumiko::a11y::flush_changes();
      brief->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.6);
      CHECK(announcement_count() == 0);

      g_a11y_notifications.clear();
      kumiko::DialogLayer* silent = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(),
          kumiko::DialogLayer::Options{});
      kumiko::a11y::flush_changes();
      spin_run_loop(0.6);
      CHECK(announcement_count() == 0);
      silent->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.1);

      g_a11y_notifications.clear();
      kumiko::DialogLayer::Options reopen_opts;
      reopen_opts.panel_size = {200, 90};
      reopen_opts.name = "Reopen dialog";
      reopen_opts.description = "Reopen description";
      kumiko::DialogLayer* first = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(), reopen_opts);
      kumiko::a11y::flush_changes();
      CHECK(wait_for_announcement_count(1, 2.0));
      spin_run_loop(0.4);
      CHECK(announcement_count() == 1);
      first->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.1);
      kumiko::DialogLayer* second = kumiko::DialogLayer::show(
          widget->root(), std::make_unique<kumiko::View>(), reopen_opts);
      kumiko::a11y::flush_changes();
      CHECK(wait_for_announcement_count(2, 2.0));
      spin_run_loop(0.4);
      CHECK(announcement_count() == 2);
      const RecordedA11yNotification* reopened = last_announcement();
      CHECK(reopened != nullptr);
      if (reopened) {
        CHECK(reopened->announcement_text.find("Reopen dialog") !=
              std::string::npos);
      }
      second->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.1);

      g_a11y_notifications.clear();
      kumiko::DialogLayer::Options password_opts;
      password_opts.panel_size = {240, 120};
      password_opts.name = "Sign in dialog";
      password_opts.description = "Enter password";
      auto password_panel = std::make_unique<kumiko::View>();
      auto* dialog_password =
          password_panel->add_child(std::make_unique<kumiko::TextField>());
      dialog_password->set_bounds({10, 10, 180, 28});
      dialog_password->set_accessible_name("Secret field");
      dialog_password->set_text("DialogSecret42");
      dialog_password->set_password(true);
      kumiko::DialogLayer* password_dialog = kumiko::DialogLayer::show(
          widget->root(), std::move(password_panel), password_opts);
      kumiko::a11y::flush_changes();
      CHECK(wait_for_announcement_count(1, 2.0));
      spin_run_loop(0.4);
      CHECK(announcement_count() == 1);
      const RecordedA11yNotification* password_announcement =
          last_announcement();
      CHECK(password_announcement != nullptr);
      if (password_announcement) {
        CHECK(password_announcement->announcement_text.find(
                  "Sign in dialog") != std::string::npos);
        CHECK(password_announcement->announcement_text.find(
                  "Enter password") != std::string::npos);
        CHECK(password_announcement->announcement_text.find(
                  "DialogSecret42") == std::string::npos);
      }
      password_dialog->close();
      kumiko::a11y::flush_changes();
      spin_run_loop(0.1);
      kumiko_mac_a11y_set_post_hook_for_test(nullptr, nullptr);
    }

    // Password subrole, hidden text and text widget names.
    @autoreleasepool {
      auto* secret =
          box->add_child(std::make_unique<kumiko::TextField>());
      secret->set_bounds({10, 300, 200, 28});
      secret->set_accessible_name("Password field");
      secret->set_text("TopSecret-密碼");
      auto* plain = box->add_child(std::make_unique<kumiko::TextField>());
      plain->set_bounds({10, 332, 200, 28});
      plain->set_placeholder("Plain placeholder");
      auto* area = box->add_child(std::make_unique<kumiko::TextArea>());
      area->set_bounds({10, 364, 220, 40});
      area->set_placeholder("Notes placeholder");
      kumiko::a11y::flush_changes();
      auto find_by_label = [&](NSString* label) -> NSAccessibilityElement* {
        for (NSAccessibilityElement* candidate in
             [view accessibilityChildren]) {
          if ([[candidate accessibilityLabel] isEqualToString:label])
            return candidate;
        }
        return nil;
      };
      NSAccessibilityElement* secret_element =
          find_by_label(@"Password field");
      NSAccessibilityElement* plain_element =
          find_by_label(@"Plain placeholder");
      NSAccessibilityElement* area_element =
          find_by_label(@"Notes placeholder");
      CHECK(secret_element != nil);
      CHECK(plain_element != nil);
      CHECK(area_element != nil);
      NSString* plain_subrole =
          plain_element ? [plain_element accessibilitySubrole] : nil;
      CHECK(secret_element &&
            ![[secret_element accessibilitySubrole]
                isEqualToString:NSAccessibilitySecureTextFieldSubrole]);

      area->set_accessible_name("Message notes");
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* renamed_area = find_by_label(@"Message notes");
      CHECK(renamed_area != nil && renamed_area == area_element);
      area->set_placeholder("Other notes");
      kumiko::a11y::flush_changes();
      CHECK(find_by_label(@"Message notes") == area_element);
      plain->set_accessible_name("Plain name");
      kumiko::a11y::flush_changes();
      CHECK(find_by_label(@"Plain name") == plain_element);
      CHECK([plain_element accessibilityLabel] != nil);
      if (plain_element) {
        NSString* current_subrole = [plain_element accessibilitySubrole];
        CHECK(current_subrole == plain_subrole ||
              (current_subrole &&
               [current_subrole isEqualToString:plain_subrole]));
      }

      g_a11y_notifications.clear();
      kumiko_mac_a11y_set_post_hook_for_test(&record_a11y_notification,
                                             nullptr);
      secret->set_password(true);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* password_element =
          find_by_label(@"Password field");
      CHECK(password_element == secret_element);
      if (password_element) {
        CHECK([[password_element accessibilitySubrole]
                  isEqualToString:NSAccessibilitySecureTextFieldSubrole]);
        CHECK([password_element accessibilityValue] == nil);
      }
      bool saw_password_layout = false;
      bool saw_value_changed = false;
      for (const RecordedA11yNotification& recorded : g_a11y_notifications) {
        if (recorded.selected_text_changed) {
          CHECK(false);
        }
        if (recorded.layout_changed &&
            recorded.element == (__bridge void*)password_element &&
            recorded.has_ui_elements &&
            recorded.ui_elements.size() == 1 &&
            recorded.ui_elements[0] == (__bridge void*)password_element)
          saw_password_layout = true;
        if (recorded.value_changed &&
            recorded.element == (__bridge void*)password_element)
          saw_value_changed = true;
      }
      CHECK(saw_password_layout);
      CHECK(saw_value_changed);
      if (plain_element) {
        NSString* current_subrole = [plain_element accessibilitySubrole];
        CHECK(current_subrole == plain_subrole ||
              (current_subrole &&
               [current_subrole isEqualToString:plain_subrole]));
      }

      if (password_element) {
        g_a11y_notifications.clear();
        [(id)password_element setAccessibilityValue:@"ChangedSecret"];
        kumiko::a11y::flush_changes();
        CHECK(secret->text() == "ChangedSecret");
        for (const RecordedA11yNotification& recorded :
             g_a11y_notifications) {
          if (recorded.selected_text_changed) CHECK(false);
        }
        NSAccessibilityElement* after_value =
            find_by_label(@"Password field");
        CHECK(after_value == password_element);
        if (after_value) {
          CHECK([after_value accessibilityValue] == nil);
          CHECK([[after_value accessibilitySubrole]
                    isEqualToString:NSAccessibilitySecureTextFieldSubrole]);
        }
      }

      g_a11y_notifications.clear();
      kumiko_mac_a11y_set_post_hook_for_test(&record_a11y_notification,
                                             nullptr);
      secret->set_password(false);
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* visible_element =
          find_by_label(@"Password field");
      CHECK(visible_element == secret_element);
      if (visible_element) {
        CHECK(![[visible_element accessibilitySubrole]
                  isEqualToString:NSAccessibilitySecureTextFieldSubrole]);
        CHECK([[visible_element accessibilityValue]
                  isEqualToString:@"ChangedSecret"]);
      }
      kumiko_mac_a11y_set_post_hook_for_test(nullptr, nullptr);
      (void)secret;
      (void)plain;
      (void)area;
    }

    // Expanded is offered only by expandable nodes; mixed check boxes use 2.
    @autoreleasepool {
      auto find_top =
          [&](NSString* label, NSString* role) -> NSAccessibilityElement* {
        for (NSAccessibilityElement* candidate in
             [view accessibilityChildren]) {
          if ([[candidate accessibilityLabel] isEqualToString:label] &&
              [[candidate accessibilityRole] isEqualToString:role])
            return candidate;
        }
        return nil;
      };
      auto no_expanded = [&](NSAccessibilityElement* candidate) {
        CHECK(candidate != nil);
        if (!candidate) return;
        CHECK(![candidate isAccessibilitySelectorAllowed:
                         @selector(isAccessibilityExpanded)]);
        CHECK(![candidate isAccessibilitySelectorAllowed:
                         @selector(setAccessibilityExpanded:)]);
        NSArray* names = [candidate accessibilityAttributeNames];
        CHECK(![names containsObject:NSAccessibilityExpandedAttribute]);
        CHECK(![candidate isAccessibilityExpanded]);
        CHECK([candidate accessibilityAttributeValue:
                           NSAccessibilityExpandedAttribute] == nil);
      };
      auto has_expanded = [&](NSAccessibilityElement* candidate, bool expected) {
        CHECK(candidate != nil);
        if (!candidate) return;
        CHECK([candidate isAccessibilitySelectorAllowed:
                        @selector(isAccessibilityExpanded)]);
        CHECK(![candidate isAccessibilitySelectorAllowed:
                         @selector(setAccessibilityExpanded:)]);
        NSArray* names = [candidate accessibilityAttributeNames];
        CHECK([names containsObject:NSAccessibilityExpandedAttribute]);
        CHECK([candidate isAccessibilityExpanded] == expected);
        id value = [candidate accessibilityAttributeValue:
                                 NSAccessibilityExpandedAttribute];
        CHECK([value isKindOfClass:[NSNumber class]] &&
              [value boolValue] == expected);
      };
      auto check_value = [&](NSAccessibilityElement* candidate, int expected) {
        CHECK(candidate != nil);
        if (!candidate) return;
        id value = [candidate accessibilityValue];
        CHECK([value isKindOfClass:[NSNumber class]] &&
              [value intValue] == expected);
      };

      auto* plain_button =
          box->add_child(std::make_unique<kumiko::Button>("Plain action"));
      plain_button->set_bounds({10, 0, 110, 24});
      auto* plain_radio = box->add_child(
          std::make_unique<kumiko::RadioButton>("Plain radio", true));
      plain_radio->set_bounds({10, 28, 120, 24});
      auto* plain_slider =
          box->add_child(std::make_unique<kumiko::Slider>());
      plain_slider->set_bounds({10, 56, 160, 24});
      plain_slider->set_value(60.0);
      auto* plain_check = box->add_child(
          std::make_unique<kumiko::CheckBox>("Plain check", true));
      plain_check->set_bounds({10, 84, 120, 24});
      auto* plain_field =
          box->add_child(std::make_unique<kumiko::TextField>());
      plain_field->set_bounds({10, 112, 160, 28});
      plain_field->set_accessible_name("Plain field");
      plain_field->set_text("plain");
      auto* plain_group = box->add_child(
          std::make_unique<kumiko::GroupBox>("Plain group"));
      plain_group->set_bounds({10, 144, 160, 50});
      auto* plain_switch = box->add_child(
          std::make_unique<kumiko::Switch>("Plain switch", true));
      plain_switch->set_bounds({10, 198, 140, 24});
      kumiko::a11y::flush_changes();

      NSAccessibilityElement* plain_button_element =
          find_top(@"Plain action", NSAccessibilityButtonRole);
      NSAccessibilityElement* plain_radio_element =
          find_top(@"Plain radio", NSAccessibilityRadioButtonRole);
      NSAccessibilityElement* plain_slider_element =
          find_top(@"Slider", NSAccessibilitySliderRole);
      NSAccessibilityElement* plain_check_element =
          find_top(@"Plain check", NSAccessibilityCheckBoxRole);
      NSAccessibilityElement* plain_field_element =
          find_top(@"Plain field", NSAccessibilityTextFieldRole);
      NSAccessibilityElement* plain_group_element =
          find_top(@"Plain group", NSAccessibilityGroupRole);
      NSAccessibilityElement* plain_switch_element =
          find_top(@"Plain switch", NSAccessibilityCheckBoxRole);
      no_expanded(plain_button_element);
      no_expanded(plain_radio_element);
      no_expanded(plain_slider_element);
      no_expanded(plain_check_element);
      no_expanded(plain_field_element);
      no_expanded(plain_group_element);
      no_expanded(plain_switch_element);
      check_value(plain_radio_element, 1);
      check_value(plain_check_element, 1);
      check_value(plain_switch_element, 1);
      plain_switch->set_on(false);
      kumiko::a11y::flush_changes();
      check_value(plain_switch_element, 0);

      auto* combo = box->add_child(std::make_unique<kumiko::ComboBox>());
      combo->set_bounds({10, 226, 160, 26});
      combo->set_placeholder("Expandable combo");
      combo->set_items({"Alpha", "Beta"});
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* combo_element =
          find_top(@"Expandable combo", NSAccessibilityPopUpButtonRole);
      CHECK(combo_element != nil);
      if (combo_element) {
        has_expanded(combo_element, false);
        CHECK([combo_element accessibilityPerformPress]);
        kumiko::a11y::flush_changes();
        combo_element = find_top(@"Expandable combo",
                                 NSAccessibilityPopUpButtonRole);
        has_expanded(combo_element, true);
        widget->root().dispatch_key(
            {kumiko::KeyKind::Down, 0, kumiko::kKeyEscape});
        kumiko::a11y::flush_changes();
        combo_element = find_top(@"Expandable combo",
                                 NSAccessibilityPopUpButtonRole);
        has_expanded(combo_element, false);
      }

      auto* bar = box->add_child(std::make_unique<kumiko::MenuBarView>());
      bar->set_bounds({10, 256, 220, kumiko::MenuBarView::kHeight});
      kumiko::Menu tools_menu;
      tools_menu.title = "Tools";
      kumiko::MenuItem open_tool;
      open_tool.id = 1;
      open_tool.label = "Open tool";
      tools_menu.add(open_tool);
      kumiko::MenuItem recent_tools;
      recent_tools.label = "Recent tools";
      kumiko::MenuItem alpha_tool;
      alpha_tool.id = 2;
      alpha_tool.label = "Alpha tool";
      recent_tools.submenu.push_back(alpha_tool);
      tools_menu.add(recent_tools);
      bar->set_menus({tools_menu}, [](int) {});
      kumiko::a11y::flush_changes();
      auto find_bar_menu = [&]() -> NSAccessibilityElement* {
        NSAccessibilityElement* bar_element =
            find_top(@"Menu bar", NSAccessibilityMenuBarRole);
        if (!bar_element) return nil;
        for (NSAccessibilityElement* child in
             [bar_element accessibilityChildren]) {
          if ([[child accessibilityLabel] isEqualToString:@"Tools"] &&
              [[child accessibilityRole]
                  isEqualToString:NSAccessibilityMenuRole])
            return child;
        }
        return nil;
      };
      NSAccessibilityElement* bar_menu = find_bar_menu();
      CHECK(bar_menu != nil);
      if (bar_menu) {
        has_expanded(bar_menu, false);
        CHECK([bar_menu accessibilityPerformPress]);
        kumiko::a11y::flush_changes();
        bar_menu = find_bar_menu();
        has_expanded(bar_menu, true);
      }

      NSAccessibilityElement* popup_menu = nil;
      for (NSAccessibilityElement* candidate in
           [view accessibilityChildren]) {
        if (bar_menu && candidate == bar_menu) continue;
        if ([[candidate accessibilityLabel] isEqualToString:@"Tools"] &&
            [[candidate accessibilityRole]
                isEqualToString:NSAccessibilityMenuRole]) {
          popup_menu = candidate;
        }
      }
      CHECK(popup_menu != nil);
      NSAccessibilityElement* open_tool_element = nil;
      NSAccessibilityElement* recent_tool_element = nil;
      if (popup_menu) {
        for (NSAccessibilityElement* child in
             [popup_menu accessibilityChildren]) {
          NSString* label = [child accessibilityLabel];
          if ([label isEqualToString:@"Open tool"]) open_tool_element = child;
          if ([label isEqualToString:@"Recent tools"])
            recent_tool_element = child;
        }
      }
      CHECK(open_tool_element != nil);
      CHECK(recent_tool_element != nil);
      no_expanded(open_tool_element);
      if (recent_tool_element) {
        has_expanded(recent_tool_element, false);
        CHECK([recent_tool_element accessibilityPerformPress]);
        kumiko::a11y::flush_changes();
        popup_menu = nil;
        for (NSAccessibilityElement* candidate in
             [view accessibilityChildren]) {
          if (bar_menu && candidate == bar_menu) continue;
          if ([[candidate accessibilityLabel] isEqualToString:@"Tools"] &&
              [[candidate accessibilityRole]
                  isEqualToString:NSAccessibilityMenuRole]) {
            popup_menu = candidate;
          }
        }
        recent_tool_element = nil;
        if (popup_menu) {
          for (NSAccessibilityElement* child in
               [popup_menu accessibilityChildren]) {
            if ([[child accessibilityLabel]
                    isEqualToString:@"Recent tools"])
              recent_tool_element = child;
          }
        }
        has_expanded(recent_tool_element, true);
        widget->root().dispatch_key(
            {kumiko::KeyKind::Down, 0, kumiko::kKeyEscape});
        kumiko::a11y::flush_changes();
        has_expanded(recent_tool_element, false);
        widget->root().dispatch_key(
            {kumiko::KeyKind::Down, 0, kumiko::kKeyEscape});
        kumiko::a11y::flush_changes();
        CHECK(!bar->menu_open());
        has_expanded(find_bar_menu(), false);
      }

      auto* toggle_item = box->add_child(
          std::make_unique<ToggleExpandableView>(
              "Toggleable item", kumiko::a11y::Role::TreeItem));
      toggle_item->set_bounds({10, 286, 160, 24});
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* toggle_element =
          find_top(@"Toggleable item", NSAccessibilityRowRole);
      CHECK(toggle_element != nil);
      if (toggle_element) {
        no_expanded(toggle_element);
        toggle_item->set_state(true, false);
        kumiko::a11y::flush_changes();
        toggle_element = find_top(@"Toggleable item", NSAccessibilityRowRole);
        has_expanded(toggle_element, false);
        toggle_item->set_state(true, true);
        kumiko::a11y::flush_changes();
        toggle_element = find_top(@"Toggleable item", NSAccessibilityRowRole);
        has_expanded(toggle_element, true);
        toggle_item->set_state(false, false);
        kumiko::a11y::flush_changes();
        toggle_element = find_top(@"Toggleable item", NSAccessibilityRowRole);
        no_expanded(toggle_element);
      }

      auto* tri_check = box->add_child(
          std::make_unique<kumiko::CheckBox>("Tri-state check", false));
      tri_check->set_bounds({10, 316, 160, 24});
      kumiko::a11y::flush_changes();
      NSAccessibilityElement* tri_element =
          find_top(@"Tri-state check", NSAccessibilityCheckBoxRole);
      CHECK(tri_element != nil);
      if (tri_element) {
        auto value_notified = [&]() {
          for (const RecordedA11yNotification& recorded :
               g_a11y_notifications) {
            if (recorded.value_changed &&
                recorded.element == (__bridge void*)tri_element)
              return true;
          }
          return false;
        };
        check_value(tri_element, 0);
        kumiko_mac_a11y_set_post_hook_for_test(&record_a11y_notification,
                                               nullptr);
        g_a11y_notifications.clear();
        tri_check->set_checked(true);
        kumiko::a11y::flush_changes();
        check_value(tri_element, 1);
        CHECK(value_notified());

        g_a11y_notifications.clear();
        tri_check->set_indeterminate(true);
        kumiko::a11y::flush_changes();
        check_value(tri_element, 2);
        CHECK(value_notified());

        g_a11y_notifications.clear();
        CHECK([tri_element accessibilityPerformPress]);
        kumiko::a11y::flush_changes();
        check_value(tri_element, 1);
        CHECK(value_notified());

        g_a11y_notifications.clear();
        tri_check->set_indeterminate(true);
        kumiko::a11y::flush_changes();
        check_value(tri_element, 2);
        CHECK(value_notified());

        g_a11y_notifications.clear();
        tri_check->set_checked(false);
        kumiko::a11y::flush_changes();
        check_value(tri_element, 0);
        CHECK(value_notified());
        kumiko_mac_a11y_set_post_hook_for_test(nullptr, nullptr);
      }
    }

    // Window and accessibility titles follow set_title.
    {
      const std::string title_utf8 = "Документ 42";
      NSString* expected = [NSString stringWithUTF8String:title_utf8.c_str()];
      widget->window()->set_title(title_utf8);
      CHECK([[window title] isEqualToString:expected]);
      CHECK([[window accessibilityTitle] isEqualToString:expected]);
      widget->window()->set_title("");
      CHECK([[window title] length] == 0);
      CHECK([[window accessibilityTitle] length] == 0);
      widget->window()->set_title("bad\xFF");
      NSString* sanitized =
          [NSString stringWithUTF8String:"bad\xEF\xBF\xBD"];
      CHECK([[window title] isEqualToString:sanitized]);
      CHECK([[window accessibilityTitle] isEqualToString:sanitized]);
    }

    // Avoid AppKit terminating the process during widget teardown outside
    // a running event loop; the process exits immediately afterwards.
    (void)widget.release();
    if (g_failures == 0) std::printf("macos a11y: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
  }
}
