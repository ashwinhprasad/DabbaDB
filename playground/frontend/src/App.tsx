import { useEffect, useState } from "react";
import { ReactFlowProvider } from "@xyflow/react";
import { api, type Health } from "./api";
import { QueryExecutorPage } from "./pages/QueryExecutorPage";

// Each DabbaDB module gets one entry here; only the query executor exists so far.
const PAGES = [{ id: "executor", label: "Query Executor", element: <QueryExecutorPage /> }];

export function App() {
  const [page, setPage] = useState(PAGES[0].id);
  const [health, setHealth] = useState<Health | "down" | null>(null);

  useEffect(() => {
    const poll = () => api.health().then(setHealth).catch(() => setHealth("down"));
    poll();
    const timer = setInterval(poll, 5000);
    return () => clearInterval(timer);
  }, []);

  const status =
    health === null ? "…" : health === "down" ? "backend unreachable" : health.dbReady ? "connected" : "database not open";

  return (
    <div className="app">
      <nav className="nav">
        <div className="brand">DabbaDB <span>playground</span></div>
        {PAGES.map((p) => (
          <button key={p.id} className={p.id === page ? "active" : ""} onClick={() => setPage(p.id)}>
            {p.label}
          </button>
        ))}
        <span className="spacer" />
        <span className={`status ${health !== null && health !== "down" && health.dbReady ? "ok" : "bad"}`}>{status}</span>
      </nav>
      {health !== null && health !== "down" && !health.dbReady && (
        <div className="banner error">The database failed to open: {health.error}. Use “Reset database” to start fresh.</div>
      )}
      <ReactFlowProvider>{PAGES.find((p) => p.id === page)!.element}</ReactFlowProvider>
    </div>
  );
}
