// Writes the firmware of a board into the site: node scripts/publish.mjs <site directory> <board> <firmware.bin> [channel]
// Without a channel, it is the version of every board. "alpha" is the one being tested.
// UPDATE_KEY is the private key (Ed25519, PEM) of CONFIG_AGENT_UPDATE_KEY.
import { createHash, createPublicKey, sign } from "node:crypto";
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";

const CHIPS = { 5: "ESP32-C3", 9: "ESP32-S3", 13: "ESP32-C6", 18: "ESP32-P4" }; // esp_chip_id_t

const [site, board, file, channel] = process.argv.slice(2);
const name = channel ? `${board}-${channel}` : board;
const flash = readFileSync(file); // an image of the flash from address 0, see partitions.csv
const app = flash.subarray(0x20000);
const version = app.toString("latin1", 0x30, 0x50).replace(/\0.*$/s, ""); // esp_app_desc_t
const chipFamily = CHIPS[app.readUInt16LE(12)];
if (!/^\d+\.\d+\.\d+$/.test(version)) throw new Error(`not a release version: ${version}`);
if (!chipFamily) throw new Error("unknown chip: add it to CHIPS");

const publicKey = createPublicKey(process.env.UPDATE_KEY).export({ format: "der", type: "spki" }).subarray(-32);
if (!app.includes(publicKey.toString("base64"))) throw new Error("boards with this firmware would refuse the next update: built for another UPDATE_KEY");

const writeJson = (path, value) => writeFileSync(path, `${JSON.stringify(value)}\n`);

// What the boards download (main/update.c).
const sha256 = createHash("sha256").update(app).digest("hex");
const message = `solidping-esp32-agent|${board}|${version}|${sha256}`;
const signature = sign(null, Buffer.from(message), process.env.UPDATE_KEY).toString("base64");
mkdirSync(`${site}/update`, { recursive: true });
writeFileSync(`${site}/update/${board}-${version}.bin`, app);
writeJson(`${site}/update/${name}.json`, { version, sha256, signature });

// What the install button of the page flashes over USB. The settings, at 0x9000, are left out: a board
// that is already set up keeps them.
const parts = [["boot", 0, 0x9000], ["slot", 0xf000, 0x11000], ["app", 0x20000]];
mkdirSync(`${site}/install`, { recursive: true });
for (const [part, start, end] of parts) writeFileSync(`${site}/install/${name}-${part}.bin`, flash.subarray(start, end));
writeJson(`${site}/install/${name}.json`, {
  name: "SolidPing agent",
  version,
  new_install_prompt_erase: true,
  builds: [{ chipFamily, parts: parts.map(([part, offset]) => ({ path: `${name}-${part}.bin`, offset })) }],
});
