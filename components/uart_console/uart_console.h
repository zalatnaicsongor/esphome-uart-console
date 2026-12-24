#pragma once
#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "relay.h"
namespace esphome::uart_console {
class UartConsole : public PollingComponent {
 public:
  UartConsole() : PollingComponent(2000) {}
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }
  void setup() override {
    if (!relay_start()) {
      ESP_LOGE("uart_console", "Failed to start UART1 relay");
      this->mark_failed();
    }
  }
  void update() override { terminal_tick(); }
  void on_shutdown() override { terminal_stop(); }
};
}
