// Kumiko Kit Haiku clipboard — BClipboard("system"), "text/plain" B_MIME_TYPE.

#include <Clipboard.h>
#include <Message.h>
#include <TypeConstants.h>

#include <string>

#include "kumikokit/clipboard.h"

namespace kumiko {
namespace {

class HaikuClipboard final : public Clipboard {
 public:
  void set_text(std::string_view utf8) override {
    BClipboard clip("system");
    if (!clip.Lock()) return;
    clip.Clear();
    BMessage* data = clip.Data();
    if (data)
      data->AddData("text/plain", B_MIME_TYPE, utf8.data(), utf8.size());
    clip.Commit();
    clip.Unlock();
  }

  std::string get_text() override {
    BClipboard clip("system");
    std::string out;
    if (!clip.Lock()) return out;
    BMessage* data = clip.Data();
    if (data) {
      const char* text = nullptr;
      ssize_t length = 0;
      if (data->FindData("text/plain", B_MIME_TYPE,
                         reinterpret_cast<const void**>(&text),
                         &length) == B_OK)
        out.assign(text, length);
    }
    clip.Unlock();
    return out;
  }

  bool has_text() override {
    BClipboard clip("system");
    if (!clip.Lock()) return false;
    BMessage* data = clip.Data();
    bool has = data && data->HasData("text/plain", B_MIME_TYPE);
    clip.Unlock();
    return has;
  }
};

}  // namespace

Clipboard& Clipboard::instance() {
  static HaikuClipboard clipboard;
  return clipboard;
}

}  // namespace kumiko
