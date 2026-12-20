import type { ExecResponse, PlanReport, TableInfo, WirePlan } from "./types";

async function call<T>(path: string, init?: RequestInit): Promise<T> {
  let res: Response;
  try {
    res = await fetch(path, init);
  } catch {
    throw new Error("Cannot reach the playground backend.");
  }
  const text = await res.text();
  try {
    return JSON.parse(text) as T;
  } catch {
    throw new Error(`Unexpected response from backend (HTTP ${res.status}).`);
  }
}

const post = (body: unknown): RequestInit => ({
  method: "POST",
  headers: { "content-type": "application/json" },
  body: JSON.stringify(body),
});

export interface Health {
  ok: boolean;
  dbReady: boolean;
  error: string;
}

export const api = {
  health: () => call<Health>("/api/health"),
  tables: () =>
    call<{ ok: boolean; tables?: TableInfo[]; error?: { message: string } }>("/api/catalog/tables"),
  validate: (plan: WirePlan) =>
    call<Partial<PlanReport> & { ok: boolean; error?: { message: string } }>(
      "/api/executor/validate",
      post(plan),
    ),
  execute: (plan: WirePlan) => call<ExecResponse>("/api/executor/execute", post(plan)),
  reset: () => call<{ ok: boolean; error?: { message: string } }>("/api/admin/reset", post({})),
};
