import path from "path";
import { fileURLToPath } from "url";
import tailwindcss from "@tailwindcss/vite";
import react from "@vitejs/plugin-react";
import { defineConfig } from "vite";
import { viteSingleFile } from "vite-plugin-singlefile";
import { SITE_TEXT } from "./src/siteText";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const escapeHtml = (value: string) => value
  .replace(/&/g, "&amp;")
  .replace(/</g, "&lt;")
  .replace(/>/g, "&gt;")
  .replace(/\"/g, "&quot;");

const siteTextMeta = {
  name: "site-text-meta",
  transformIndexHtml(html: string) {
    return html
      .replace(/__SITE_TITLE__/g, escapeHtml(SITE_TEXT.meta.title))
      .replace(/__SITE_DESCRIPTION__/g, escapeHtml(SITE_TEXT.meta.description))
      .replace(/__SITE_SOCIAL_DESCRIPTION__/g, escapeHtml(SITE_TEXT.meta.socialDescription));
  },
};

// https://vite.dev/config/
export default defineConfig({
  root: path.resolve(__dirname, "src"),
  plugins: [react(), tailwindcss(), viteSingleFile(), siteTextMeta],
  build: {
    outDir: path.resolve(__dirname, "dist"),
    emptyOutDir: true,
  },
  server: {
    host: "0.0.0.0",
    allowedHosts: [".e2b.app", ".wispbyte.app"],
  },
  resolve: {
    alias: {
      "@": path.resolve(__dirname, "src"),
    },
  },
});
