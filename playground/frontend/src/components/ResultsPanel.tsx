import type { ApiError, ColType, ExecResponse } from "../types";

export interface ResultView {
  title: string;
  response: ExecResponse | null;
  error: string | null;
  running: boolean;
}

function cell(v: unknown, type: ColType): string {
  if (typeof v === "boolean") return v ? "true" : "false";
  // JSON loses the distinction between 5 and 5.0; the column type restores it.
  if (type === "DOUBLE" && typeof v === "number" && Number.isInteger(v)) return v.toFixed(1);
  return String(v);
}

export function ResultsPanel({ view, planErrors }: { view: ResultView | null; planErrors: ApiError[] }) {
  return (
    <div className="results">
      <div className="results-head">
        <strong>Results</strong>
        {view && <span className="hint">{view.title}</span>}
        {view?.response?.ok && (
          <span className="hint">
            {view.response.rowCount} row(s) · {view.response.elapsedMs?.toFixed(2)} ms
          </span>
        )}
      </div>
      <div className="results-body">
        {planErrors.map((e, i) => (
          <div key={i} className="banner error">{e.message}</div>
        ))}
        {!view && planErrors.length === 0 && (
          <p className="hint">Build a plan, then press Execute. Click a table to preview it.</p>
        )}
        {view?.running && <p className="hint">Running…</p>}
        {view?.error && <div className="banner error">{view.error}</div>}
        {view?.response && !view.response.ok && view.response.error && (
          <div className="banner error">
            {view.response.error.code}: {view.response.error.message}
          </div>
        )}
        {view?.response?.warning && <div className="banner warn">{view.response.warning}</div>}
        {view?.response?.ok && view.response.columns && (
          <>
            <table>
              <thead>
                <tr>
                  {view.response.columns.map((c) => (
                    <th key={c.name}>
                      {c.name} <em>{c.type}</em>
                    </th>
                  ))}
                </tr>
              </thead>
              <tbody>
                {view.response.rows?.map((row, r) => (
                  <tr key={r}>
                    {row.map((v, c) => (
                      <td key={c}>{cell(v, view.response!.columns![c].type)}</td>
                    ))}
                  </tr>
                ))}
              </tbody>
            </table>
            {view.response.rows?.length === 0 && <p className="hint">No rows.</p>}
            {view.response.truncated && (
              <div className="banner warn">Showing the first {view.response.rows?.length} rows only.</div>
            )}
          </>
        )}
      </div>
    </div>
  );
}
