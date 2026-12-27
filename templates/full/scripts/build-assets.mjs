import { execFile } from "node:child_process";
import { mkdir } from "node:fs/promises";
import path from "node:path";
import { promisify } from "node:util";
import { build } from "esbuild";

const run = promisify(execFile);
const outDir = process.env.WEBMAKE_OUT || "out";
const staticOut = path.join(outDir, "static");
const minify = process.env.WEBMAKE_MODE !== "serve";

await mkdir(staticOut, { recursive: true });

const twBin = path.join(
    "node_modules",
    ".bin",
    process.platform === "win32" ? "tailwindcss.cmd" : "tailwindcss",
);

await Promise.all([
    build({
        entryPoints: ["src/main.ts"],
        outfile: path.join(staticOut, "app.js"),
        bundle: true,
        format: "esm",
        target: "es2022",
        minify,
    }),
    run(
        twBin,
        [
            "-i",
            "src/styles.css",
            "-o",
            path.join(staticOut, "app.css"),
            ...(minify ? ["--minify"] : []),
        ],
        { shell: process.platform === "win32" },
    ),
]);
