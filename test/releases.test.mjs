// Which release goes to every board, and which one is only tested. Run by `make test`.
import assert from "node:assert/strict";
import test from "node:test";
import { choose } from "../scripts/releases.mjs";

const release = (version, { prerelease = false, draft = false, boards = ["one"] } = {}) => ({
  tag_name: `v${version}`, prerelease, draft, assets: boards.map(board => ({ name: `solidping-esp32-agent-${board}.bin` })),
});
const published = releases => choose(releases).map(({ board, channel, tag }) => [board, channel, tag].join(" "));

test("a pre-release is only for the boards that test", () => {
  assert.deepEqual(published([release("0.9.0"), release("0.10.0", { prerelease: true }), release("0.8.0")]),
    ["one  v0.9.0", "one alpha v0.10.0"]);
});

test("once released, a version is for all of them", () => {
  assert.deepEqual(published([release("0.9.0"), release("0.10.0")]), ["one  v0.10.0", "one alpha v0.10.0"]);
});

test("a release taken back leaves the one before", () => {
  assert.deepEqual(published([release("0.10.0", { prerelease: true }), release("0.9.0"), release("0.11.0", { prerelease: true })]),
    ["one  v0.9.0", "one alpha v0.11.0"]);
});

test("a draft, or a release whose firmware is not built yet, is left out", () => {
  assert.deepEqual(published([release("0.11.0", { draft: true }), release("0.10.0", { boards: [] }), release("0.9.0")]),
    ["one  v0.9.0", "one alpha v0.9.0"]);
});

test("a new model is only tested until a release has it", () => {
  assert.deepEqual(published([release("0.10.0", { prerelease: true, boards: ["one", "two"] }), release("0.9.0")]),
    ["one  v0.9.0", "one alpha v0.10.0", "two alpha v0.10.0"]);
});
