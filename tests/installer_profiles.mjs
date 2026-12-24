/** Check the profile picker in the actual page and every generated install manifest. */
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import vm from "node:vm";

const site = process.argv[2] || "public";
const html = readFileSync(path.join(site, "index.html"), "utf8");
assert.match(html, /href="\.\/uart-console" download="uart-console"/);
assert.deepEqual(readFileSync(path.join(site, "uart-console")), readFileSync(new URL("../tools/uart-console", import.meta.url)));
const options = Array.from(html.matchAll(/<option value="([a-z0-9-]+)">/g), m => ({value: m[1]}));
const expected = ["native", "uart0", "t-qt-pro-n4r2"];
assert.deepEqual(options.map(x => x.value), expected);
const script = html.match(/<script>([\s\S]+?)<\/script>/)[1];
for (const query of ["", ...expected, "../unknown"]) {
  const handlers = {};
  const elements = {
    port: {options, value: options[0].value, addEventListener: (key, fn) => {handlers[key] = fn;}},
    install: {setAttribute: (k, v) => {elements.install[k] = v;}},
    download: {}, wiring: {},
  };
  vm.runInNewContext(script, {
    document: {getElementById: id => elements[id]},
    location: {search: "?profile=" + encodeURIComponent(query)}, URLSearchParams,
  });
  const check = (selected) => {
    assert.equal(elements.port.value, selected);
    assert.equal(elements.wiring.hidden, selected !== "t-qt-pro-n4r2");
    assert.equal(elements.install.manifest, "./" + selected + "/manifest.json");
    const manifest = JSON.parse(readFileSync(path.join(site, elements.install.manifest), "utf8"));
    assert.deepEqual(manifest.builds, [{chipFamily: "ESP32-S3", parts: [{path:"firmware.factory.bin", offset:0}]}]);
    assert.ok(manifest.new_install_improv_wait_time > 0);
    assert.equal(elements.download.href, "./" + selected + "/firmware.factory.bin");
    assert.ok(readFileSync(path.join(site, elements.download.href)).length > 65536);
  };
  check(expected.includes(query) ? query : "native");
  for (const id of expected) { elements.port.value = id; handlers.change(); check(id); }
}
console.log("PASS: installer deep links, profile switching, wiring, manifest and factory image paths");
