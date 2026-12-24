"""Browser client for ESPHome's standard uart_tcp server."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import socket
from esphome.components.esp32 import (
    VARIANT_ESP32S3, add_idf_sdkconfig_option, include_builtin_idf_component,
    only_on_variant,
)
from esphome.const import CONF_ID

DEPENDENCIES = ["wifi", "uart_tcp"]
AUTO_LOAD = ["socket"]
ns = cg.esphome_ns.namespace("uart_web_terminal")
UartWebTerminal = ns.class_("UartWebTerminal", cg.PollingComponent)

CONFIG_SCHEMA = cv.All(
    cv.Schema({
        cv.GenerateID(): cv.declare_id(UartWebTerminal),
        cv.Optional("tcp_port", default=3333): cv.port,
        cv.Optional("baud_rate", default=115200): cv.positive_int,
    }).extend(cv.COMPONENT_SCHEMA),
    cv.only_with_framework("esp-idf"), only_on_variant(supported=[VARIANT_ESP32S3]),
    socket.consume_sockets(4, "uart_web_terminal"),
    socket.consume_sockets(1, "uart_web_terminal", socket.SocketType.TCP_LISTEN),
    socket.consume_sockets(2, "uart_web_terminal", socket.SocketType.UDP),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    include_builtin_idf_component("esp_http_server")
    add_idf_sdkconfig_option("CONFIG_LWIP_NETIF_LOOPBACK", True)
    add_idf_sdkconfig_option("CONFIG_HTTPD_MAX_REQ_HDR_LEN", 2048)
    cg.add_define("CONSOLE_TCP_PORT", config["tcp_port"])
    cg.add_define("CONSOLE_BAUD_RATE", config["baud_rate"])
