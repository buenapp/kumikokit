#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/geometry.h"

namespace kumiko {

// An attributed range within a composition (preedit) string. Byte
// offsets into IMEComposition::text.
struct IMESpan {
  size_t begin = 0, end = 0;
  // The conversion-target clause is drawn with a thick underline; other
  // clauses get a thin one.
  bool thick_underline = false;
};

// Inline composition state driven by the platform input method.
struct IMEComposition {
  std::string text;            // preedit, UTF-8
  std::vector<IMESpan> spans;  // covering text (may be empty = plain)
  size_t caret = 0;            // caret offset within text, bytes
};

// Implemented by text-input widgets (TextField). The platform backend
// drives composition updates on the focused widget; the widget renders
// the preedit inline and reports the caret rect so the IM can place its
// candidate window. The four ime_composition_*() calls that change the
// composition may delete the target or its window.
class IMETarget {
 public:
  virtual ~IMETarget() = default;

  virtual void ime_composition_begin() = 0;
  virtual void ime_composition_update(const IMEComposition& comp) = 0;
  // Inserts committed text at the caret and ends the composition.
  virtual void ime_composition_commit(std::string_view utf8) = 0;
  // Ends the composition without committing.
  virtual void ime_composition_cancel() = 0;

  // True while a composition is active.
  virtual bool ime_composing() const = 0;

  // Current composition; meaningful while ime_composing().
  virtual const IMEComposition& ime_composition() const = 0;

  // Insertion caret rect in window-client coordinates, for IM
  // candidate-window placement.
  virtual Rect ime_caret_rect() const = 0;

  // Rect of the insertion point before byte `offset` of the composition
  // text, in window-client coordinates, for input methods that place their
  // candidate window at a clause.
  virtual Rect ime_rect_at(size_t /*offset*/) const {
    return ime_caret_rect();
  }

  // True when the target holds secret text (for example a password field).
  // Platform input methods must not receive its keystrokes or composition;
  // keys go straight to the app instead.
  virtual bool ime_is_password() const { return false; }
};

}  // namespace kumiko
