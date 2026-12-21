// The bridge's settings console (see ConfigConsole.cpp): plain text lines on the same serial port as the modem traffic.

export const KEYS = ["baud", "passkey", "pairing", "name", "rotate"];

/** "baud=9600" -> ["baud", "9600"]; anything else (the console echoes what we type) -> null. */
export function parseLine(line) {
  const match = /^(baud|passkey|pairing|name|rotate)=(.*)$/.exec(line.trim());
  return match ? [match[1], match[2]] : null;
}

/** An error message, or null when the value is fine. The bridge checks again; this saves a round trip. */
export function validate(key, value) {
  switch (key) {
    case "baud": {
      const n = Number(value);
      return Number.isInteger(n) && n >= 1200 && n <= 2000000 ? null : "Baud rate must be 1200 to 2000000";
    }
    case "passkey":
      return /^\d{6}$/.test(value) ? null : "Passkey must be 6 digits";
    case "pairing":
      return ["fixed", "random", "none"].includes(value) ? null : "Pairing must be fixed, random or none";
    case "name":
      return /^[A-Za-z0-9._-]{1,20}$/.test(value) ? null : "Name must be 1 to 20 letters, digits, - _ or .";
    case "rotate":
      return ["0", "180"].includes(value) ? null : "Rotate must be 0 or 180";
    default:
      return "Unknown setting";
  }
}

/** Send one command and collect the reply lines until `done(line)` or the timeout. The echo of our own line is among them. */
export async function run(link, command, done, timeoutMs = 2500) {
  link.drain();
  await link.writeText(command + "\r");
  const lines = [];
  const end = performance.now() + timeoutMs;
  for (;;) {
    const left = end - performance.now();
    if (left <= 0) return { lines, complete: false };
    let line;
    try {
      line = await link.readLine(left);
    } catch (error) {
      if (error.name === "SerialTimeout") return { lines, complete: false };
      throw error;
    }
    lines.push(line);
    if (done(line, lines)) return { lines, complete: true };
  }
}

/** Read all the settings. */
export async function readAll(link) {
  const values = {};
  const { complete } = await run(link, "get", (line) => {
    const pair = parseLine(line);
    if (pair) values[pair[0]] = pair[1];
    return KEYS.every((key) => key in values);
  });
  return complete ? values : null;
}

/** Set one value. Resolves to null on success or to the bridge's error text. */
export async function set(link, key, value) {
  const problem = validate(key, value);
  if (problem) return problem;

  const { lines, complete } = await run(link, `set ${key} ${value}`, (line) => /^(ok|error)/.test(line));
  const answer = lines.find((line) => /^(ok|error)/.test(line));
  if (!complete || !answer) return "no answer from the bridge";
  return answer.startsWith("ok") ? null : answer.replace(/^error:\s*/, "");
}
