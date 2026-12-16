// A small wrapper over a Web Serial port: a background read loop into a buffer, so callers can ask for "n bytes within t ms" or "one line".

export const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// The ESP32-S3 bridge (this firmware) and the RP2350 bridge it is modelled on, which talks the same modem-flashing protocol.
export const FILTER_BRIDGE = [
  { usbVendorId: 0x303a, usbProductId: 0x4001 },
  { usbVendorId: 0x2e8a, usbProductId: 0x0009 },
];
export const FILTER_ESP32_BRIDGE = [{ usbVendorId: 0x303a, usbProductId: 0x4001 }];
// The ESP32-S3's ROM download mode (USB-Serial-JTAG)
export const FILTER_ESP32_ROM = [{ usbVendorId: 0x303a, usbProductId: 0x1001 }];

export class SerialTimeout extends Error {
  constructor(message = "timed out") {
    super(message);
    this.name = "SerialTimeout";
  }
}

export class SerialLink {
  constructor(port) {
    this.port = port;
    this.buffer = new Uint8Array(0);
    this.closing = false;
    this.lost = false;
    this.wake = null;
    this.reader = null;
    this.writer = null;
    this.pump = null;
  }

  static async open(port, options) {
    await port.open(options);
    const link = new SerialLink(port);
    link.writer = port.writable.getWriter();
    link.pump = link.#readLoop();
    return link;
  }

  async #readLoop() {
    // A non-fatal error (framing, parity, buffer overrun) replaces port.readable, so take a new reader and carry on.
    while (!this.closing && this.port.readable) {
      this.reader = this.port.readable.getReader();
      try {
        for (;;) {
          const { value, done } = await this.reader.read();
          if (done) break;
          if (value && value.length) {
            const joined = new Uint8Array(this.buffer.length + value.length);
            joined.set(this.buffer);
            joined.set(value, this.buffer.length);
            this.buffer = joined;
            this.wake?.();
          }
        }
      } catch (error) {
        if (error?.name === "NetworkError") this.lost = true; // unplugged
      } finally {
        this.reader.releaseLock();
        this.reader = null;
      }
      if (this.lost) break;
    }
    this.lost = this.lost || !this.closing;
    this.wake?.();
  }

  async #waitFor(condition, timeoutMs) {
    const end = performance.now() + timeoutMs;
    while (!condition()) {
      if (this.lost) throw new Error("the serial port was disconnected");
      const left = end - performance.now();
      if (left <= 0) throw new SerialTimeout();
      await new Promise((resolve) => {
        const timer = setTimeout(resolve, left);
        this.wake = () => {
          clearTimeout(timer);
          resolve();
        };
      });
    }
  }

  /** Throw away everything received so far. */
  drain() {
    this.buffer = new Uint8Array(0);
  }

  async write(bytes) {
    await this.writer.write(bytes instanceof Uint8Array ? bytes : Uint8Array.from(bytes));
  }

  async writeText(text) {
    await this.write(new TextEncoder().encode(text));
  }

  /** Exactly n bytes, or SerialTimeout. */
  async readExact(n, timeoutMs) {
    await this.#waitFor(() => this.buffer.length >= n, timeoutMs);
    const bytes = this.buffer.slice(0, n);
    this.buffer = this.buffer.slice(n);
    return bytes;
  }

  /** One line of text (without CR/LF), or SerialTimeout. Empty lines are skipped. */
  async readLine(timeoutMs) {
    const end = performance.now() + timeoutMs;
    for (;;) {
      const newline = this.buffer.indexOf(0x0a);
      const carriage = this.buffer.indexOf(0x0d);
      const stop = newline < 0 ? carriage : carriage < 0 ? newline : Math.min(newline, carriage);
      if (stop >= 0) {
        const line = String.fromCharCode(...this.buffer.slice(0, stop));
        this.buffer = this.buffer.slice(stop + 1);
        if (line.trim() !== "") return line.trim();
        continue;
      }
      await this.#waitFor(() => this.buffer.includes(0x0a) || this.buffer.includes(0x0d), Math.max(1, end - performance.now()));
    }
  }

  async setSignals(dtr, rts) {
    await this.port.setSignals({ dataTerminalReady: dtr, requestToSend: rts });
  }

  async close() {
    this.closing = true;
    try {
      await this.reader?.cancel();
    } catch {
      /* already gone */
    }
    await this.pump;
    try {
      this.writer.releaseLock();
    } catch {
      /* ignore */
    }
    try {
      await this.port.close();
    } catch {
      /* the device may already have disappeared */
    }
  }
}
