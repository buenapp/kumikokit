#include "kumikokit/notify.h"

#include <Application.h>
#include <Notification.h>

namespace kumiko {

// Haiku system notification; without a BApplication (headless tests)
// there is no roster connection, so no-op.
void notify(const std::string& title, const std::string& body) {
  if (!be_app) return;
  BNotification n(B_INFORMATION_NOTIFICATION);
  n.SetTitle(title.c_str());
  n.SetContent(body.c_str());
  n.Send();
}

}  // namespace kumiko
