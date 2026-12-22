#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

#include "kumikokit/canvas.h"
#include "kumikokit/geometry.h"
#include "kumikokit/image.h"

// Tree-row decorations for virtualized tree lists.
//
// The default classic-modern style draws dotted trunks and elbows, boxed
// +/- expanders and two-tone folder/key icons. Applications can replace the
// metrics, connector/expander rendering and icon painting through TreeStyle
// so custom tree views do not need to reimplement connector geometry.
// Turning connections off with set_connections_enabled(false) restores the
// older bare-chevron layout.
namespace kumiko {

struct TreeRowInfo {
  int depth = 0;
  bool is_folder = false;
  bool expanded = false;
  bool has_next_sibling = false;
  bool has_previous_sibling = false;
  // Bit l is set when the tree trunk at ancestor column l passes through
  // this row (for l < depth - 1; the direct parent column is always
  // drawn according to has_next_sibling).
  uint32_t connector_mask = 0;
};

// Optional painting hook for row icons. Return true when the provider
// painted the icon; false falls back to KumikoKit's built-in vector icon.
// Native OS folder-icon loaders implement paint_folder; paint_key and
// paint_server may be left at their defaults.
class TreeIconProvider {
 public:
  virtual ~TreeIconProvider() = default;
  // Drops cached icon bitmaps so the next paint reloads them from the OS.
  // Implementations with a cache override this; called when the system
  // icon theme or appearance changes.
  virtual void invalidate_cache() const {}
  virtual bool paint_folder(Canvas& canvas, Point top_left, float size,
                            bool selected, bool expanded,
                            bool is_folder_key) const {
    (void)canvas;
    (void)top_left;
    (void)size;
    (void)selected;
    (void)expanded;
    (void)is_folder_key;
    return false;
  }
  virtual bool paint_key(Canvas& canvas, Point top_left, float size,
                         bool selected) const {
    (void)canvas;
    (void)top_left;
    (void)size;
    (void)selected;
    return false;
  }
  virtual bool paint_server(Canvas& canvas, Point top_left, float size,
                            bool selected) const {
    (void)canvas;
    (void)top_left;
    (void)size;
    (void)selected;
    return false;
  }
};

// Loads one native folder icon bitmap at `pixel_size` device pixels.
// Returning nullptr means no native icon is available and paint_folder
// falls back to the vector artwork.
using TreeFolderIconLoader =
    std::function<std::shared_ptr<Image>(int pixel_size, bool expanded)>;

// Built-in TreeIconProvider backed by the platform folder-icon loader
// (Win32 shell, macOS NSWorkspace, freedesktop icon themes on Unix).
// Decoded icons are cached by device-pixel size and open/closed state.
// A custom loader can be supplied for tests or alternate icon sources.
class NativeTreeIconProvider final : public TreeIconProvider {
 public:
  explicit NativeTreeIconProvider(TreeFolderIconLoader loader = {});
  ~NativeTreeIconProvider() override;
  void invalidate_cache() const override;

  bool paint_folder(Canvas& canvas, Point top_left, float size,
                    bool selected, bool expanded,
                    bool is_folder_key) const override;

 private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

enum class TreeConnectorStyle {
  None,
  Dotted,
};

enum class TreeExpanderStyle {
  Chevron,
  PlusMinusBox,
};

struct TreeStyle {
  TreeConnectorStyle connectors = TreeConnectorStyle::Dotted;
  TreeExpanderStyle expander = TreeExpanderStyle::PlusMinusBox;
  // Crisp styles snap boxes and connectors to whole pixels and use 1 px
  // square dots on a 2 px grid. Non-crisp keeps the soft classic-modern look.
  bool crisp = false;
  bool bold_folders = true;
  float row_height = 28.0f;
  float base_center_x = 26.0f;
  float indent = 18.0f;
  float expander_size = 14.0f;
  float icon_offset = 14.0f;
  float label_offset = 38.0f;
  float icon_size = 16.0f;
  float font_size = 12.5f;
  Color selected_text = Color::rgb(0x16, 0x3b, 0x6f);
  std::shared_ptr<const TreeIconProvider> icon_provider;
};

namespace tree {

bool connections_enabled();
void set_connections_enabled(bool enabled);

TreeStyle classic_modern_style();
TreeStyle sharp_classic_style();
TreeStyle modern_style();
const TreeStyle& style();
void set_style(const TreeStyle& style);
void reset_style();

// Process-wide native folder icon provider. Assign it to TreeStyle's
// icon_provider to opt a tree into OS folder icons; rows fall back to the
// vector folder when the platform has no suitable icon.
std::shared_ptr<const TreeIconProvider> native_icon_provider();

// Clears cached native folder icons (both the active TreeStyle provider and
// the process-wide native provider) so the next paint reloads them from the
// OS. Platform backends call this after icon-theme or appearance changes; a
// repaint of visible tree views is still up to the caller/backend.
void refresh_native_icons();

// Layout metrics. Row height and indentation follow the active style so
// the owning list model can query them without knowing the flag state.
float row_height();
float column_center_x(int depth);
float expander_size();
float icon_left(int depth);
float label_left(int depth);

// Painting helpers. `row` is the row view's local rect. All helpers are
// no-ops or fall back to the legacy look when connections are disabled.
void paint_row_background(Canvas& canvas, const Rect& row, bool selected,
                          bool hovered);
void paint_connectors(Canvas& canvas, const Rect& row,
                      const TreeRowInfo& info);
void paint_expander(Canvas& canvas, const Rect& row, const TreeRowInfo& info,
                    bool hovered);
// `top_left` is a size-aligned icon box in the row's icon column.
void paint_folder_icon(Canvas& canvas, Point top_left, bool selected,
                       bool is_folder_key, bool expanded = false);
void paint_key_icon(Canvas& canvas, Point top_left, bool selected);
void paint_server_icon(Canvas& canvas, Point top_left, bool selected);
// Draws a clipped, ellipsized label with the style font/baseline and
// selection color. `x` and `max_right` are row-local horizontal bounds.
void paint_label(Canvas& canvas, const Rect& row, float x, float max_right,
                 std::string_view text, bool selected, bool is_folder,
                 bool dim = false);

}  // namespace tree
}  // namespace kumiko
