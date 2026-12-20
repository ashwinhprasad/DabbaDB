import { OPS } from "../ops";
import { usePlanInfo } from "../planInfo";
import type { OpNode } from "../plan";
import {
  COL_TYPES,
  isStringType,
  type ColumnInfo,
  type Params,
  type TableInfo,
} from "../types";
import { ExprEditor } from "./ExprEditor";

interface Props {
  node: OpNode | null;
  tables: TableInfo[];
  /** Output schema of each input slot, as reported by the backend (null: not known). */
  inputSchemas: (ColumnInfo[] | null)[];
  onChange: (params: Params) => void;
  onDelete: () => void;
}

function TablePicker({ value, tables, onChange }: { value: string; tables: TableInfo[]; onChange: (v: string) => void }) {
  return (
    <label>
      Table
      <select value={value} onChange={(e) => onChange(e.target.value)}>
        <option value="">(choose)</option>
        {tables.map((t) => (
          <option key={t.name}>{t.name}</option>
        ))}
        {value && !tables.some((t) => t.name === value) && <option>{value}</option>}
      </select>
    </label>
  );
}

function joinColumns(inputs: (ColumnInfo[] | null)[]): ColumnInfo[] {
  return inputs.flatMap((s) => s ?? []);
}

export function Inspector({ node, tables, inputSchemas, onChange, onDelete }: Props) {
  const info = usePlanInfo();
  if (!node) {
    return (
      <aside className="inspector">
        <h3>Inspector</h3>
        <p className="hint">Select a node to edit it.</p>
      </aside>
    );
  }
  const p = node.data.params;
  const meta = OPS[node.data.kind];
  const error = info.nodeErrors[node.id];
  const upstream = inputSchemas[0] ?? [];

  let body: React.ReactNode = null;
  switch (p.kind) {
    case "SeqScan":
    case "Delete":
      body = <TablePicker value={p.table} tables={tables} onChange={(table) => onChange({ ...p, table })} />;
      if (p.kind === "Delete")
        body = (
          <>
            {body}
            <p className="hint">Input must be a Seq Scan of this table, optionally through a Filter.</p>
          </>
        );
      break;

    case "Filter":
      body = (
        <>
          <h4>Predicate</h4>
          {inputSchemas[0] === null && <p className="hint">Connect an input to choose columns.</p>}
          <ExprEditor value={p.predicate} columns={upstream} onChange={(predicate) => onChange({ ...p, predicate })} />
        </>
      );
      break;

    case "Project":
      body = (
        <>
          <h4>Output columns</h4>
          {inputSchemas[0] === null && <p className="hint">Connect an input to choose columns.</p>}
          {p.items.map((item, i) => (
            <div key={i} className="card">
              <div className="expr-row">
                <input
                  placeholder="alias"
                  value={item.alias}
                  onChange={(e) =>
                    onChange({ ...p, items: p.items.map((x, j) => (j === i ? { ...x, alias: e.target.value } : x)) })
                  }
                />
                <button className="icon-btn" title="Remove column" onClick={() => onChange({ ...p, items: p.items.filter((_, j) => j !== i) })}>
                  ×
                </button>
              </div>
              <ExprEditor
                value={item.expr}
                columns={upstream}
                onChange={(expr) =>
                  onChange({ ...p, items: p.items.map((x, j) => (j === i ? { ...x, expr } : x)) })
                }
              />
            </div>
          ))}
          <button onClick={() => onChange({ ...p, items: [...p.items, { alias: "", expr: null }] })}>+ Add column</button>
        </>
      );
      break;

    case "NestedLoopJoin":
      body = (
        <>
          <h4>Join predicate</h4>
          <p className="hint">
            Evaluated over left columns followed by right columns. Leave empty for a cross join. Column names must be
            unique across both sides; put a Project under one input to rename.
          </p>
          <ExprEditor
            value={p.predicate}
            columns={joinColumns(inputSchemas)}
            onChange={(predicate) => onChange({ ...p, predicate })}
          />
          <label>
            Block size (optional)
            <input value={p.blockSize} placeholder="128" onChange={(e) => onChange({ ...p, blockSize: e.target.value })} />
          </label>
        </>
      );
      break;

    case "Insert": {
      const table = tables.find((t) => t.name === p.table);
      const connected = inputSchemas[0] !== null;
      body = (
        <>
          <TablePicker
            value={p.table}
            tables={tables}
            onChange={(t) => onChange({ ...p, table: t, rows: [] })}
          />
          {connected ? (
            <p className="hint">INSERT … SELECT: the connected input supplies the rows. Disconnect it to type literal rows.</p>
          ) : (
            <>
              <h4>Rows</h4>
              {!table && <p className="hint">Choose a table first.</p>}
              {table && (
                <div className="grid-wrap">
                  <table className="grid">
                    <thead>
                      <tr>
                        {table.columns.map((c) => (
                          <th key={c.name}>
                            {c.name}
                            <em>{c.type}</em>
                          </th>
                        ))}
                        <th />
                      </tr>
                    </thead>
                    <tbody>
                      {p.rows.map((row, r) => (
                        <tr key={r}>
                          {table.columns.map((c, i) => (
                            <td key={c.name}>
                              {c.type === "BOOLEAN" ? (
                                <select
                                  value={row[i] ?? "false"}
                                  onChange={(e) => setCell(r, i, e.target.value)}
                                >
                                  <option>true</option>
                                  <option>false</option>
                                </select>
                              ) : (
                                <input value={row[i] ?? ""} onChange={(e) => setCell(r, i, e.target.value)} />
                              )}
                            </td>
                          ))}
                          <td>
                            <button className="icon-btn" onClick={() => onChange({ ...p, rows: p.rows.filter((_, j) => j !== r) })}>
                              ×
                            </button>
                          </td>
                        </tr>
                      ))}
                    </tbody>
                  </table>
                </div>
              )}
              {table && (
                <button
                  onClick={() =>
                    onChange({
                      ...p,
                      rows: [...p.rows, table.columns.map((c) => (c.type === "BOOLEAN" ? "false" : ""))],
                    })
                  }
                >
                  + Add row
                </button>
              )}
            </>
          )}
        </>
      );
      function setCell(r: number, i: number, v: string) {
        if (p.kind !== "Insert") return;
        onChange({ ...p, rows: p.rows.map((row, j) => (j === r ? row.map((x, k) => (k === i ? v : x)) : row)) });
      }
      break;
    }

    case "Update": {
      const table = tables.find((t) => t.name === p.table);
      body = (
        <>
          <TablePicker value={p.table} tables={tables} onChange={(t) => onChange({ ...p, table: t })} />
          <p className="hint">Input must be a Seq Scan of this table, optionally through a Filter.</p>
          <h4>SET</h4>
          {p.sets.map((s, i) => (
            <div key={i} className="card">
              <div className="expr-row">
                <select
                  value={s.column}
                  onChange={(e) =>
                    onChange({ ...p, sets: p.sets.map((x, j) => (j === i ? { ...x, column: e.target.value } : x)) })
                  }
                >
                  <option value="">(column)</option>
                  {table?.columns.map((c) => (
                    <option key={c.name}>{c.name}</option>
                  ))}
                </select>
                <span>=</span>
                <button className="icon-btn" title="Remove" onClick={() => onChange({ ...p, sets: p.sets.filter((_, j) => j !== i) })}>
                  ×
                </button>
              </div>
              <ExprEditor
                value={s.expr}
                columns={upstream}
                onChange={(expr) => onChange({ ...p, sets: p.sets.map((x, j) => (j === i ? { ...x, expr } : x)) })}
              />
            </div>
          ))}
          <button onClick={() => onChange({ ...p, sets: [...p.sets, { column: "", expr: null }] })}>+ Add SET</button>
        </>
      );
      break;
    }

    case "CreateTable":
      body = (
        <>
          <label>
            Table name
            <input value={p.table} placeholder="letters, digits, _" onChange={(e) => onChange({ ...p, table: e.target.value })} />
          </label>
          <h4>Columns</h4>
          {p.columns.map((c, i) => {
            const set = (patch: Partial<ColumnInfo>) =>
              onChange({ ...p, columns: p.columns.map((x, j) => (j === i ? { ...x, ...patch } : x)) });
            return (
              <div key={i} className="expr-row">
                <input value={c.name} placeholder="name" onChange={(e) => set({ name: e.target.value })} />
                <select
                  value={c.type}
                  onChange={(e) => {
                    const type = e.target.value as ColumnInfo["type"];
                    set({ type, length: isStringType(type) ? c.length || 32 : 0 });
                  }}
                >
                  {COL_TYPES.map((t) => (
                    <option key={t}>{t}</option>
                  ))}
                </select>
                {isStringType(c.type) && (
                  <input
                    className="short"
                    type="number"
                    min={1}
                    value={c.length}
                    onChange={(e) => set({ length: Number(e.target.value) })}
                  />
                )}
                <button className="icon-btn" onClick={() => onChange({ ...p, columns: p.columns.filter((_, j) => j !== i) })}>
                  ×
                </button>
              </div>
            );
          })}
          <button onClick={() => onChange({ ...p, columns: [...p.columns, { name: "", type: "INT32", length: 0 }] })}>
            + Add column
          </button>
        </>
      );
      break;
  }

  return (
    <aside className="inspector">
      <h3 style={{ color: meta.color }}>{meta.label}</h3>
      <p className="hint">{meta.description}</p>
      {error && (
        <div className="banner error">
          {error.code}: {error.message}
        </div>
      )}
      {body}
      <button className="danger" onClick={onDelete}>Delete node</button>
    </aside>
  );
}
