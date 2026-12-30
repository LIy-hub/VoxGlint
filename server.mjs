import { createHash } from "node:crypto";
import { restoreTheme } from "./src/appearance.mjs";
import http from "node:http";
import { open, realpath } from "node:fs/promises";
import { resolve, extname, sep } from "node:path";
import { pipeline } from "node:stream/promises";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("./dist", import.meta.url));
const types = {
  ".json": "application/json; charset=utf-8",
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".webp": "image/webp",
  ".avif": "image/avif",
  ".mp4": "video/mp4",
  ".woff2": "font/woff2",
  ".txt": "text/plain; charset=utf-8",
};
const themeHash = createHash("sha256").update(restoreTheme).digest("base64");
const headers = {
  "X-Content-Type-Options": "nosniff",
  "Referrer-Policy": "strict-origin-when-cross-origin",
  "Content-Security-Policy": `default-src 'self'; script-src 'self' 'sha256-${themeHash}'; base-uri 'none'; frame-ancestors 'none'; object-src 'none'; connect-src 'self'`,
};

// Support one media seek per request. Unknown units and multipart requests
// fall back to a full representation. Empty byte selections get a 416.
function seek(range, size) {
  if (!range || !/^bytes=/i.test(range) || range.includes(",")) return;
  const match = /^bytes=(\d*)-(\d*)$/i.exec(range);
  if (!match || !size || (!match[1] && !match[2])) return null;
  const [, first, last] = match;
  const start = first ? Number(first) : Math.max(0, size - Number(last));
  const end = first && last ? Math.min(size - 1, Number(last)) : size - 1;
  return start <= end ? { start, end } : null;
}

export function server(directory = root) {
  const base = resolve(directory) + sep;
  return http.createServer(async (req, res) => {
    if (!["GET", "HEAD"].includes(req.method)) {
      res.writeHead(405, { ...headers, Allow: "GET, HEAD" });
      return res.end();
    }
    let handle;
    try {
      let path = decodeURIComponent(req.url.split("?", 1)[0]);
      if (path.endsWith("/")) path += "index.html";
      const type = types[extname(path)];
      if (
        !type ||
        !/^\/(?!\/)/.test(path) ||
        /[\\:\0]/.test(path) ||
        path.split("/").includes("..")
      ) {
        return res.writeHead(404, headers).end();
      }
      const file = await realpath(resolve(base, "." + path));
      if (!file.startsWith(base)) return res.writeHead(404, headers).end();

      // Use one descriptor for both metadata and playback, even on rebuilds.
      handle = await open(file, "r");
      const info = await handle.stat({ bigint: true });
      if (res.destroyed) return;
      if (!info.isFile()) return res.writeHead(404, headers).end();
      const size = Number(info.size);
      const etag = `"${info.ino}-${size}-${info.mtimeNs}-${info.ctimeNs}"`;
      const cache = {
        ...headers,
        ETag: etag,
        "Cache-Control": "private, no-cache",
      };
      const match = req.headers["if-none-match"];
      if (
        match === "*" ||
        match?.split(",").some((v) => v.trim().replace(/^W\//, "") === etag)
      ) {
        return res.writeHead(304, cache).end();
      }

      const media = type === "video/mp4";
      const requestTag = req.headers["if-range"];
      const range =
        media && req.method === "GET" && (!requestTag || requestTag === etag)
          ? seek(req.headers.range, size)
          : undefined;
      if (media) res.setHeader("Accept-Ranges", "bytes");
      if (range === null) {
        return res
          .writeHead(416, { ...cache, "Content-Range": `bytes */${size}` })
          .end();
      }
      if (range)
        res.setHeader(
          "Content-Range",
          `bytes ${range.start}-${range.end}/${size}`,
        );
      res.writeHead(range ? 206 : 200, {
        ...cache,
        "Content-Type": type,
        "Content-Length": range ? range.end - range.start + 1 : size,
      });
      if (req.method === "HEAD" || !size) return res.end();

      // Pipeline propagates backpressure and destroys the reader on cancellation.
      await pipeline(
        handle.createReadStream({
          start: range?.start ?? 0,
          end: range?.end ?? size - 1,
          autoClose: false,
        }),
        res,
      );
    } catch (error) {
      if (
        req.aborted ||
        error.code === "ERR_STREAM_PREMATURE_CLOSE" ||
        error.code === "ECONNRESET"
      )
        return;
      const missing =
        error instanceof URIError ||
        [
          "ENOENT",
          "ENOTDIR",
          "EISDIR",
          "EACCES",
          "EINVAL",
          "ENAMETOOLONG",
        ].includes(error.code);
      if (!missing) console.error(error);
      if (res.headersSent) res.destroy();
      else res.writeHead(missing ? 404 : 500, headers).end();
    } finally {
      await handle?.close().catch((error) => console.error(error));
    }
  });
}
if (import.meta.main) {
  const port = Number(process.env.PORT || 4173);
  server().listen(port, "127.0.0.1", () =>
    console.log("http://127.0.0.1:" + port),
  );
}
