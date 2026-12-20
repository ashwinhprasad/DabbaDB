export type ColType = "INT32" | "INT64" | "DOUBLE" | "BOOLEAN" | "CHAR" | "VARCHAR";
export const COL_TYPES: ColType[] = ["INT32", "INT64", "DOUBLE", "BOOLEAN", "CHAR", "VARCHAR"];
export const isStringType = (t: ColType) => t === "CHAR" || t === "VARCHAR";

export interface ColumnInfo {
  name: string;
  type: ColType;
  length: number;
}

export interface TableInfo {
  name: string;
  columns: ColumnInfo[];
}

export type CmpOp = "EQ" | "NE" | "LT" | "LE" | "GT" | "GE";
export type LogicOp = "AND" | "OR" | "NOT";
export type ArithOp = "ADD" | "SUB" | "MUL" | "DIV";

// A constant's value is held as text while editing and converted by the backend.
export type ConstType = "INT32" | "INT64" | "DOUBLE" | "BOOLEAN" | "VARCHAR";

export type Expr =
  | { kind: "column"; name: string }
  | { kind: "const"; type: ConstType; value: string }
  | { kind: "cmp"; op: CmpOp; left: Expr | null; right: Expr | null }
  | { kind: "logic"; op: LogicOp; left: Expr | null; right: Expr | null }
  | { kind: "arith"; op: ArithOp; left: Expr | null; right: Expr | null };

export type OpKind =
  | "CreateTable"
  | "SeqScan"
  | "Filter"
  | "Project"
  | "Insert"
  | "Update"
  | "Delete"
  | "NestedLoopJoin";

export interface ProjectItem {
  alias: string;
  expr: Expr | null;
}
export interface SetClause {
  column: string;
  expr: Expr | null;
}

export type Params =
  | { kind: "CreateTable"; table: string; columns: ColumnInfo[] }
  | { kind: "SeqScan"; table: string }
  | { kind: "Filter"; predicate: Expr | null }
  | { kind: "Project"; items: ProjectItem[] }
  | { kind: "Insert"; table: string; rows: string[][] }
  | { kind: "Update"; table: string; sets: SetClause[] }
  | { kind: "Delete"; table: string }
  | { kind: "NestedLoopJoin"; predicate: Expr | null; blockSize: string };

export interface ApiError {
  code: string;
  message: string;
  nodeId?: string;
}

export interface PlanReport {
  schemas: Record<string, ColumnInfo[]>;
  nodeErrors: Record<string, ApiError>;
  planErrors: ApiError[];
}

export interface ExecResponse extends Partial<PlanReport> {
  ok: boolean;
  error?: ApiError;
  columns?: ColumnInfo[];
  rows?: unknown[][];
  rowCount?: number;
  truncated?: boolean;
  elapsedMs?: number;
  warning?: string;
}

export interface WirePlan {
  nodes: { id: string; type: OpKind; params: unknown }[];
  edges: { from: string; to: string; slot: number }[];
}
