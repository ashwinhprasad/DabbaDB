import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";

// The browser only ever talks to this dev server; /api is forwarded to the C++
// backend, so there is no CORS to configure.
const backend = process.env.BACKEND_URL ?? "http://localhost:8080";

export default defineConfig({
  plugins: [react()],
  server: {
    host: true,
    port: 5173,
    proxy: { "/api": { target: backend, changeOrigin: true } },
    // Bind mounts from some hosts do not deliver inotify events.
    watch: { usePolling: process.env.CHOKIDAR_USEPOLLING === "true" },
  },
});
