import type { OpKind, Params } from "./types";

export interface OpMeta {
  label: string;
  description: string;
  color: string;
  /** Number of input handles. Insert's single input is optional (INSERT ... SELECT). */
  inputs: 0 | 1 | 2;
}

export const OPS: Record<OpKind, OpMeta> = {
  SeqScan: { label: "Seq Scan", description: "Read every row of a table", color: "#2f81f7", inputs: 0 },
  Filter: { label: "Filter", description: "Keep rows matching a predicate", color: "#a371f7", inputs: 1 },
  Project: { label: "Project", description: "Compute output columns", color: "#d29922", inputs: 1 },
  NestedLoopJoin: { label: "Nested Loop Join", description: "Inner join of two inputs", color: "#3fb950", inputs: 2 },
  Insert: { label: "Insert", description: "Insert literal rows, or the input's rows", color: "#f0883e", inputs: 1 },
  Update: { label: "Update", description: "Rewrite the input's rows", color: "#db61a2", inputs: 1 },
  Delete: { label: "Delete", description: "Delete the input's rows", color: "#f85149", inputs: 1 },
  CreateTable: { label: "Create Table", description: "Create and register a table", color: "#39c5cf", inputs: 0 },
};

export const PALETTE_GROUPS: { title: string; kinds: OpKind[] }[] = [
  { title: "Read", kinds: ["SeqScan", "Filter", "Project", "NestedLoopJoin"] },
  { title: "Write", kinds: ["Insert", "Update", "Delete"] },
  { title: "Schema", kinds: ["CreateTable"] },
];

export function defaultParams(kind: OpKind, table = ""): Params {
  switch (kind) {
    case "CreateTable":
      return { kind, table: "", columns: [{ name: "id", type: "INT32", length: 0 }] };
    case "SeqScan":
      return { kind, table };
    case "Filter":
      return { kind, predicate: null };
    case "Project":
      return { kind, items: [{ alias: "", expr: null }] };
    case "Insert":
      return { kind, table, rows: [] };
    case "Update":
      return { kind, table, sets: [{ column: "", expr: null }] };
    case "Delete":
      return { kind, table };
    case "NestedLoopJoin":
      return { kind, predicate: null, blockSize: "" };
  }
}

export function summarize(p: Params): string {
  switch (p.kind) {
    case "CreateTable":
      return p.table ? `${p.table} (${p.columns.length} cols)` : "name not set";
    case "SeqScan":
    case "Delete":
      return p.table || "no table";
    case "Insert":
      return p.table ? `${p.table} · ${p.rows.length} literal row(s)` : "no table";
    case "Update":
      return p.table ? `${p.table} · ${p.sets.length} SET` : "no table";
    case "Filter":
      return p.predicate ? "predicate set" : "no predicate";
    case "Project":
      return `${p.items.length} column(s)`;
    case "NestedLoopJoin":
      return p.predicate ? "ON predicate" : "cross join";
  }
}
