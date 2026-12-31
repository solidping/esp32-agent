// Writes the firmware of the GitHub releases into the site: node scripts/releases.mjs <site directory>
// Every board gets the last release that is not a pre-release. The last one of all is the version being tested ("alpha").
import { execFileSync } from "node:child_process";
import { mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

const ASSET = /^solidping-esp32-agent-(.+)\.bin$/;

const newestFirst = (a, b) => b.tag_name.localeCompare(a.tag_name, "en", { numeric: true });

// What to publish, from the answer of GitHub: [{ board, channel, tag, asset }]. A release without firmware is still being built.
export function choose(releases) {
  const firmwares = releases
    .filter(release => !release.draft && /^v\d+\.\d+\.\d+$/.test(release.tag_name))
    .sort(newestFirst)
    .flatMap(release => release.assets.filter(asset => ASSET.test(asset.name)).map(asset => ({
      board: asset.name.match(ASSET)[1], tag: release.tag_name, asset: asset.name, tested: !release.prerelease,
    })));
  return [...new Set(firmwares.map(firmware => firmware.board))].flatMap(board => {
    const its = firmwares.filter(firmware => firmware.board === board);
    return [["", its.find(firmware => firmware.tested)], ["alpha", its[0]]]
      .filter(([, firmware]) => firmware)
      .map(([channel, { tag, asset }]) => ({ board, channel, tag, asset }));
  });
}

if (process.argv[1] === import.meta.filename) {
  const site = process.argv[2];
  const gh = (...args) => execFileSync("gh", args, { encoding: "utf8", maxBuffer: 1 << 26 });
  const chosen = choose(JSON.parse(gh("api", "repos/{owner}/{repo}/releases?per_page=100")));
  if (!chosen.some(({ channel }) => channel === "")) throw new Error("no release for every board: the site would stop their updates");
  const downloads = mkdtempSync(join(tmpdir(), "releases-"));
  for (const { board, channel, tag, asset } of chosen) {
    const file = join(downloads, `${tag}-${asset}`);
    gh("release", "download", tag, "--pattern", asset, "--output", file, "--clobber");
    execFileSync("node", [join(import.meta.dirname, "publish.mjs"), site, board, file, channel], { stdio: "inherit" });
    console.log(`${board}: ${tag} for ${channel || "every board"}`);
  }
}
