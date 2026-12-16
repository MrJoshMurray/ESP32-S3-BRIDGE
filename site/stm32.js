// Flashing the modem's STM32 through the bridge, with the ST USART bootloader protocol (AN3155).
//
// The bridge enters its bootloader pass-through when the port is opened at 8E1: DTR then drives the STM32's BOOT0 (asserted = high) and RTS its NRST
// (asserted = low), and bytes pass straight through. Setting 8N1 again (close the port, open it at 8N1) leaves the mode.

import { sleep, SerialTimeout } from "./serial.js";

const ACK = 0x79;
const NACK = 0x1f;
export const FLASH_BASE = 0x08000000;

const CHIPS = {
  0x410: "STM32F10x medium-density",
  0x412: "STM32F10x low-density",
  0x414: "STM32F10x high-density",
  0x418: "STM32F105/107",
  0x420: "STM32F100 value line",
  0x430: "STM32F10x XL-density",
  0x413: "STM32F405/407",
  0x419: "STM32F42x/43x",
  0x431: "STM32F411",
  0x449: "STM32F74x/75x",
  0x451: "STM32F76x/77x",
  0x452: "STM32F72x/73x",
};

const hex = (n) => "0x" + n.toString(16).toUpperCase().padStart(2, "0");

export class Stm32 {
  constructor(link, log = () => {}) {
    this.link = link;
    this.log = log;
    this.commands = [];
    this.productId = 0;
  }

  async #ack(timeoutMs = 2000) {
    const [byte] = await this.link.readExact(1, timeoutMs);
    if (byte === ACK) return;
    if (byte === NACK) throw new Error("the bootloader refused the command (NACK)");
    throw new Error(`unexpected reply ${hex(byte)} from the bootloader`);
  }

  async #command(code, timeoutMs = 2000) {
    await this.link.write([code, code ^ 0xff]);
    await this.#ack(timeoutMs);
  }

  async #address(address) {
    const bytes = [(address >>> 24) & 0xff, (address >>> 16) & 0xff, (address >>> 8) & 0xff, address & 0xff];
    await this.link.write([...bytes, bytes[0] ^ bytes[1] ^ bytes[2] ^ bytes[3]]);
    await this.#ack();
  }

  /** Autobaud handshake. The bootloader answers the first 0x7F with ACK, or with NACK if it has already been started. */
  async connect() {
    for (let attempt = 0; attempt < 5; attempt++) {
      this.link.drain();
      await this.link.write([0x7f]);
      try {
        const [byte] = await this.link.readExact(1, 500);
        if (byte === ACK || byte === NACK) break;
      } catch (error) {
        if (!(error instanceof SerialTimeout)) throw error;
        if (attempt === 4) throw new Error("the STM32 bootloader did not answer. Is the modem fitted, and is BOOT0 wired to the bridge?");
        continue;
      }
    }

    await this.#command(0x00);
    // GET: number of bytes that follow - 1, the bootloader version, then the commands it supports
    const [count] = await this.link.readExact(1, 1000);
    const info = await this.link.readExact(count + 1, 1000);
    await this.#ack();
    this.version = info[0];
    this.commands = [...info.slice(1)];

    await this.#command(0x02);
    const [idCount] = await this.link.readExact(1, 1000);
    const id = await this.link.readExact(idCount + 1, 1000);
    await this.#ack();
    this.productId = (id[0] << 8) | id[1];

    const name = CHIPS[this.productId] ?? "unknown chip";
    this.log(`Bootloader v${(this.version >> 4) & 0xf}.${this.version & 0xf}, product ID ${hex(this.productId)} (${name})`);
    return { productId: this.productId, name };
  }

  async readMemory(address, length) {
    await this.#command(0x11);
    await this.#address(address);
    await this.link.write([length - 1, (length - 1) ^ 0xff]);
    await this.#ack();
    return this.link.readExact(length, 2000);
  }

  async writeMemory(address, data) {
    await this.#command(0x31);
    await this.#address(address);
    let check = data.length - 1;
    for (const byte of data) check ^= byte;
    await this.link.write([data.length - 1, ...data, check]);
    await this.#ack(5000);
  }

  /** Mass erase. Parts from the F1 up to the F4 differ: 0x43 is the plain erase, 0x44 the extended one. */
  async eraseAll() {
    if (this.commands.includes(0x44)) {
      await this.#command(0x44);
      await this.link.write([0xff, 0xff, 0x00]);
    } else if (this.commands.includes(0x43)) {
      await this.#command(0x43);
      await this.link.write([0xff, 0x00]);
    } else {
      throw new Error("this bootloader has no erase command");
    }
    await this.#ack(60000);
  }

  /**
   * Erase, write and verify an image at the start of the flash.
   * onProgress(phase, done, total) with phase "erase", "write" or "verify".
   */
  async flash(image, onProgress = () => {}) {
    // writes are in multiples of 4 bytes
    const padded = new Uint8Array(Math.ceil(image.length / 4) * 4).fill(0xff);
    padded.set(image);

    onProgress("erase", 0, 1);
    await this.eraseAll();
    onProgress("erase", 1, 1);

    const BLOCK = 256;
    for (let offset = 0; offset < padded.length; offset += BLOCK) {
      await this.writeMemory(FLASH_BASE + offset, padded.subarray(offset, Math.min(offset + BLOCK, padded.length)));
      onProgress("write", Math.min(offset + BLOCK, padded.length), padded.length);
    }

    for (let offset = 0; offset < padded.length; offset += BLOCK) {
      const want = padded.subarray(offset, Math.min(offset + BLOCK, padded.length));
      const got = await this.readMemory(FLASH_BASE + offset, want.length);
      for (let i = 0; i < want.length; i++) {
        if (got[i] !== want[i]) throw new Error(`verify failed at ${hex(FLASH_BASE + offset + i)}`);
      }
      onProgress("verify", Math.min(offset + BLOCK, padded.length), padded.length);
    }
  }
}

/** BOOT0 high, then a reset: the STM32 starts its bootloader. (DTR = BOOT0, RTS = NRST, on the bridge.) */
export async function enterBootloader(link) {
  await link.setSignals(true, true); // BOOT0 high, NRST low
  await sleep(100);
  await link.setSignals(true, false); // release NRST
  await sleep(200);
}

/** BOOT0 low, then a reset: the STM32 runs the new firmware. */
export async function runApplication(link) {
  await link.setSignals(false, true);
  await sleep(100);
  await link.setSignals(false, false);
}
