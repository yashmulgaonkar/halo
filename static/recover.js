// Recover HALO: reflash a board stuck in a boot loop, without the BOOT or RST buttons.
// The normal installer connects once and gives up. A looping board drops its USB port every couple
// of seconds, so this keeps retrying, picking up the new port after each restart, until it catches
// the chip in download mode. It then writes the latest LVGL factory image to 0x0.
import { ESPLoader, Transport } from "https://unpkg.com/esptool-js@0.7.1/bundle.js";

const ESPRESSIF_VID = 0x303a;
const TRY_FOR_MS = 90000;
// On the installer site the image sits next to this page; anywhere else (local testing) use the live copy.
const FIRMWARE_URL = location.hostname.endsWith("github.io")
  ? new URL("./firmware-lvgl/firmware.factory.bin", location.href).href
  : "https://yashmulgaonkar.github.io/halo/firmware-lvgl/firmware.factory.bin";

const goBtn = document.getElementById("recover-go");
const statusEl = document.getElementById("recover-status");
const bar = document.getElementById("recover-bar");
const logEl = document.getElementById("recover-log");

const log = (line) => { logEl.textContent += line + "\n"; logEl.scrollTop = logEl.scrollHeight; };
const setStatus = (text, kind = "") => { statusEl.textContent = text; statusEl.className = "recover-status " + kind; };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const terminal = {
  clean() {},
  writeLine(data) { log(data); },
  write(data) { logEl.textContent += data; },
};

if (!("serial" in navigator)) {
  goBtn.disabled = true;
  document.getElementById("recover-unsupported").classList.remove("hidden");
}

// The USB port disappears and returns each time the chip restarts, and the browser hands back a
// new port object when it does. Always look up the current one.
async function currentPort() {
  const ports = await navigator.serial.getPorts();
  return ports.find((p) => p.getInfo().usbVendorId === ESPRESSIF_VID) || null;
}

// One attempt: open the port, reset into download mode over USB, and sync.
async function tryConnect(port) {
  const transport = new Transport(port, false);
  const loader = new ESPLoader({ transport, baudrate: 115200, romBaudrate: 115200, terminal });
  try {
    await loader.main("default_reset");
    return loader;
  } catch (e) {
    log("attempt failed: " + (e && e.message ? e.message : e));
    try { await transport.disconnect(); } catch (_) {}
    return null;
  }
}

async function catchChip() {
  const start = Date.now();
  let attempt = 0;
  while (Date.now() - start < TRY_FOR_MS) {
    const port = await currentPort();
    if (!port) { await sleep(150); continue; }
    attempt++;
    setStatus(`Catching HALO between restarts (attempt ${attempt})...`);
    const loader = await tryConnect(port);
    if (loader) return loader;
    await sleep(200);
  }
  return null;
}

async function fetchFirmware() {
  const res = await fetch(FIRMWARE_URL, { cache: "no-store" });
  if (!res.ok) throw new Error(`firmware download failed (${res.status})`);
  return new Uint8Array(await res.arrayBuffer());
}

goBtn.addEventListener("click", async () => {
  goBtn.disabled = true;
  logEl.textContent = "";
  try {
    // The Device log section may have the port open; recovery needs it to itself.
    if (window.haloConsoleStop) await window.haloConsoleStop();
    // The picker needs a click, and HALO's port must be listed when it opens. It stays granted afterwards.
    if (!(await currentPort())) {
      setStatus("Pick HALO's port in the browser window.");
      await navigator.serial.requestPort({ filters: [{ usbVendorId: ESPRESSIF_VID }] });
    }
    setStatus("Downloading the latest firmware...");
    const image = await fetchFirmware();
    log(`firmware: ${image.length} bytes from ${FIRMWARE_URL}`);

    const loader = await catchChip();
    if (!loader) {
      setStatus("Couldn't catch HALO. Unplug it, plug it back in, and try again. If it still fails, see Troubleshooting.", "err");
      return;
    }

    setStatus("Connected. Installing firmware, keep the cable plugged in...");
    bar.classList.remove("hidden");
    await loader.writeFlash({
      fileArray: [{ data: image, address: 0x0 }],
      flashMode: "keep",
      flashFreq: "keep",
      flashSize: "keep",
      eraseAll: false,
      compress: true,
      reportProgress: (_i, written, total) => { bar.value = Math.round((written / total) * 100); },
    });
    bar.value = 100;
    await loader.after("hard_reset");
    try { await loader.transport.disconnect(); } catch (_) {}
    setStatus("Done. Unplug HALO and plug it back in. It should start in setup mode (Halo Hotspot).", "ok");
  } catch (e) {
    log("error: " + (e && e.message ? e.message : e));
    if (e && e.name === "NotFoundError") setStatus("No port was picked. Click Recover HALO to try again.", "err");
    else setStatus("Recovery failed: " + (e && e.message ? e.message : e), "err");
  } finally {
    goBtn.disabled = false;
  }
});
