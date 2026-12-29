// Checks that UI text metrics are the same before any window, after a window
// is created, after its first paint, and after a second window closes.

#if defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#elif defined(__HAIKU__)
#include <Application.h>
#endif

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/measure.h"
#include "kumikokit/window.h"

namespace {

constexpr int kSkipped = 77;
int g_failures = 0;

struct Metrics {
  float server = 0.0f;
  float import = 0.0f;
  float refresh = 0.0f;
  float bold = 0.0f;
  float mono = 0.0f;
  float line = 0.0f;
  float bold_line = 0.0f;
};

Metrics sample_metrics() {
  const kumiko::FontSpec regular{12.0f};
  const kumiko::FontSpec bold{12.0f, true};
  const kumiko::FontSpec mono{12.0f, false, true};
  Metrics m;
  m.server = kumiko::measure_ui_text("Server monitoring", regular);
  m.import = kumiko::measure_ui_text("Import/Export", regular);
  m.refresh = kumiko::measure_ui_text("Refresh", regular);
  m.bold = kumiko::measure_ui_text("Server monitoring", bold);
  m.mono = kumiko::measure_ui_text("Refresh", mono);
  m.line = kumiko::ui_line_height(regular);
  m.bold_line = kumiko::ui_line_height(bold);
  return m;
}

void check_field(const char* moment, const char* name, float expected,
                 float actual) {
  if (std::fabs(expected - actual) <= 0.001f) return;
  ++g_failures;
  std::printf("FAIL %s: %s expected %.4f, got %.4f\n", moment, name, expected,
              actual);
}

void compare(const char* moment, const Metrics& expected,
             const Metrics& actual) {
  check_field(moment, "Server monitoring width", expected.server,
              actual.server);
  check_field(moment, "Import/Export width", expected.import, actual.import);
  check_field(moment, "Refresh width", expected.refresh, actual.refresh);
  check_field(moment, "bold width", expected.bold, actual.bold);
  check_field(moment, "monospace width", expected.mono, actual.mono);
  check_field(moment, "line height", expected.line, actual.line);
  check_field(moment, "bold line height", expected.bold_line, actual.bold_line);
}

void finish() {
  std::fflush(stdout);
  std::_Exit(g_failures ? 1 : 0);
}

void compare_canvas_and_event_metrics(kumiko::Canvas& canvas,
                                      const char* moment) {
  const std::string_view samples[] = {
      "Server monitoring", std::string_view(), std::string_view("\xFF", 1)};
  for (int mask = 0; mask < 8; ++mask) {
    const kumiko::FontSpec font{12.0f, (mask & 1) != 0, (mask & 2) != 0,
                               (mask & 4) != 0};
    char label[80];
    std::snprintf(label, sizeof(label), "line height canvas mask %d", mask);
    check_field(moment, label, kumiko::ui_line_height(font),
                canvas.line_height(font));
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
      std::snprintf(label, sizeof(label), "width canvas mask %d sample %zu",
                    mask, i);
      check_field(moment, label, kumiko::measure_ui_text(samples[i], font),
                  canvas.measure_text(samples[i], font));
    }
  }
}

struct Probe final : kumiko::WindowDelegate {
  const char* name = "";
  int paints = 0;

  void on_paint(kumiko::Canvas& canvas) override {
    ++paints;
    compare_canvas_and_event_metrics(canvas, name);
  }
};

void run_test() {
  Metrics baseline;
#if defined(__HAIKU__)
  {
    // The Haiku font API needs a BApplication connection for system fonts.
    // Without an application object this moment measures with the Blend2D
    // fallback and differs, as documented in measure.h. This application
    // has no windows and is gone before Kumiko starts its own application
    // for the test windows.
    BApplication app("application/x-vnd.kumikokit.metrics-test");
    baseline = sample_metrics();
  }
#else
  baseline = sample_metrics();
#endif

  Probe first;
  first.name = "first window paint";
  Probe second;
  second.name = "second window paint";
  kumiko::WindowDesc desc;
  desc.title = "native metrics first";
  desc.width = 320;
  desc.height = 220;
  auto win1 = kumiko::Window::create(desc, first);
  if (!win1) {
    std::printf("no display, skipped\n");
    std::_Exit(kSkipped);
  }

  compare("after window creation", baseline, sample_metrics());
  win1->show();

  std::unique_ptr<kumiko::Window> win2;
  int phase = 0;
  int ticks = 0;
  kumiko::set_timer(
      std::chrono::milliseconds(10),
      [&] {
        if (++ticks > 500) {
          ++g_failures;
          std::printf("FAIL timed out in phase %d (paints %d/%d)\n", phase,
                      first.paints, second.paints);
          finish();
        }
        if (phase == 0 && first.paints > 0) {
          compare("after first paint", baseline, sample_metrics());
          kumiko::WindowDesc second_desc;
          second_desc.title = "native metrics second";
          second_desc.width = 260;
          second_desc.height = 180;
          win2 = kumiko::Window::create(second_desc, second);
          if (!win2) {
            ++g_failures;
            std::printf("FAIL second window creation failed\n");
            finish();
          }
          win2->show();
          phase = 1;
        } else if (phase == 1 && second.paints > 0) {
          win2.reset();
          phase = 2;
        } else if (phase == 2) {
          compare("after second window closed", baseline, sample_metrics());
          finish();
        }
      },
      true);
  kumiko::run();
  if (g_failures == 0) {
    // The test normally exits through finish() from the timer.
    ++g_failures;
    std::printf("FAIL event loop ended before the check completed\n");
  }
  finish();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#if defined(__APPLE__)
  @autoreleasepool {
    run_test();
  }
#else
  run_test();
#endif
  return 0;
}
