import { execFile } from "node:child_process";
import { promisify } from "node:util";
import { normalize } from "./src/github.js";
import http from "node:http";
import { readFile } from "node:fs/promises";
import { resolve, extname, sep } from "node:path";
import { fileURLToPath } from "node:url";
const root = fileURLToPath(new URL("./dist", import.meta.url));
const types = {
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".webp": "image/webp",
};
// Optional local mode. Only the allowlisted public release fields leave this process.
async function readLatest() {
  const { stdout } = await promisify(execFile)(
    "gh",
    ["api", "repos/LIy-hub/VoxGlint/releases/latest"],
    { timeout: 8500, windowsHide: true },
  );
  return JSON.stringify(normalize(JSON.parse(stdout)));
}
export function server({ localGithub = false } = {}) {
  let pending,
    expires = 0;
  return http.createServer(async (req, res) => {
    if (!["GET", "HEAD"].includes(req.method)) {
      res.writeHead(405);
      return res.end();
    }
    try {
      let path = decodeURIComponent(
        new URL(req.url, "http://localhost").pathname,
      );
      if (localGithub && path === "/api/release") {
        if (!pending || Date.now() > expires) {
          expires = Date.now() + 5 * 60000;
          pending = readLatest();
        }
        try {
          const data = await pending;
          res.writeHead(200, {
            "Content-Type": "application/json",
            "Cache-Control": "no-store",
          });
          return res.end(data);
        } catch {
          expires = Math.min(expires, Date.now() + 30000);
          res.writeHead(503);
          return res.end();
        }
      }
      if (path.endsWith("/")) path += "index.html";
      const file = resolve(root, "." + path);
      const type = types[extname(file)];
      if (!type || !file.startsWith(root + sep) || path.includes(":"))
        throw Error();
      let data = await readFile(file);
      if (localGithub && path.endsWith("/download.html"))
        data = Buffer.from(
          data.toString().replace('data-api=""', 'data-api="/api/release"'),
        );
      res.writeHead(200, {
        "Content-Type": type,
        "Content-Length": data.length,
        "Cache-Control":
          type === "image/webp" ? "public, max-age=86400" : "no-cache",
        "X-Content-Type-Options": "nosniff",
        "Referrer-Policy": "strict-origin-when-cross-origin",
        "Content-Security-Policy":
          "default-src 'self'; base-uri 'none'; frame-ancestors 'none'; object-src 'none'; connect-src 'self' https://api.github.com",
      });
      res.end(req.method === "HEAD" ? undefined : data);
    } catch {
      res.writeHead(404);
      res.end("Not found");
    }
  });
}
if (import.meta.main) {
  const port = Number(process.env.PORT || 4173);
  server({ localGithub: process.argv.includes("--gh") }).listen(
    port,
    "127.0.0.1",
    () => console.log("http://127.0.0.1:" + port),
  );
}
