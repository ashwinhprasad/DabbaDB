import type { Edge, Node } from "@xyflow/react";
import type { Expr, OpKind, Params, TableInfo, WirePlan } from "./types";

export type OpNode = Node<{ kind: OpKind; params: Params }, "op">;

export const inputSlot = (e: Pick<Edge, "targetHandle">) => (e.targetHandle === "in1" ? 1 : 0);

// Empty expression slots are dropped; the backend reports them as "missing 'left'".
function expr(e: Expr | null): unknown {
  if (e === null) return undefined;
  switch (e.kind) {
    case "column":
      return e;
    case "const":
      return { kind: "const", type: e.type, value: e.type === "BOOLEAN" ? e.value === "true" : e.value };
    default:
      return { kind: e.kind, op: e.op, left: expr(e.left), right: expr(e.right) };
  }
}

function params(p: Params, tables: TableInfo[]): unknown {
  switch (p.kind) {
    case "CreateTable":
      return { table: p.table, columns: p.columns };
    case "SeqScan":
    case "Delete":
      return { table: p.table };
    case "Filter":
      return { predicate: expr(p.predicate) };
    case "Project":
      return { items: p.items.map((i) => ({ alias: i.alias, expr: expr(i.expr) })) };
    case "Insert": {
      const columns = tables.find((t) => t.name === p.table)?.columns ?? [];
      const rows = p.rows.map((row) =>
        row.map((cell, i) => (columns[i]?.type === "BOOLEAN" ? cell === "true" : cell)),
      );
      return { table: p.table, rows };
    }
    case "Update":
      return { table: p.table, sets: p.sets.map((s) => ({ column: s.column, expr: expr(s.expr) })) };
    case "NestedLoopJoin":
      return {
        predicate: expr(p.predicate),
        blockSize: p.blockSize.trim() === "" ? undefined : p.blockSize,
      };
  }
}

export function toWirePlan(nodes: OpNode[], edges: Edge[], tables: TableInfo[]): WirePlan {
  return {
    nodes: nodes.map((n) => ({ id: n.id, type: n.data.kind, params: params(n.data.params, tables) })),
    edges: edges.map((e) => ({ from: e.source, to: e.target, slot: inputSlot(e) })),
  };
}

export function scanPlan(table: string): WirePlan {
  return { nodes: [{ id: "preview", type: "SeqScan", params: { table } }], edges: [] };
}

/** True if a path leads from `from` to `to` along the edges. */
export function reaches(edges: Edge[], from: string, to: string): boolean {
  const seen = new Set<string>();
  const stack = [from];
  while (stack.length) {
    const cur = stack.pop()!;
    if (cur === to) return true;
    if (seen.has(cur)) continue;
    seen.add(cur);
    for (const e of edges) if (e.source === cur) stack.push(e.target);
  }
  return false;
}
