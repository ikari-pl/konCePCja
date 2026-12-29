#include "input_sink.h"

#include "autotype.h"
#include "keyboard_manager.h"

namespace {

class LocalInputSink final : public InputSink {
 public:
  void key(CPCScancode key, bool pressed, bool release_modifiers) override {
    applyKeypress(key, keyboard_matrix, pressed, release_modifiers);
  }
  void key_direct(CPCScancode key, bool pressed,
                  bool release_modifiers) override {
    g_keyboard_manager.apply_direct(key, keyboard_matrix, pressed,
                                    release_modifiers);
  }
  void type_autocmd(const std::string& text) override {
    // Single scan-synced path: the AutoTypeQueue, which the Z80 thread
    // drains in step with the firmware's keyboard scans
    // (speed-independent).
    g_autotype_queue.enqueue_legacy(text);
  }
  void type_keys(const std::string& text) override {
    g_autotype_queue.enqueue(text);
  }
};

LocalInputSink g_local_sink;

}  // namespace

namespace input_sink_detail {
std::atomic<InputSink*> g_sink{&g_local_sink};
}  // namespace input_sink_detail

void input_sink_set(InputSink* sink) {
  input_sink_detail::g_sink.store(sink != nullptr ? sink : &g_local_sink,
                                  std::memory_order_release);
}
