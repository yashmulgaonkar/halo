// Device log: a serial terminal for HALO's USB port, so a user can copy the boot log into an issue
// without Python or a COM port tool.
//
// HALO uses the ESP32-S3's built-in USB serial port. On that port the RTS and DTR lines drive the
// chip's reset and boot pins: RTS on with DTR off resets the chip, DTR on with RTS off selects
// download mode. The console keeps both off so opening it never restarts HALO, and the Restart
// button pulses RTS on purpose. The port also disappears for a moment whenever the chip restarts,
// so the console reopens it and keeps reading.

const ESPRESSIF_VID = 0x303a;
const MAX_CHARS = 200000;

const out = document.getElementById("console-out");
const statusEl = document.getElementById("console-status");
const connectBtn = document.getElementById("console-connect");
const restartBtn = document.getElementById("console-restart");
const disconnectBtn = document.getElementById("console-disconnect");
const copyBtn = document.getElementById("console-copy");
const downloadBtn = document.getElementById("console-download");
const clearBtn = document.getElementById("console-clear");

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let text = "";
let wanted = false;     // the user wants the console connected
let running = false;    // the connect loop is active
let port = null;        // the port currently open
let reader = null;      // its active reader
let pending = "";
let flushQueued = false;

function setStatus(s) { statusEl.textContent = s; }

function updateButtons() {
  connectBtn.disabled = wanted;
  disconnectBtn.disabled = !wanted;
  restartBtn.disabled = false;
}

// Strip terminal colour codes and stray control characters, keep newlines and tabs.
function clean(s) {
  return s
    .replace(/\x1b\[[0-9;?]*[A-Za-z]/g, "")
    .replace(/\r\n/g, "\n")
    .replace(/\r/g, "")
    .replace(/[\x00-\x08\x0b-\x1f\x7f]/g, "");
}

function append(s) {
  pending += s;
  if (flushQueued) return;
  flushQueued = true;
  requestAnimationFrame(() => {
    flushQueued = false;
    const atBottom = out.scrollTop + out.clientHeight >= out.scrollHeight - 20;
    text += pending;
    pending = "";
    if (text.length > MAX_CHARS) text = text.slice(text.length - MAX_CHARS);
    out.textContent = text;
    if (atBottom) out.scrollTop = out.scrollHeight;
  });
}

function note(s) { append(`\n--- ${s} ---\n`); }

async function findPort() {
  const ports = await navigator.serial.getPorts();
  return ports.find((p) => p.getInfo().usbVendorId === ESPRESSIF_VID) || null;
}

// On Windows (usbser.sys) an RTS change only reaches the device when DTR is written after it,
// the same work-around esptool uses. Each RTS change is followed by a DTR write.
async function setRts(p, rts, dtr) {
  await p.setSignals({ requestToSend: rts });
  await p.setSignals({ dataTerminalReady: dtr });
}

// Release RTS first while DTR is held, then release DTR. The in-between state only touches the boot
// pin, which does nothing without a reset; RTS on with DTR off would reset the chip.
async function quiet(p) {
  try { await setRts(p, false, true); } catch (_) {}
  try { await p.setSignals({ dataTerminalReady: false }); } catch (_) {}
}

async function readUntilClosed(p) {
  const decoder = new TextDecoder();
  reader = p.readable.getReader();
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      if (value) append(clean(decoder.decode(value, { stream: true })));
    }
  } catch (_) {
    // The device went away (HALO restarted) or the reader was cancelled.
  } finally {
    try { reader.releaseLock(); } catch (_) {}
    reader = null;
  }
}

async function connectLoop() {
  if (running) return;
  running = true;
  let lostAt = 0;
  try {
    while (wanted) {
      const p = await findPort();
      if (!p) {
        if (!lostAt) lostAt = Date.now();
        setStatus(Date.now() - lostAt > 3000 ? "Waiting for HALO... (is it plugged in?)" : "Waiting for HALO...");
        await sleep(150);
        continue;
      }
      try {
        await p.open({ baudRate: 115200 });
      } catch (_) {
        // Still settling after a restart, or another tab or program has the port.
        setStatus("Waiting for the port... close any other program or tab using HALO.");
        await sleep(300);
        continue;
      }
      await quiet(p);
      port = p;
      lostAt = 0;
      setStatus("Connected. Showing HALO's log.");
      await readUntilClosed(p);
      try { await p.close(); } catch (_) {}
      port = null;
      if (wanted) {
        setStatus("HALO restarted, reconnecting...");
        lostAt = Date.now();
      }
    }
  } finally {
    running = false;
    port = null;
    setStatus("Disconnected.");
    updateButtons();
  }
}

// Ask for the port if this site has none yet. Needs a click.
async function ensurePermission() {
  if (await findPort()) return true;
  try {
    await navigator.serial.requestPort({ filters: [{ usbVendorId: ESPRESSIF_VID }] });
    return true;
  } catch (_) {
    setStatus("No port was picked.");
    return false;
  }
}

async function connect() {
  if (!(await ensurePermission())) return;
  wanted = true;
  updateButtons();
  connectLoop();
}

async function disconnect() {
  wanted = false;
  if (reader) { try { await reader.cancel(); } catch (_) {} }
  for (let i = 0; i < 40 && running; i++) await sleep(50);
  updateButtons();
}

// Pulse RTS to restart HALO, keep reading through the restart so the boot log is captured.
async function restart() {
  if (!wanted) {
    await connect();
    for (let i = 0; i < 60 && !port; i++) await sleep(100);
  }
  if (!port) { setStatus("Couldn't open HALO's port to restart it."); return; }
  note(`restart ${new Date().toLocaleTimeString()}`);
  try {
    await setRts(port, true, false);
    await sleep(100);
    await setRts(port, false, false);
  } catch (_) {
    // The port can vanish mid-pulse as the chip resets; the connect loop picks it back up.
  }
}

if (!("serial" in navigator)) {
  for (const b of [connectBtn, restartBtn, disconnectBtn]) b.disabled = true;
  setStatus("This browser can't talk to USB serial devices. Use Chrome or Edge on a computer.");
} else {
  connectBtn.addEventListener("click", connect);
  disconnectBtn.addEventListener("click", disconnect);
  restartBtn.addEventListener("click", restart);
  updateButtons();
}

copyBtn.addEventListener("click", async () => {
  try {
    await navigator.clipboard.writeText(text + pending);
    setStatus("Log copied.");
  } catch (_) {
    setStatus("Couldn't copy. Use Download instead.");
  }
});

downloadBtn.addEventListener("click", () => {
  const stamp = new Date().toISOString().replace(/[:.]/g, "-").slice(0, 19);
  const a = document.createElement("a");
  a.href = URL.createObjectURL(new Blob([text + pending], { type: "text/plain" }));
  a.download = `halo-log-${stamp}.txt`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
});

clearBtn.addEventListener("click", () => { text = ""; pending = ""; out.textContent = ""; });

// Recover HALO needs the port to itself. It calls this before it starts.
window.haloConsoleStop = disconnect;
