import { createContext, useContext } from "react";
import type { PlanReport } from "./types";

export const EMPTY_REPORT: PlanReport = { schemas: {}, nodeErrors: {}, planErrors: [] };

// What the backend last said about the canvas plan: per-node output schemas and errors.
export const PlanInfoContext = createContext<PlanReport>(EMPTY_REPORT);
export const usePlanInfo = () => useContext(PlanInfoContext);
