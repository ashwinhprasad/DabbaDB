import type { ArithOp, CmpOp, ColumnInfo, ConstType, Expr, LogicOp } from "../types";

const CMP: Record<CmpOp, string> = { EQ: "=", NE: "≠", LT: "<", LE: "≤", GT: ">", GE: "≥" };
const LOGIC: Record<LogicOp, string> = { AND: "AND", OR: "OR", NOT: "NOT" };
const ARITH: Record<ArithOp, string> = { ADD: "+", SUB: "−", MUL: "×", DIV: "÷" };
const CONST_TYPES: ConstType[] = ["INT32", "INT64", "DOUBLE", "BOOLEAN", "VARCHAR"];

const MAX_DEPTH = 12;

function fresh(choice: string, columns: ColumnInfo[]): Expr {
  const [kind, op] = choice.split(":");
  switch (kind) {
    case "column":
      return { kind: "column", name: columns[0]?.name ?? "" };
    case "const":
      return { kind: "const", type: "INT32", value: "0" };
    case "cmp":
      return { kind: "cmp", op: op as CmpOp, left: null, right: null };
    case "logic":
      return { kind: "logic", op: op as LogicOp, left: null, right: null };
    default:
      return { kind: "arith", op: op as ArithOp, left: null, right: null };
  }
}

function Picker({ onPick, columns }: { onPick: (e: Expr) => void; columns: ColumnInfo[] }) {
  return (
    <select
      className="expr-picker"
      value=""
      onChange={(e) => e.target.value && onPick(fresh(e.target.value, columns))}
    >
      <option value="">+ choose…</option>
      <option value="column">Column</option>
      <option value="const">Constant</option>
      <optgroup label="Compare">
        {(Object.keys(CMP) as CmpOp[]).map((o) => (
          <option key={o} value={`cmp:${o}`}>
            {CMP[o]} ({o})
          </option>
        ))}
      </optgroup>
      <optgroup label="Logic">
        {(Object.keys(LOGIC) as LogicOp[]).map((o) => (
          <option key={o} value={`logic:${o}`}>
            {o}
          </option>
        ))}
      </optgroup>
      <optgroup label="Arithmetic">
        {(Object.keys(ARITH) as ArithOp[]).map((o) => (
          <option key={o} value={`arith:${o}`}>
            {ARITH[o]} ({o})
          </option>
        ))}
      </optgroup>
    </select>
  );
}

interface Props {
  value: Expr | null;
  onChange: (value: Expr | null) => void;
  /** Columns the expression may reference. */
  columns: ColumnInfo[];
  depth?: number;
}

export function ExprEditor({ value, onChange, columns, depth = 0 }: Props) {
  if (value === null) {
    return <Picker onPick={onChange} columns={columns} />;
  }
  const clear = (
    <button className="icon-btn" title="Remove" onClick={() => onChange(null)}>
      ×
    </button>
  );

  if (value.kind === "column") {
    const known = columns.some((c) => c.name === value.name);
    return (
      <div className="expr-row">
        <select
          value={value.name}
          className={known ? "" : "invalid"}
          onChange={(e) => onChange({ kind: "column", name: e.target.value })}
        >
          {!known && <option value={value.name}>{value.name || "(none)"}</option>}
          {columns.map((c) => (
            <option key={c.name} value={c.name}>
              {c.name} · {c.type}
            </option>
          ))}
        </select>
        {clear}
      </div>
    );
  }

  if (value.kind === "const") {
    return (
      <div className="expr-row">
        <select
          value={value.type}
          onChange={(e) => {
            const type = e.target.value as ConstType;
            onChange({ kind: "const", type, value: type === "BOOLEAN" ? "true" : type === "VARCHAR" ? "" : "0" });
          }}
        >
          {CONST_TYPES.map((t) => (
            <option key={t}>{t}</option>
          ))}
        </select>
        {value.type === "BOOLEAN" ? (
          <select value={value.value} onChange={(e) => onChange({ ...value, value: e.target.value })}>
            <option>true</option>
            <option>false</option>
          </select>
        ) : (
          <input
            value={value.value}
            placeholder={value.type === "VARCHAR" ? "text" : "number"}
            onChange={(e) => onChange({ ...value, value: e.target.value })}
          />
        )}
        {clear}
      </div>
    );
  }

  const isNot = value.kind === "logic" && value.op === "NOT";
  const ops: Record<string, string> =
    value.kind === "cmp" ? CMP : value.kind === "logic" ? LOGIC : ARITH;
  const setOp = (op: string) => {
    const next = { ...value, op } as Expr & { right: Expr | null };
    if (value.kind === "logic" && op === "NOT") next.right = null;
    onChange(next);
  };
  const child = (side: "left" | "right") => (
    <ExprEditor
      value={value[side]}
      onChange={(v) => onChange({ ...value, [side]: v } as Expr)}
      columns={columns}
      depth={depth + 1}
    />
  );

  if (depth >= MAX_DEPTH) {
    return <div className="hint">Nested too deeply.</div>;
  }
  return (
    <div className="expr-group">
      <div className="expr-row">
        <select className="op" value={value.op} onChange={(e) => setOp(e.target.value)}>
          {Object.entries(ops).map(([k, label]) => (
            <option key={k} value={k}>
              {label}
            </option>
          ))}
        </select>
        <span className="expr-kind">{value.kind === "cmp" ? "compare" : value.kind}</span>
        {clear}
      </div>
      <div className="expr-children">
        {child("left")}
        {!isNot && child("right")}
      </div>
    </div>
  );
}
