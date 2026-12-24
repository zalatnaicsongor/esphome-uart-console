"""Private-LAN ESP32-S3 UART1 console with passive hardware-assisted autobaud."""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import socket
from esphome.components.esp32 import (
    VARIANT_ESP32S3, add_idf_sdkconfig_option, include_builtin_idf_component,
    only_on_variant,
)
from esphome.const import CONF_ID

DEPENDENCIES = ["wifi"]
AUTO_LOAD = ["socket"]
ns = cg.esphome_ns.namespace("uart_console")
UartConsole = ns.class_("UartConsole", cg.PollingComponent)


def validate(conf):
    if conf["tx_pin"] == conf["rx_pin"]:
        raise cv.Invalid("TX and RX must be different pins")
    used = [conf["tx_pin"], conf["rx_pin"]]
    if ("rts_pin" in conf) != ("cts_pin" in conf):
        raise cv.Invalid("Configure RTS and CTS together")
    used += [conf[k] for k in ("rts_pin", "cts_pin") if k in conf]
    if len(set(used)) != len(used):
        raise cv.Invalid("All UART pins must be different")
    if conf["tcp_port"] == 80:
        raise cv.Invalid("TCP port 80 is reserved for the web terminal")
    return conf


CONFIG_SCHEMA = cv.All(
    cv.Schema({
        cv.GenerateID(): cv.declare_id(UartConsole),
        cv.Optional("tx_pin", default=17): pins.internal_gpio_output_pin_number,
        cv.Optional("rx_pin", default=18): pins.internal_gpio_input_pin_number,
        cv.Optional("baud_rate", default=115200): cv.int_range(min=1200, max=2000000),
        cv.Optional("autobaud", default=True): cv.boolean,
        cv.Optional("tcp_port", default=3333): cv.port,
        cv.Optional("parity", default="none"): cv.one_of("none", "even", "odd", lower=True),
        cv.Optional("stop_bits", default=1): cv.one_of(1, 2, int=True),
        cv.Optional("rts_pin"): pins.internal_gpio_output_pin_number,
        cv.Optional("cts_pin"): pins.internal_gpio_input_pin_number,
    }).extend(cv.COMPONENT_SCHEMA),
    cv.only_with_framework("esp-idf"), only_on_variant(supported=[VARIANT_ESP32S3]),
    socket.consume_sockets(6, "uart_console"),
    socket.consume_sockets(2, "uart_console", socket.SocketType.TCP_LISTEN),
    socket.consume_sockets(2, "uart_console", socket.SocketType.UDP), validate,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    for name in ("esp_driver_uart", "esp_driver_gpio", "esp_http_server"):
        include_builtin_idf_component(name)
    add_idf_sdkconfig_option("CONFIG_LWIP_NETIF_LOOPBACK", True)
    add_idf_sdkconfig_option("CONFIG_HTTPD_MAX_REQ_HDR_LEN", 2048)
    if config["parity"] != "none":
        cg.add_define("CONFIG_RELAY_PARITY_" + config["parity"].upper(), 1)
    if config["stop_bits"] == 2:
        cg.add_define("CONFIG_RELAY_STOP_TWO", 1)
    if "rts_pin" in config:
        cg.add_define("CONFIG_RELAY_FLOW", 1)
        cg.add_define("CONFIG_RELAY_RTS", config["rts_pin"])
        cg.add_define("CONFIG_RELAY_CTS", config["cts_pin"])
    for k, cfg in [("TX", "tx_pin"), ("RX", "rx_pin"), ("PORT", "tcp_port"), ("BAUD", "baud_rate")]:
        cg.add_define("CONFIG_RELAY_" + k, config[cfg])
    if config["autobaud"]:
        cg.add_define("CONFIG_RELAY_AUTOBAUD", 1)
