import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { once } from "node:events";
import {
  mkdir,
  mkdtemp,
  rm,
  symlink,
  truncate,
  writeFile,
} from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { server } from "../server.mjs";

const temp = resolve(tmpdir());
const fixture = await mkdtemp(join(temp, "voxglint-media-"));
const site = join(fixture, "site");
const http = server(site);
let base;
const movie = "0123456789";
const get = (range, headers) =>
  fetch(base + "clip.mp4", { headers: { Range: range, ...headers } });

before(async () => {
  await mkdir(site);
  await writeFile(join(site, "index.html"), "Home");
  await writeFile(join(site, "clip.mp4"), movie);
  await writeFile(join(site, "empty.mp4"), "");
  await writeFile(join(site, "large.mp4"), "");
  await truncate(join(site, "large.mp4"), 16 * 1024 * 1024);
  await writeFile(join(fixture, "private.html"), "Outside");
  const neighbor = join(fixture, "neighbor");
  await mkdir(neighbor);
  await writeFile(join(neighbor, "private.html"), "Outside");
  await symlink(neighbor, join(site, "outside"), "junction");
  http.listen(0, "127.0.0.1");
  await once(http, "listening");
  base = "http://127.0.0.1:" + http.address().port + "/";
});
after(async () => {
  http.closeAllConnections();
  await new Promise((done) => http.close(done));
  assert.equal(dirname(fixture), temp);
  await rm(fixture, { recursive: true, force: true, maxRetries: 3 });
});

test("HEAD and full media GET include browser playback and cache headers", async () => {
  const head = await fetch(base + "clip.mp4", {
    method: "HEAD",
    headers: { Range: "bytes=0-1" },
  });
  assert.equal(head.status, 200);
  assert.equal(head.headers.get("content-length"), "10");
  assert.equal(head.headers.get("content-type"), "video/mp4");
  assert.equal(head.headers.get("accept-ranges"), "bytes");
  assert.match(head.headers.get("cache-control"), /no-cache/);
  assert.equal(await head.text(), "");
  const response = await fetch(base + "clip.mp4?v=1");
  assert.equal(response.status, 200);
  assert.equal(response.headers.get("etag"), head.headers.get("etag"));
  assert.equal(await response.text(), movie);
});

test("seek handles single, open-ended, clamped and suffix ranges", async () => {
  for (const [request, start, end] of [
    ["0-1", 0, 1],
    ["5-5", 5, 5],
    ["4-", 4, 9],
    ["6-99", 6, 9],
    ["-3", 7, 9],
    ["-40", 0, 9],
  ]) {
    const response = await get("bytes=" + request);
    assert.equal(response.status, 206);
    assert.equal(
      response.headers.get("content-range"),
      `bytes ${start}-${end}/10`,
    );
    assert.equal(
      response.headers.get("content-length"),
      String(end - start + 1),
    );
    assert.equal(await response.text(), movie.slice(start, end + 1));
  }
  for (const request of ["bytes=10-", "bytes=9-3", "bytes=-0", "bytes=-"]) {
    const response = await get(request);
    assert.equal(response.status, 416);
    assert.equal(response.headers.get("content-range"), "bytes */10");
    assert.equal(await response.text(), "");
  }
  for (const request of ["bytes=0-1,4-6", "items=1-2"]) {
    const response = await get(request);
    assert.equal(response.status, 200);
    assert.equal(await response.text(), movie);
  }
  const empty = await fetch(base + "empty.mp4", {
    headers: { Range: "bytes=0-" },
  });
  assert.equal(empty.status, 416);
  assert.equal(empty.headers.get("content-range"), "bytes */0");
  await empty.text();
});

test("revalidation and If-Range never combine stale video fragments", async () => {
  const tag = (await fetch(base + "clip.mp4", { method: "HEAD" })).headers.get(
    "etag",
  );
  assert.ok(tag);
  const cached = await fetch(base + "clip.mp4", {
    headers: { "If-None-Match": "W/" + tag },
  });
  assert.equal(cached.status, 304);
  assert.equal(await cached.text(), "");
  const current = await get("bytes=1-2", { "If-Range": tag });
  assert.equal(current.status, 206);
  assert.equal(await current.text(), "12");
  const stale = await get("bytes=1-2", { "If-Range": '"previous"' });
  assert.equal(stale.status, 200);
  assert.equal(await stale.text(), movie);
});

test("replacing a file of the same length invalidates its cached ETag", async () => {
  const path = join(site, "update.mp4");
  const url = base + "update.mp4";
  await writeFile(path, "before");
  const initial = await fetch(url, { method: "HEAD" });
  const tag = initial.headers.get("etag");
  await rm(path);
  await writeFile(path, "after!");
  const updated = await fetch(url, {
    headers: { "If-None-Match": tag, "If-Range": tag, Range: "bytes=1-3" },
  });
  assert.equal(updated.status, 200);
  assert.notEqual(updated.headers.get("etag"), tag);
  assert.equal(await updated.text(), "after!");
});

test("cancelling a stream does not interrupt a subsequent seek", async () => {
  const response = await fetch(base + "large.mp4");
  assert.equal(response.status, 200);
  const reader = response.body.getReader();
  const chunk = await reader.read();
  assert.ok(chunk.value.length > 0 && chunk.value.length < 16 * 1024 * 1024);
  await reader.cancel();
  const next = await fetch(base + "large.mp4", {
    headers: { Range: "bytes=-2" },
  });
  assert.equal(next.status, 206);
  assert.equal(
    next.headers.get("content-range"),
    "bytes 16777214-16777215/16777216",
  );
  assert.deepEqual(new Uint8Array(await next.arrayBuffer()), new Uint8Array(2));
});

test("preview preserves CSP and confines files to the site root", async () => {
  const html = await fetch(base);
  assert.match(
    html.headers.get("content-security-policy"),
    /default-src 'self'/,
  );
  assert.equal(html.headers.get("x-content-type-options"), "nosniff");
  assert.equal(await html.text(), "Home");
  for (const path of [
    "%2e%2e%2fprivate.html",
    "..%5Cprivate.html",
    "outside/private.html",
    "bad%.html",
    "index.html:private.html",
    "missing.html",
  ]) {
    const res = await fetch(base + path);
    assert.equal(res.status, 404, path);
    await res.text();
  }
  const post = await fetch(base, { method: "POST" });
  assert.equal(post.status, 405);
  assert.equal(post.headers.get("allow"), "GET, HEAD");
});
