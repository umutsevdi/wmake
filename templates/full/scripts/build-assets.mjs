import { execFile } from "node:child_process";
import { mkdir } from "node:fs/promises";
import path from "node:path";
import { promisify } from "node:util";
import { build } from "esbuild";

const run = promisify(execFile);
const outDir = process.env.WMAKE_OUT || "out";
const minify = process.env.WMAKE_MODE !== "serve";

await mkdir(outDir, { recursive: true });

const twBin = path.join(
    "node_modules",
    ".bin",
    process.platform === "win32" ? "tailwindcss.cmd" : "tailwindcss",
);

await Promise.all([
    build({
        entryPoints: ["src/main.ts"],
        outfile: path.join(outDir, "app.js"),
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
            path.join(outDir, "app.css"),
            ...(minify ? ["--minify"] : []),
        ],
        { shell: process.platform === "win32" },
    ),
]);
