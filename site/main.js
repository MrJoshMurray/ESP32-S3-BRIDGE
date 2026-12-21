import { ESPLoader, Transport } from "https://cdn.jsdelivr.net/npm/esptool-js@0.7.1/+esm";
import { FILTER_BRIDGE, FILTER_ESP32_ROM, SerialLink, sleep } from "./serial.js";
import { Stm32, enterBootloader, runApplication } from "./stm32.js";
import * as config from "./settings.js";

const $ = (id) => document.getElementById(id);

// ---- the one connection ------------------------------------------------------------------------------------------------------------------------------
// kind: "bridge" (this firmware), "rp2350" (the RP2350 bridge, same modem flashing), "rom" (an ESP32-S3 in its download mode)
const FILTERS = [...FILTER_BRIDGE, ...FILTER_ESP32_ROM];
const KINDS = { "303a:4001": "bridge", "2e8a:0009": "rp2350", "303a:1001": "rom" };
const DESCRIPTION = { bridge: "ESP32-S3-BRIDGE", rp2350: "RP2350 bridge", rom: "ESP32-S3 in update mode" };

const classify = (port) => {
  const { usbVendorId: vid, usbProductId: pid } = port.getInfo();
  return KINDS[`${(vid ?? 0).toString(16).padStart(4, "0")}:${(pid ?? 0).toString(16).padStart(4, "0")}`] ?? null;
};

let device = null; // { port, kind }
let busy = false;

// What each part needs from the connected board
const NEEDS = {
  firmware: ["bridge", "rom"],
  settings: ["bridge"],
  modem: ["bridge", "rp2350"],
  test: ["bridge"],
};

function refreshUi() {
  const connected = device !== null;
  $("connect").textContent = connected ? "Disconnect" : "Connect";
  $("connect").className = connected ? "btn btn-outline-success" : "btn btn-primary";
  $("connect").disabled = busy;
  $("connection").className = `alert ${connected ? "alert-success" : "alert-danger"} d-flex flex-wrap align-items-center justify-content-between gap-2`;
  $("connection-text").innerHTML = connected
    ? `<strong>Connected:</strong> ${DESCRIPTION[device.kind]}`
    : "<strong>Disconnected.</strong> Connect the board to this computer via USB, press Connect, and select your board from the list.";
  $("tabs").classList.toggle("waiting", !connected);

  const allowed = (part) => !busy && connected && NEEDS[part].includes(device.kind);
  $("fw-flash").disabled = !allowed("firmware") || !manifest;
  $("fw-erase").disabled = !allowed("firmware");
  $("fw-release").disabled = busy || releases.length === 0;
  for (const id of ["set-apply", "set-read", "set-reboot", "set-clearbonds", "set-factory", "set-command", "set-send", "s-baud", "s-passkey", "s-pairing", "s-name", "s-rotate"])
    $(id).disabled = !allowed("settings");
  $("test-run").disabled = !allowed("test");
  $("modem-flash").disabled = !allowed("modem") || !$("modem-file").files.length;
  $("modem-file").disabled = !allowed("modem");
}

async function task(fn) {
  if (busy) return;
  busy = true;
  refreshUi();
  try {
    await fn();
  } finally {
    busy = false;
    refreshUi();
  }
}

function logger(element) {
  return (message) => {
    element.textContent += message + "\n";
    element.scrollTop = element.scrollHeight;
  };
}

function setBar(id, fraction) {
  $(`${id}-box`).hidden = false;
  $(id).style.width = `${Math.round(fraction * 100)}%`;
  $(id).textContent = `${Math.round(fraction * 100)}%`;
}

const errorText = (error) => (error?.name === "NotFoundError" ? "No board selected." : `Failed: ${error?.message ?? error}`);

// A SerialPort object stops being usable when the board re-enumerates (after a reboot, say), so look it up again each time.
async function findPort(kind) {
  const ports = await navigator.serial.getPorts();
  return ports.find((port) => classify(port) === kind) ?? null;
}

async function withLink(options, fn) {
  const port = (await findPort(device.kind)) ?? device.port;
  const link = await SerialLink.open(port, options);
  try {
    return await fn(link);
  } finally {
    await link.close();
  }
}

function setDevice(port) {
  const kind = port ? classify(port) : null;
  device = kind ? { port, kind } : null;
  refreshUi();
  if (device?.kind === "bridge") task(() => settingsRead().catch(() => {}));
}

async function autoConnect() {
  if (device || busy || !("serial" in navigator)) return;
  const ports = await navigator.serial.getPorts();
  const port = ports.find((p) => classify(p) === "bridge") ?? ports.find((p) => classify(p));
  if (port) setDevice(port);
}

$("connect").addEventListener("click", async () => {
  if (device) {
    device = null;
    refreshUi();
    return;
  }
  try {
    setDevice(await navigator.serial.requestPort({ filters: FILTERS }));
  } catch (error) {
    if (error.name !== "NotFoundError") alert(errorText(error));
  }
});

if ("serial" in navigator) {
  navigator.serial.addEventListener("disconnect", (event) => {
    if (device && event.target === device.port) {
      device = null;
      refreshUi();
    }
  });
  navigator.serial.addEventListener("connect", () => {
    if (!busy) setTimeout(autoConnect, 500);
  });
  autoConnect();
} else {
  $("unsupported").hidden = false;
  $("connect").disabled = true;
}

// ---- firmware ----------------------------------------------------------------------------------------------------------------------------------------
const fwLog = logger($("fw-log"));
let releases = [];
let selected = null;
let manifest = null;

// firmware/releases.json lists the tagged releases (newest first) and a development build; each has a folder with its images and manifest.json.
async function chooseRelease(id) {
  selected = releases.find((release) => release.id === id) ?? null;
  manifest = null;
  const note = $("fw-release-note");
  note.textContent = "";
  refreshUi();
  if (!selected) return;

  try {
    const response = await fetch(`firmware/${selected.path}/manifest.json`, { cache: "no-cache" });
    if (!response.ok) throw new Error(response.statusText);
    manifest = await response.json();
    note.textContent = `Commit ${manifest.commit}. `;
    if (selected.url) {
      const link = document.createElement("a");
      link.href = selected.url;
      link.target = "_blank";
      link.rel = "noopener";
      link.textContent = "Release notes";
      note.append(link);
    }
  } catch {
    note.textContent = "This version could not be loaded.";
  }
  refreshUi();
}

(async () => {
  try {
    const response = await fetch("firmware/releases.json", { cache: "no-cache" });
    if (!response.ok) throw new Error(response.statusText);
    releases = (await response.json()).releases ?? [];
  } catch {
    releases = [];
  }

  const select = $("fw-release");
  select.replaceChildren();
  if (releases.length === 0) {
    select.append(new Option("No firmware is published with this page"));
  } else {
    for (const release of releases) select.append(new Option(release.label, release.id));
    // the newest full release, or whatever there is
    const first = releases.find((release) => !release.prerelease) ?? releases[0];
    select.value = first.id;
    await chooseRelease(first.id);
  }
  refreshUi();
})();

$("fw-release").addEventListener("change", (event) => chooseRelease(event.target.value));

// The restarted board is a different USB device (the ROM's), which the browser only hands over after a click.
async function pickRomPort() {
  for (let i = 0; i < 12; i++) {
    const known = await findPort("rom"); // granted on an earlier visit
    if (known) return known;
    await sleep(250);
  }
  try {
    return await navigator.serial.requestPort({ filters: FILTER_ESP32_ROM });
  } catch (error) {
    if (error.name !== "SecurityError" && error.name !== "InvalidStateError") throw error;
  }
  fwLog("The browser wants a click before it lists the board.");
  $("fw-pick").hidden = false;
  return new Promise((resolve, reject) => {
    $("fw-pick").onclick = async () => {
      try {
        resolve(await navigator.serial.requestPort({ filters: FILTER_ESP32_ROM }));
      } catch (error) {
        reject(error);
      } finally {
        $("fw-pick").hidden = true;
      }
    };
  });
}

$("fw-flash").addEventListener("click", () =>
  task(async () => {
    let transport = null;
    try {
      let port;
      if (device.kind === "bridge") {
        // Opening the port at 1200 baud is the bridge's "reboot into the ROM download mode" request.
        fwLog("Restarting the board into update mode...");
        const live = (await findPort("bridge")) ?? device.port;
        await live.open({ baudRate: 1200 });
        await sleep(150);
        try {
          await live.close();
        } catch {
          /* the board has already gone */
        }
        device = null;
        refreshUi();
        port = await pickRomPort();
      } else {
        port = device.port;
      }

      transport = new Transport(port, false);
      const terminal = { clean() {}, writeLine: (data) => fwLog(data), write: (data) => fwLog(data) };
      const loader = new ESPLoader({ transport, baudrate: 460800, romBaudrate: 115200, terminal });
      fwLog("Connecting...");
      const chip = await loader.main("usb_reset");
      fwLog(`Connected to ${chip}`);

      const fileArray = [];
      for (const file of manifest.files) {
        const response = await fetch(`firmware/${selected.path}/${file.path}`);
        if (!response.ok) throw new Error(`cannot download ${file.path}`);
        fileArray.push({ data: new Uint8Array(await response.arrayBuffer()), address: Number(file.offset) });
      }

      const erase = $("fw-erase").checked;
      fwLog(erase ? "Erasing all flash (settings and pairings go too) and writing..." : "Writing. The settings are kept.");
      await loader.writeFlash({
        fileArray,
        flashSize: "keep",
        flashMode: "keep",
        flashFreq: "keep",
        eraseAll: erase,
        compress: true,
        reportProgress: (index, written, total) => setBar("fw-progress", (index + written / total) / fileArray.length),
      });

      setBar("fw-progress", 1);
      fwLog("Restarting the board.");
      await loader.after("hard_reset");
      fwLog("Finished. The board reconnects here in a moment. If it does not, unplug it and plug it back in.");
    } catch (error) {
      fwLog(errorText(error));
    }
    try {
      await transport?.disconnect();
    } catch {
      /* ignore */
    }
    device = null;
    setTimeout(autoConnect, 3000);
  }),
);

// ---- settings ----------------------------------------------------------------------------------------------------------------------------------------
const setLog = logger($("set-log"));
let shown = {};
const fields = { baud: $("s-baud"), passkey: $("s-passkey"), pairing: $("s-pairing"), name: $("s-name"), rotate: $("s-rotate") };

async function settingsRead() {
  const values = await withLink({ baudRate: 115200 }, async (link) => {
    await sleep(150);
    return config.readAll(link);
  });
  if (!values) {
    setLog("No answer. A host (MMDVMHost, a KISS program or a phone) probably has the modem: stop it, or disconnect Bluetooth, then press Read.");
    return;
  }
  shown = values;
  for (const key of config.KEYS) fields[key].value = values[key];
  setLog("Settings read.");
}

$("set-read").addEventListener("click", () => task(() => settingsRead().catch((error) => setLog(errorText(error)))));

$("set-apply").addEventListener("click", () =>
  task(async () => {
    try {
      await withLink({ baudRate: 115200 }, async (link) => {
        await sleep(150);
        let changed = 0;
        for (const key of config.KEYS) {
          const value = fields[key].value.trim();
          if (value === shown[key]) continue;
          const problem = await config.set(link, key, value);
          if (problem) {
            setLog(`${key}: ${problem}`);
            return;
          }
          shown[key] = value;
          changed++;
          setLog(`${key} set${key === "passkey" ? "" : " to " + value}.`);
        }
        setLog(changed === 0 ? "Nothing to change." : "Saved. The baud rate and display rotation apply at once; the rest after a reboot.");
      });
    } catch (error) {
      setLog(errorText(error));
    }
  }),
);

function simple(command, message, after) {
  return task(async () => {
    try {
      await withLink({ baudRate: 115200 }, async (link) => {
        await sleep(150);
        const { complete } = await config.run(link, command, (line) => /^(ok|error|rebooting)/.test(line));
        setLog(complete ? message : `${command}: no answer from the bridge`);
      });
      await after?.();
    } catch (error) {
      setLog(errorText(error));
    }
  });
}

$("set-reboot").addEventListener("click", () => simple("reboot", "Rebooting. The board reconnects here in a moment."));
$("set-clearbonds").addEventListener("click", () => simple("clearbonds", "Bluetooth pairings cleared."));
$("set-factory").addEventListener("click", () => {
  if (confirm("Put every setting back to the firmware defaults?")) simple("factory", "Defaults restored. Reboot to apply them.", settingsRead);
});

$("set-form").addEventListener("submit", (event) => {
  event.preventDefault();
  const text = $("set-command").value.trim();
  if (!text) return;
  $("set-command").value = "";
  setLog(`> ${text}`);
  task(async () => {
    try {
      await withLink({ baudRate: 115200 }, async (link) => {
        await sleep(150);
        const { lines } = await config.run(link, text, () => false, 800);
        for (const line of lines.slice(1)) setLog(line); // the first line is the echo of what we sent
      });
    } catch (error) {
      setLog(errorText(error));
    }
  });
});

// ---- the modem's STM32 -------------------------------------------------------------------------------------------------------------------------------
const modemLog = logger($("modem-log"));
$("modem-file").addEventListener("change", refreshUi);

$("modem-flash").addEventListener("click", () =>
  task(async () => {
    const file = $("modem-file").files[0];
    const image = new Uint8Array(await file.arrayBuffer());
    if (image.length === 0 || image.length > 1024 * 1024) {
      modemLog("That file is not a plausible firmware image.");
      return;
    }

    const port = (await findPort(device.kind)) ?? device.port;
    let link = null;
    try {
      // 8E1 puts the bridge into its STM32 bootloader pass-through
      link = await SerialLink.open(port, { baudRate: 115200, dataBits: 8, parity: "even", stopBits: 1 });
      await sleep(400);
      modemLog("Resetting the modem into its bootloader...");
      await enterBootloader(link);

      const stm = new Stm32(link, modemLog);
      await stm.connect();

      const phases = { erase: [0, 0.1, "Erasing"], write: [0.1, 0.45, "Writing"], verify: [0.55, 0.45, "Verifying"] };
      await stm.flash(image, (phase, done, total) => {
        const [start, span] = phases[phase];
        setBar("modem-progress", start + (span * done) / total);
      });

      modemLog("Starting the new firmware.");
      await runApplication(link);
      setBar("modem-progress", 1);
      modemLog("Finished.");
    } catch (error) {
      modemLog(errorText(error));
      try {
        if (link) await runApplication(link); // do not leave the modem in its bootloader
      } catch {
        /* ignore */
      }
    }

    // Leave the bridge's flash mode: close the port and open it again at 8N1.
    try {
      await link?.close();
      const normal = await SerialLink.open(port, { baudRate: 115200 });
      await sleep(200);
      await normal.close();
    } catch {
      /* ignore */
    }
  }),
);

// ---- loopback test -----------------------------------------------------------------------------------------------------------------------------------
// With a jumper between the modem UART's TX and RX, what the bridge sends to the modem comes straight back. A host owns the modem once it sends a
// frame starting 0xE0 (MMDVM) or 0xC0 (KISS), so the test frames start that way. Closing the port afterwards releases the modem again.
const testLog = logger($("test-log"));
const hex = (bytes) => [...bytes].map((b) => b.toString(16).padStart(2, "0")).join(" ");

function testFrame(kind) {
  const random = crypto.getRandomValues(new Uint8Array(60));
  // MMDVM: start, length (64), command, 61 bytes.  KISS: FEND, command, 60 bytes, FEND.
  return kind === "MMDVM" ? Uint8Array.from([0xe0, 64, 0x00, ...random, 0x00]) : Uint8Array.from([0xc0, 0x00, ...random, 0xc0]);
}

async function loopback(kind) {
  const frame = testFrame(kind);
  return withLink({ baudRate: 115200 }, async (link) => {
    await sleep(200);
    link.drain();
    await link.write(frame);
    let back;
    try {
      back = await link.readExact(frame.length, 1500);
    } catch (error) {
      if (error.name !== "SerialTimeout") throw error;
      return `${kind}: nothing came back.`;
    }
    const same = back.every((byte, i) => byte === frame[i]);
    return same ? `${kind}: ${frame.length} bytes came back unchanged.` : `${kind}: the bytes differ.\n  sent ${hex(frame)}\n  got  ${hex(back)}`;
  });
}

$("test-run").addEventListener("click", () =>
  task(async () => {
    testLog("Running...");
    try {
      const results = [await loopback("MMDVM"), await loopback("KISS")];
      for (const line of results) testLog(line);
      if (results.every((line) => line.includes("unchanged"))) {
        testLog("Passed: the modem UART, the bridge and the USB link work.");
      } else if (results.every((line) => line.includes("nothing came back"))) {
        testLog("Failed. Check that the hat is removed and the jumper joins header pins 8 and 10 (GPIO9 and GPIO8, the pads marked 8 and 9). Also stop any host that has the modem (MMDVMHost, a KISS program, or a phone on Bluetooth): it would drop this test's data.");
      } else {
        testLog("Failed.");
      }
    } catch (error) {
      testLog(errorText(error));
    }
  }),
);

refreshUi();
