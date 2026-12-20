import { OPS, PALETTE_GROUPS } from "../ops";
import type { OpKind, TableInfo } from "../types";

export const DRAG_MIME = "application/x-dabbadb-node";
export interface DragPayload {
  kind: OpKind;
  table?: string;
}

function startDrag(e: React.DragEvent, payload: DragPayload) {
  e.dataTransfer.setData(DRAG_MIME, JSON.stringify(payload));
  e.dataTransfer.effectAllowed = "copy";
}

interface Props {
  tables: TableInfo[];
  tablesError: string | null;
  previewing: string | null;
  onPreview: (table: string) => void;
  onAdd: (payload: DragPayload) => void;
}

export function Palette({ tables, tablesError, previewing, onPreview, onAdd }: Props) {
  return (
    <aside className="sidebar">
      <section>
        <h3>Operators</h3>
        <p className="hint">Drag onto the canvas, or double-click to add.</p>
        {PALETTE_GROUPS.map((g) => (
          <div key={g.title} className="palette-group">
            <h4>{g.title}</h4>
            {g.kinds.map((kind) => (
              <div
                key={kind}
                className="palette-item"
                draggable
                onDragStart={(e) => startDrag(e, { kind })}
                onDoubleClick={() => onAdd({ kind })}
                title={OPS[kind].description}
                style={{ borderLeftColor: OPS[kind].color }}
              >
                <strong>{OPS[kind].label}</strong>
                <span>{OPS[kind].description}</span>
              </div>
            ))}
          </div>
        ))}
      </section>

      <section>
        <h3>Tables</h3>
        {tablesError && <div className="banner error">{tablesError}</div>}
        {!tablesError && tables.length === 0 && (
          <p className="hint">No tables yet. Use a Create Table node.</p>
        )}
        {tables.map((t) => (
          <div
            key={t.name}
            className={`table-item${previewing === t.name ? " active" : ""}`}
            draggable
            onDragStart={(e) => startDrag(e, { kind: "SeqScan", table: t.name })}
            onDoubleClick={() => onAdd({ kind: "SeqScan", table: t.name })}
            onClick={() => onPreview(t.name)}
            title="Click to preview rows. Drag onto the canvas to scan it."
          >
            <strong>{t.name}</strong>
            <ul>
              {t.columns.map((c) => (
                <li key={c.name}>
                  {c.name} <em>{c.type}{c.length ? `(${c.length})` : ""}</em>
                </li>
              ))}
            </ul>
          </div>
        ))}
      </section>
    </aside>
  );
}
