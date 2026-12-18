import { copyFileSync } from "node:fs";
import { resolve } from "node:path";

copyFileSync(resolve("dist/index.html"), resolve("index.html"));
console.log("Copied the self-contained site to the project root for static hosting.");
