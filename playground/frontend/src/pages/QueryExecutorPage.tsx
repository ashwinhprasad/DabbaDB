import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  addEdge,
  applyEdgeChanges,
  applyNodeChanges,
  Background,
  Controls,
  MiniMap,
  ReactFlow,
  useReactFlow,
  type Connection,
  type Edge,
  type EdgeChange,
  type NodeChange,
} from "@xyflow/react";
import { api } from "../api";
import { Inspector } from "../components/Inspector";
import { OpNodeView } from "../components/OpNodeView";
import { DRAG_MIME, Palette, type DragPayload } from "../components/Palette";
import { ResultsPanel, type ResultView } from "../components/ResultsPanel";
import { defaultParams } from "../ops";
import { inputSlot, reaches, scanPlan, toWirePlan, type OpNode } from "../plan";
import { EMPTY_REPORT, PlanInfoContext } from "../planInfo";
import type { ColumnInfo, Params, PlanReport, TableInfo, WirePlan } from "../types";


const STORAGE_KEY = "dabbadb.playground.queryExecutor.v1";
const nodeTypes = { op: OpNodeView };

interface Saved {
  nodes: OpNode[];
  edges: Edge[];
  counter: number;
}

function load(): Saved {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (raw) return JSON.parse(raw) as Saved;
  } catch {
    /* fall through to an empty canvas */
  }
  return { nodes: [], edges: [], counter: 1 };
}

export function QueryExecutorPage() {
  const initial = useRef(load()).current;
  const [nodes, setNodes] = useState<OpNode[]>(initial.nodes);
  const [edges, setEdges] = useState<Edge[]>(initial.edges);
  const counter = useRef(initial.counter);
  const [selectedId, setSelectedId] = useState<string | null>(null);

  const [tables, setTables] = useState<TableInfo[]>([]);
  const [tablesError, setTablesError] = useState<string | null>(null);
  const [report, setReport] = useState<PlanReport>(EMPTY_REPORT);
  const [result, setResult] = useState<ResultView | null>(null);
  const [previewing, setPreviewing] = useState<string | null>(null);
  const [busy, setBusy] = useState(false);

  const wrapper = useRef<HTMLDivElement>(null);
  const flow = useReactFlow();

  // ── persistence ────────────────────────────────────────────────────────────
  useEffect(() => {
    const saved: Saved = { nodes, edges, counter: counter.current };
    localStorage.setItem(STORAGE_KEY, JSON.stringify(saved));
  }, [nodes, edges]);

  // ── tables ─────────────────────────────────────────────────────────────────
  const refreshTables = useCallback(async () => {
    try {
      const res = await api.tables();
      if (res.ok && res.tables) {
        setTables(res.tables);
        setTablesError(null);
      } else {
        setTablesError(res.error?.message ?? "Could not load tables.");
      }
    } catch (e) {
      setTablesError((e as Error).message);
    }
  }, []);
  useEffect(() => void refreshTables(), [refreshTables]);

  // ── live validation: per-node output schemas and errors ───────────────────
  const wirePlan = useMemo(() => toWirePlan(nodes, edges, tables), [nodes, edges, tables]);
  useEffect(() => {
    if (nodes.length === 0) {
      setReport(EMPTY_REPORT);
      return;
    }
    let stale = false;
    const timer = setTimeout(async () => {
      try {
        const res = await api.validate(wirePlan);
        if (!stale) {
          setReport({
            schemas: res.schemas ?? {},
            nodeErrors: res.nodeErrors ?? {},
            planErrors: res.planErrors ?? [],
          });
        }
      } catch {
        /* the toolbar reports connectivity; keep the last known report */
      }
    }, 250);
    return () => {
      stale = true;
      clearTimeout(timer);
    };
  }, [wirePlan, nodes.length]);

  // ── canvas editing ─────────────────────────────────────────────────────────
  const onNodesChange = useCallback(
    (changes: NodeChange[]) => setNodes((ns) => applyNodeChanges(changes, ns) as OpNode[]),
    [],
  );
  const onEdgesChange = useCallback(
    (changes: EdgeChange[]) => setEdges((es) => applyEdgeChanges(changes, es)),
    [],
  );

  const isValidConnection = useCallback(
    (c: Connection | Edge) => {
      if (!c.source || !c.target || c.source === c.target) return false;
      if (reaches(edges, c.target, c.source)) return false; // would create a cycle
      if (edges.some((e) => e.source === c.source)) return false; // an output feeds one parent
      const slot = c.targetHandle === "in1" ? 1 : 0;
      if (edges.some((e) => e.target === c.target && inputSlot(e) === slot)) return false;
      return true;
    },
    [edges],
  );
  const onConnect = useCallback((c: Connection) => setEdges((es) => addEdge(c, es)), []);

  const addNode = useCallback(
    (payload: DragPayload, position?: { x: number; y: number }) => {
      const id = `n${counter.current++}`;
      const fallback = { x: 80 + (nodes.length % 5) * 40, y: 80 + (nodes.length % 5) * 40 };
      const node: OpNode = {
        id,
        type: "op",
        position: position ?? fallback,
        data: { kind: payload.kind, params: defaultParams(payload.kind, payload.table ?? "") },
      };
      setNodes((ns) => [...ns, node]);
      setSelectedId(id);
    },
    [nodes.length],
  );

  const onDrop = useCallback(
    (e: React.DragEvent) => {
      e.preventDefault();
      const raw = e.dataTransfer.getData(DRAG_MIME);
      if (!raw) return;
      addNode(JSON.parse(raw) as DragPayload, flow.screenToFlowPosition({ x: e.clientX, y: e.clientY }));
    },
    [addNode, flow],
  );

  const updateParams = useCallback(
    (params: Params) =>
      setNodes((ns) => ns.map((n) => (n.id === selectedId ? { ...n, data: { ...n.data, params } } : n))),
    [selectedId],
  );

  const deleteSelected = useCallback(() => {
    if (!selectedId) return;
    setNodes((ns) => ns.filter((n) => n.id !== selectedId));
    setEdges((es) => es.filter((e) => e.source !== selectedId && e.target !== selectedId));
    setSelectedId(null);
  }, [selectedId]);

  const selected = nodes.find((n) => n.id === selectedId) ?? null;
  const inputSchemas: (ColumnInfo[] | null)[] = useMemo(() => {
    if (!selected) return [];
    return [0, 1].map((slot) => {
      const edge = edges.find((e) => e.target === selected.id && inputSlot(e) === slot);
      return edge ? (report.schemas[edge.source] ?? null) : null;
    });
  }, [selected, edges, report]);

  // ── running ────────────────────────────────────────────────────────────────
  const run = useCallback(
    async (plan: WirePlan, title: string) => {
      setBusy(true);
      setResult({ title, response: null, error: null, running: true });
      try {
        const response = await api.execute(plan);
        setResult({ title, response, error: null, running: false });
        if (response.schemas) {
          setReport({
            schemas: response.schemas,
            nodeErrors: response.nodeErrors ?? {},
            planErrors: response.planErrors ?? [],
          });
        }
        await refreshTables();
      } catch (e) {
        setResult({ title, response: null, error: (e as Error).message, running: false });
      } finally {
        setBusy(false);
      }
    },
    [refreshTables],
  );

  const execute = () => run(wirePlan, `Plan with ${nodes.length} node(s)`);
  const preview = (table: string) => {
    setPreviewing(table);
    void run(scanPlan(table), `Preview of ${table}`);
  };

  // ── toolbar actions ────────────────────────────────────────────────────────
  const clearCanvas = () => {
    if (nodes.length && !confirm("Clear the canvas?")) return;
    setNodes([]);
    setEdges([]);
    setSelectedId(null);
    setResult(null);
  };

  const resetDb = async () => {
    if (!confirm("Delete every table and row in the playground database?")) return;
    try {
      const res = await api.reset();
      if (!res.ok) throw new Error(res.error?.message ?? "Reset failed");
      setPreviewing(null);
      setResult(null);
      await refreshTables();
    } catch (e) {
      setResult({ title: "Reset database", response: null, error: (e as Error).message, running: false });
    }
  };

  const exportPlan = () => {
    const blob = new Blob([JSON.stringify({ nodes, edges, counter: counter.current }, null, 2)], {
      type: "application/json",
    });
    const a = document.createElement("a");
    a.href = URL.createObjectURL(blob);
    a.download = "query-plan.json";
    a.click();
    URL.revokeObjectURL(a.href);
  };

  const importPlan = (file: File) => {
    file
      .text()
      .then((text) => {
        const data = JSON.parse(text) as Saved;
        if (!Array.isArray(data.nodes) || !Array.isArray(data.edges)) throw new Error("Not a plan file");
        setNodes(data.nodes);
        setEdges(data.edges);
        counter.current = data.counter ?? data.nodes.length + 1;
        setSelectedId(null);
      })
      .catch((e: Error) =>
        setResult({ title: "Import", response: null, error: `Import failed: ${e.message}`, running: false }),
      );
  };

  const fileInput = useRef<HTMLInputElement>(null);

  return (
    <PlanInfoContext.Provider value={report}>
      <div className="page">
        <div className="toolbar">
          <button className="primary" disabled={busy || nodes.length === 0} onClick={execute}>
            ▶ Execute
          </button>
          <button onClick={clearCanvas}>Clear canvas</button>
          <button onClick={exportPlan} disabled={nodes.length === 0}>Export plan</button>
          <button onClick={() => fileInput.current?.click()}>Import plan</button>
          <input
            ref={fileInput}
            type="file"
            accept="application/json"
            hidden
            onChange={(e) => {
              const f = e.target.files?.[0];
              if (f) importPlan(f);
              e.target.value = "";
            }}
          />
          <span className="spacer" />
          <button className="danger" onClick={resetDb}>Reset database</button>
        </div>

        <div className="workspace">
          <Palette
            tables={tables}
            tablesError={tablesError}
            previewing={previewing}
            onPreview={preview}
            onAdd={(p) => addNode(p)}
          />
          <div className="canvas" ref={wrapper} onDrop={onDrop} onDragOver={(e) => e.preventDefault()}>
            <ReactFlow
              nodes={nodes}
              edges={edges}
              nodeTypes={nodeTypes}
              onNodesChange={onNodesChange}
              onEdgesChange={onEdgesChange}
              onConnect={onConnect}
              isValidConnection={isValidConnection}
              onNodeClick={(_, n) => setSelectedId(n.id)}
              onPaneClick={() => setSelectedId(null)}
              deleteKeyCode={["Backspace", "Delete"]}
              colorMode="dark"
              fitView
            >
              <Background />
              <Controls />
              <MiniMap pannable zoomable />
            </ReactFlow>
            {nodes.length === 0 && (
              <div className="canvas-empty">Drag an operator or a table here to start a plan.</div>
            )}
          </div>
          <Inspector
            node={selected}
            tables={tables}
            inputSchemas={inputSchemas}
            onChange={updateParams}
            onDelete={deleteSelected}
          />
        </div>

        <ResultsPanel view={result} planErrors={report.planErrors} />
      </div>
    </PlanInfoContext.Provider>
  );
}
