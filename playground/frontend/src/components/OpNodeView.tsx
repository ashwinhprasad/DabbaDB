import { Handle, Position, type NodeProps } from "@xyflow/react";
import { OPS, summarize } from "../ops";
import { usePlanInfo } from "../planInfo";
import type { OpNode } from "../plan";

export function OpNodeView({ id, data, selected }: NodeProps<OpNode>) {
  const meta = OPS[data.kind];
  const info = usePlanInfo();
  const error = info.nodeErrors[id];
  const schema = info.schemas[id];

  return (
    <div
      className={`op-node${selected ? " selected" : ""}${error ? " errored" : ""}`}
      style={{ borderTopColor: meta.color }}
    >
      {meta.inputs === 1 && <Handle type="target" position={Position.Left} id="in0" />}
      {meta.inputs === 2 && (
        <>
          <Handle type="target" position={Position.Left} id="in0" style={{ top: "30%" }} />
          <Handle type="target" position={Position.Left} id="in1" style={{ top: "70%" }} />
          <span className="handle-label" style={{ top: "30%" }}>L</span>
          <span className="handle-label" style={{ top: "70%" }}>R</span>
        </>
      )}
      <div className="op-title" style={{ color: meta.color }}>{meta.label}</div>
      <div className="op-summary">{summarize(data.params)}</div>
      {schema && !error && (
        <div className="op-schema">{schema.map((c) => c.name).join(", ")}</div>
      )}
      {error && <div className="op-error" title={error.message}>{error.code}: {error.message}</div>}
      <Handle type="source" position={Position.Right} id="out" />
    </div>
  );
}
