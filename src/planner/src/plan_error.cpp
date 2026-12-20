// src/planner/src/plan_error.cpp
#include "planner/plan_error.h"

namespace planner {

const char* planErrorKindName(PlanErrorKind kind) {
    switch (kind) {
        case PlanErrorKind::TableNotFound:   return "TableNotFound";
        case PlanErrorKind::TableExists:     return "TableExists";
        case PlanErrorKind::ColumnNotFound:  return "ColumnNotFound";
        case PlanErrorKind::AmbiguousColumn: return "AmbiguousColumn";
        case PlanErrorKind::DuplicateAlias:  return "DuplicateAlias";
        case PlanErrorKind::DuplicateColumn: return "DuplicateColumn";
        case PlanErrorKind::TypeMismatch:    return "TypeMismatch";
        case PlanErrorKind::InvalidValue:    return "InvalidValue";
        case PlanErrorKind::InvalidSchema:   return "InvalidSchema";
        case PlanErrorKind::Catalog:         return "Catalog";
        case PlanErrorKind::Unsupported:     return "Unsupported";
    }
    return "?";
}

} // namespace planner
