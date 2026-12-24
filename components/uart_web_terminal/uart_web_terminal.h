#pragma once
#include "esphome/core/component.h"
#include "terminal.h"

namespace esphome::uart_web_terminal {
class UartWebTerminal : public PollingComponent {
 public:
  UartWebTerminal() : PollingComponent(2000) {}
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }
  void update() override { terminal_tick(); }
  void on_shutdown() override { terminal_stop(); }
};
}
