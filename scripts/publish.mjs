// Writes what boards download from the site: node scripts/publish.mjs <directory> <board> <merged firmware.bin>
// UPDATE_KEY is the private key (Ed25519, PEM) of CONFIG_AGENT_UPDATE_KEY.
import { createHash, sign } from "node:crypto";
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";

const [directory, board, file] = process.argv.slice(2);
const flash = readFileSync(file); // an image of the flash from address 0, see partitions.csv
const app = flash.subarray(0x20000);
const version = app.toString("latin1", 0x30, 0x50).replace(/\0.*$/s, ""); // esp_app_desc_t
if (!/^\d+\.\d+\.\d+$/.test(version)) throw new Error(`not a release version: ${version}`);

const sha256 = createHash("sha256").update(app).digest("hex");
const message = `solidping-esp32-agent|${board}|${version}|${sha256}`;
const signature = sign(null, Buffer.from(message), process.env.UPDATE_KEY).toString("base64");

mkdirSync(directory, { recursive: true });
writeFileSync(`${directory}/${board}-${version}.bin`, app);
writeFileSync(`${directory}/${board}.json`, `${JSON.stringify({ version, sha256, signature })}\n`);
