#define WIN32_LEAN_AND_MEAN
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <ProArray.h>
#include <ProAsmcomp.h>
#include <ProAsmcomppath.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProModelitem.h>
#include <ProSelection.h>
#include <ProSurface.h>
#include <ProWindows.h>
#include "bridge.h"

typedef struct ConstraintPlacement {
    ProAsmcompconstraint *native_constraints;
    BridgeAssemblyConstraint *constraints;
    int count;
    ProMatrix initial;
    ProMatrix actual;
    ProBoolean placed;
    ProBoolean frozen;
} ConstraintPlacement;

static ProError FindComponent(ProAssembly assembly, int component_id, ProAsmcomp *component)
{
    ProFeattype type;
    ProError status;

    if (assembly == NULL || component_id <= 0 || component == NULL) return PRO_TK_BAD_INPUTS;
    status = ProFeatureInit((ProSolid)assembly, component_id, component);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureTypeGet(component, &type);
    if (status != PRO_TK_NO_ERROR) return status;
    return type == PRO_FEAT_COMPONENT ? PRO_TK_NO_ERROR : PRO_TK_INVALID_TYPE;
}

static int HasLengthOffset(ProAsmcompConstrType type)
{
    return type == PRO_ASM_MATE_OFF || type == PRO_ASM_ALIGN_OFF ||
           type == PRO_ASM_LINE_DIST || type == PRO_ASM_PNT_DIST ||
           type == PRO_ASM_PNT_ON_LINE_DIST || type == PRO_ASM_PNT_ON_SRF_DIST ||
           type == PRO_ASM_EDGE_ON_SRF_DIST;
}

static void ReadReference(ProAsmcompconstraint constraint, int assembly_side,
                           ProAssembly assembly, ProAsmcomp *component, BridgeAssemblyReference *reference)
{
    ProSelection selection = NULL;
    ProModelitem item;
    ProAsmcomppath path = {0};
    ProMdl reference_root = (ProMdl)assembly;
    ProFeature feature;
    ProFeattype feature_type;
    ProError status;
    int start = 0;

    memset(reference, 0, sizeof(*reference));
    status = assembly_side ? ProAsmcompconstraintAsmreferenceGet(constraint, &selection, &reference->side) :
                             ProAsmcompconstraintCompreferenceGet(constraint, &selection, &reference->side);
    if (status != PRO_TK_NO_ERROR || selection == NULL ||
        ProSelectionModelitemGet(selection, &item) != PRO_TK_NO_ERROR) return;
    if (ProSelectionAsmcomppathGet(selection, &path) != PRO_TK_NO_ERROR) path.table_num = 0;
    if (path.table_num < 0 || path.table_num > PRO_MAX_ASSEM_LEVEL) return;
    if (!assembly_side) {
        if (ProAsmcompMdlGet(component, &reference_root) != PRO_TK_NO_ERROR) return;
        if (path.table_num > 0 && path.owner == (ProSolid)assembly) {
            if (path.comp_id_table[0] != component->id) return;
            start = 1;
        }
    }
    if (path.table_num == start) {
        if (item.owner != reference_root) return;
    } else {
        if (start == 0 && path.owner != (ProSolid)reference_root) return;
        reference->path.length = path.table_num - start;
        memcpy(reference->path.ids, &path.comp_id_table[start],
               (size_t)reference->path.length * sizeof(path.comp_id_table[0]));
    }
    reference->id = item.id;
    reference->type = item.type;
    if (item.type == PRO_SURFACE && ProGeomitemFeatureGet(&item, &feature) == PRO_TK_NO_ERROR &&
        ProFeatureTypeGet(&feature, &feature_type) == PRO_TK_NO_ERROR && feature_type == PRO_FEAT_DATUM)
        reference->datum_plane = PRO_B_TRUE;
    reference->valid = PRO_B_TRUE;
}

static ProError DescribeConstraints(ProAssembly assembly, ProAsmcomp *component,
                                    ProAsmcompconstraint *native_constraints, int count,
                                    BridgeAssemblyConstraint **constraints)
{
    BridgeAssemblyConstraint *items;
    ProError status = PRO_TK_NO_ERROR;
    int index;

    *constraints = NULL;
    if (count == 0) return PRO_TK_NO_ERROR;
    if (count < 0 || native_constraints == NULL) return PRO_TK_BAD_INPUTS;
    items = (BridgeAssemblyConstraint *)calloc((size_t)count, sizeof(*items));
    if (items == NULL) return PRO_TK_OUT_OF_MEMORY;
    for (index = 0; index < count; ++index) {
        ProAsmcompconstraint native = native_constraints[index];
        BridgeAssemblyConstraint *item = &items[index];

        status = ProAsmcompconstraintTypeGet(native, &item->type);
        if (status != PRO_TK_NO_ERROR) break;
        status = ProAsmcompconstraintAttributesGet(native, &item->attributes);
        if (status != PRO_TK_NO_ERROR) break;
        ReadReference(native, 1, assembly, component, &item->assembly_reference);
        ReadReference(native, 0, assembly, component, &item->component_reference);
        if (HasLengthOffset(item->type)) {
            status = ProAsmcompconstraintOffsetGet(native, &item->offset);
            if (status == PRO_TK_NO_ERROR && _finite(item->offset)) item->offset_valid = PRO_B_TRUE;
            status = PRO_TK_NO_ERROR;
        }
    }
    if (status != PRO_TK_NO_ERROR) free(items);
    else *constraints = items;
    return status;
}

static ProError ReadConstraints(ProAssembly assembly, ProAsmcomp *component,
                                 ConstraintPlacement *placement)
{
    ProError status;

    status = ProAsmcompConstraintsGet(component, &placement->native_constraints);
    if (status == PRO_TK_E_NOT_FOUND) return PRO_TK_NO_ERROR;
    if (status != PRO_TK_NO_ERROR) return status;
    if (placement->native_constraints == NULL) return PRO_TK_NO_ERROR;
    status = ProArraySizeGet((ProArray)placement->native_constraints, &placement->count);
    if (status != PRO_TK_NO_ERROR) return status;
    return DescribeConstraints(assembly, component, placement->native_constraints,
                               placement->count, &placement->constraints);
}

static void FreePlacement(ConstraintPlacement *placement)
{
    if (placement->native_constraints != NULL)
        ProAsmcompconstraintArrayFree(placement->native_constraints);
    free(placement->constraints);
    memset(placement, 0, sizeof(*placement));
}

ProError BridgeAssemblyGetConstraints(ProAssembly assembly, int component_id,
                                     BridgeAssemblyConstraint **constraints, int *count)
{
    ProAsmcomp component;
    ConstraintPlacement placement = {0};
    ProError status;

    if (constraints == NULL || count == NULL) return PRO_TK_BAD_INPUTS;
    *constraints = NULL;
    *count = 0;
    BridgeSetStage("find_component_for_constraint_inspection");
    status = FindComponent(assembly, component_id, &component);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("read_native_component_constraints");
    status = ReadConstraints(assembly, &component, &placement);
    if (status == PRO_TK_NO_ERROR) {
        *constraints = placement.constraints;
        *count = placement.count;
        placement.constraints = NULL;
    }
    FreePlacement(&placement);
    return status;
}

void BridgeAssemblyConstraintsFree(BridgeAssemblyConstraint **constraints)
{
    if (constraints != NULL) {
        free(*constraints);
        *constraints = NULL;
    }
}

static ProError ResolveReference(ProMdl model, const BridgeAssemblyReference *reference,
                                  ProModelitem *item, ProSrftype *surface_type)
{
    ProFeature feature;
    ProFeatStatus feature_status;
    ProFeattype feature_type;
    ProSurface surface;
    ProError status;

    if (!reference->valid || reference->id <= 0 ||
        (reference->type != PRO_SURFACE && reference->type != PRO_AXIS && reference->type != PRO_CSYS) ||
        (reference->side != PRO_DATUM_SIDE_NONE && reference->side != PRO_DATUM_SIDE_YELLOW &&
         reference->side != PRO_DATUM_SIDE_RED)) return PRO_TK_BAD_INPUTS;
    status = ProModelitemInit(model, reference->id, reference->type, item);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProGeomitemFeatureGet(item, &feature);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureStatusGet(&feature, &feature_status);
    if (status != PRO_TK_NO_ERROR) return status;
    if (feature_status != PRO_FEAT_ACTIVE) return PRO_TK_BAD_CONTEXT;
    if (reference->type == PRO_SURFACE) {
        status = ProGeomitemToSurface(item, &surface);
        if (status != PRO_TK_NO_ERROR) return status;
        status = ProSurfaceTypeGet(surface, surface_type);
        if (status != PRO_TK_NO_ERROR) return status;
    }
    if (!reference->datum_plane && reference->side == PRO_DATUM_SIDE_NONE) return PRO_TK_NO_ERROR;
    if (reference->type != PRO_SURFACE || *surface_type != PRO_SRF_PLANE) return PRO_TK_INVALID_TYPE;
    status = ProFeatureTypeGet(&feature, &feature_type);
    if (status != PRO_TK_NO_ERROR) return status;
    return feature_type == PRO_FEAT_DATUM ? PRO_TK_NO_ERROR : PRO_TK_INVALID_TYPE;
}

static int RevolvedSurface(ProSrftype type)
{
    return type == PRO_SRF_CYL || type == PRO_SRF_CONE || type == PRO_SRF_TORUS;
}

static int ConstraintGeometryValid(const BridgeAssemblyConstraint *constraint,
                                    ProSrftype assembly_surface, ProSrftype component_surface)
{
    ProType assembly_type = constraint->assembly_reference.type;
    ProType component_type = constraint->component_reference.type;
    int planes = assembly_type == PRO_SURFACE && component_type == PRO_SURFACE &&
                 assembly_surface == PRO_SRF_PLANE && component_surface == PRO_SRF_PLANE;
    int revolved_surfaces = assembly_type == PRO_SURFACE && component_type == PRO_SURFACE &&
                            RevolvedSurface(assembly_surface) && RevolvedSurface(component_surface);

    switch (constraint->type) {
    case PRO_ASM_MATE:
        return planes || (revolved_surfaces && assembly_surface == component_surface);
    case PRO_ASM_MATE_OFF:
    case PRO_ASM_ALIGN_OFF:
    case PRO_ASM_ORIENT:
        return planes;
    case PRO_ASM_ALIGN:
        return planes || (assembly_type == PRO_AXIS && component_type == PRO_AXIS);
    case PRO_ASM_INSERT:
        return revolved_surfaces;
    case PRO_ASM_CSYS:
        return assembly_type == PRO_CSYS && component_type == PRO_CSYS;
    default:
        return 0;
    }
}

static ProError AllocateConstraint(ProAssembly assembly, ProMdl component_model, int component_id,
                                    const BridgeAssemblyConstraint *description,
                                    ProAsmcompconstraint *constraint,
                                    ProSelection *assembly_selection, ProSelection *component_selection)
{
    ProAsmcomppath assembly_path;
    ProMdl reference_model = NULL;
    ProModelitem assembly_item, component_item;
    ProSrftype assembly_surface = (ProSrftype)0, component_surface = (ProSrftype)0;
    ProError status;

    BridgeSetStage("validate_assembly_constraint_references");
    if (description->component_reference.path.length != 0 ||
        (description->assembly_reference.path.length > 0 && description->assembly_reference.path.ids[0] == component_id) ||
        description->attributes != PRO_ASM_CONSTR_ATTR_NONE ||
        description->offset_valid != (HasLengthOffset(description->type) ? PRO_B_TRUE : PRO_B_FALSE) ||
        (description->offset_valid && (!_finite(description->offset) || fabs(description->offset) > 100000.0)))
        return PRO_TK_BAD_INPUTS;
    status = BridgeAssemblyResolvePath(assembly, &description->assembly_reference.path, &assembly_path, &reference_model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("resolve_assembly_side_constraint_geometry");
    status = ResolveReference(reference_model, &description->assembly_reference, &assembly_item, &assembly_surface);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("resolve_component_side_constraint_geometry");
    status = ResolveReference(component_model, &description->component_reference, &component_item, &component_surface);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("validate_constraint_geometry_types");
    if (!ConstraintGeometryValid(description, assembly_surface, component_surface)) return PRO_TK_INVALID_TYPE;
    BridgeSetStage("allocate_native_component_constraint");
    status = ProSelectionAlloc(&assembly_path, &assembly_item, assembly_selection);
    if (status == PRO_TK_NO_ERROR) status = ProSelectionAlloc(NULL, &component_item, component_selection);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcompconstraintAlloc(constraint);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcompconstraintTypeSet(*constraint, description->type);
    if (status == PRO_TK_NO_ERROR)
        status = ProAsmcompconstraintAsmreferenceSet(*constraint, *assembly_selection, description->assembly_reference.side);
    if (status == PRO_TK_NO_ERROR)
        status = ProAsmcompconstraintCompreferenceSet(*constraint, *component_selection, description->component_reference.side);
    if (status == PRO_TK_NO_ERROR && description->offset_valid)
        status = ProAsmcompconstraintOffsetSet(*constraint, description->offset);
    return status;
}

static ProError ReadPlacement(ProAssembly assembly, ProAsmcomp *component, ConstraintPlacement *placement)
{
    ProAsmcomppath path;
    ProIdTable ids = {0};
    ProError status;

    ids[0] = component->id;
    status = ProAsmcompPositionGet(component, placement->initial);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcompIsPlaced(component, &placement->placed);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcompIsFrozen(component, &placement->frozen);
    if (status == PRO_TK_NO_ERROR && placement->placed) {
        status = ProAsmcomppathInit((ProSolid)assembly, ids, 1, &path);
        if (status == PRO_TK_NO_ERROR) status = ProAsmcomppathTrfGet(&path, PRO_B_TRUE, placement->actual);
    }
    if (status == PRO_TK_NO_ERROR) status = ReadConstraints(assembly, component, placement);
    return status;
}

static int SameNumber(double first, double second)
{
    return _finite(first) && _finite(second) && fabs(first - second) <= 1e-7 * (1.0 + fabs(first));
}

static int SameMatrix(const ProMatrix first, const ProMatrix second)
{
    int row, column;
    for (row = 0; row < 4; ++row) {
        for (column = 0; column < 4; ++column) {
            if (!SameNumber(first[row][column], second[row][column])) return 0;
        }
    }
    return 1;
}

static int SameReferenceIdentity(const BridgeAssemblyReference *first, const BridgeAssemblyReference *second)
{
    return first->id == second->id && first->type == second->type && first->path.length == second->path.length &&
           !memcmp(first->path.ids, second->path.ids, (size_t)first->path.length * sizeof(first->path.ids[0]));
}

static int SameReference(const BridgeAssemblyReference *first, const BridgeAssemblyReference *second)
{
    return first->valid == second->valid && (!first->valid ||
           (first->side == second->side && first->datum_plane == second->datum_plane &&
            SameReferenceIdentity(first, second)));
}

static int ReferenceMatchesRequest(const BridgeAssemblyReference *actual, const BridgeAssemblyReference *expected)
{
    return actual->valid && SameReferenceIdentity(actual, expected) &&
           (!expected->datum_plane || actual->datum_plane) &&
           (expected->side == PRO_DATUM_SIDE_NONE || actual->side == expected->side);
}

static int SameConstraint(const BridgeAssemblyConstraint *first, const BridgeAssemblyConstraint *second)
{
    return first->type == second->type && first->attributes == second->attributes &&
           first->offset_valid == second->offset_valid && (!first->offset_valid || SameNumber(first->offset, second->offset)) &&
           SameReference(&first->assembly_reference, &second->assembly_reference) &&
           SameReference(&first->component_reference, &second->component_reference);
}

static int PlacementMatches(ProAssembly assembly, ProAsmcomp *component, const ConstraintPlacement *previous)
{
    ConstraintPlacement current = {0};
    int matches, index;

    matches = ReadPlacement(assembly, component, &current) == PRO_TK_NO_ERROR &&
              current.placed == previous->placed && current.frozen == previous->frozen &&
              current.count == previous->count && SameMatrix(previous->initial, current.initial) &&
              (!previous->placed || SameMatrix(previous->actual, current.actual));
    for (index = 0; matches && index < previous->count; ++index)
        matches = SameConstraint(&previous->constraints[index], &current.constraints[index]);
    FreePlacement(&current);
    return matches;
}

static ProError RegenerateAssembly(ProAssembly assembly)
{
    ProSolidRegenerationStatus regeneration_status;
    ProError status;

    status = ProSolidRegenerate((ProSolid)assembly, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL);
    if (status == PRO_TK_REGEN_AGAIN)
        status = ProSolidRegenerate((ProSolid)assembly, PRO_REGEN_NO_RESOLVE_MODE | PRO_REGEN_UNDO_IF_FAIL);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_UNATTACHED_FEATS) return status;
    status = ProSolidRegenerationstatusGet((ProSolid)assembly, &regeneration_status);
    if (status != PRO_TK_NO_ERROR) return status;
    return regeneration_status == PRO_SOLID_FAILED_REGENERATION || regeneration_status == PRO_SOLID_CONNECT_FAILED ?
           PRO_TK_GENERAL_ERROR : PRO_TK_NO_ERROR;
}

static ProError SetNativeConstraints(ProAssembly assembly, ProAsmcomp *component,
                                     ProAsmcompconstraint *native_constraints,
                                     const BridgeAssemblyConstraint *constraints, int count)
{
    ProAsmcomppath owner_path;
    ProError status;
    int index;

    for (index = 0; index < count; ++index) {
        if (constraints[index].assembly_reference.path.length > 0) {
            status = ProAsmcomppathInit((ProSolid)assembly, NULL, 0, &owner_path);
            if (status != PRO_TK_NO_ERROR) return status;
            return ProAsmcompConstraintsSet(&owner_path, component, native_constraints);
        }
    }
    return ProAsmcompConstraintsSet(NULL, component, native_constraints);
}

static int RestorePlacement(ProAssembly assembly, ProAsmcomp *component, ConstraintPlacement *previous)
{
    ProError status;

    if (PlacementMatches(assembly, component, previous)) return 1;
    status = ProAsmcompAllConstrRemove(component);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return 0;
    status = ProAsmcompPositionSet(NULL, component, previous->initial);
    if (status != PRO_TK_NO_ERROR) return 0;
    status = ProAsmcompSetPlaced(component, previous->placed);
    if (status != PRO_TK_NO_ERROR) return 0;
    if (previous->count > 0) {
        status = ProAsmcompRegenerate(component, PRO_B_FALSE);
        if (status != PRO_TK_NO_ERROR) return 0;
        status = SetNativeConstraints(assembly, component, previous->native_constraints,
                                      previous->constraints, previous->count);
    }
    return status == PRO_TK_NO_ERROR && RegenerateAssembly(assembly) == PRO_TK_NO_ERROR &&
           PlacementMatches(assembly, component, previous);
}

static ProError VerifyConstraints(ProAssembly assembly, ProAsmcomp *component,
                                  const BridgeAssemblyConstraint *expected, int count)
{
    ConstraintPlacement actual = {0};
    ProFeatStatus feature_status;
    ProError status;
    int index;

    status = ProFeatureStatusGet(component, &feature_status);
    if (status != PRO_TK_NO_ERROR) return status;
    if (feature_status != PRO_FEAT_ACTIVE) return PRO_TK_GENERAL_ERROR;
    status = ReadPlacement(assembly, component, &actual);
    if (status == PRO_TK_NO_ERROR) {
        if (!actual.placed || actual.frozen || actual.count != count) status = PRO_TK_GENERAL_ERROR;
        for (index = 0; index < count && status == PRO_TK_NO_ERROR; ++index) {
            const BridgeAssemblyConstraint *item = &actual.constraints[index];
            if (item->type != expected[index].type || (item->attributes & (PRO_ASM_CONSTR_ATTR_IGNORE | PRO_ASM_CONSTR_ATTR_INACTIVE)) ||
                !ReferenceMatchesRequest(&item->assembly_reference, &expected[index].assembly_reference) ||
                !ReferenceMatchesRequest(&item->component_reference, &expected[index].component_reference) ||
                item->offset_valid != expected[index].offset_valid ||
                (item->offset_valid && !SameNumber(expected[index].offset, item->offset))) status = PRO_TK_GENERAL_ERROR;
        }
    }
    FreePlacement(&actual);
    return status;
}

static void RefreshAssembly(ProAssembly assembly)
{
    int window;

    if (ProMdlWindowGet((ProMdl)assembly, &window) == PRO_TK_NO_ERROR) {
        ProWindowRepaint(window);
        ProTreetoolRefresh((ProMdl)assembly);
    }
}

ProError BridgeAssemblySetConstraints(ProAssembly assembly, int component_id,
                                     const BridgeAssemblyConstraint *constraints, int count)
{
    ProAsmcomp component;
    ProMdl component_model = NULL;
    ProFeatStatus feature_status;
    ProAsmcompconstraint *native_constraints = NULL;
    ProSelection assembly_selections[BRIDGE_MAX_CONSTRAINTS] = {0};
    ProSelection component_selections[BRIDGE_MAX_CONSTRAINTS] = {0};
    ConstraintPlacement previous = {0};
    ProError status;
    int index;

    if (constraints == NULL || count < 1 || count > BRIDGE_MAX_CONSTRAINTS) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("find_active_component_for_constraint_edit");
    status = FindComponent(assembly, component_id, &component);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProFeatureStatusGet(&component, &feature_status);
    if (status != PRO_TK_NO_ERROR) return status;
    if (feature_status != PRO_FEAT_ACTIVE) return PRO_TK_BAD_CONTEXT;
    status = ProAsmcompMdlGet(&component, &component_model);
    if (status != PRO_TK_NO_ERROR) return status;
    BridgeSetStage("snapshot_existing_component_placement");
    status = ReadPlacement(assembly, &component, &previous);
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    if (previous.frozen) {
        BridgeSetStage("component_is_frozen");
        status = PRO_TK_BAD_CONTEXT;
        goto cleanup;
    }
    status = ProArrayAlloc(0, sizeof(*native_constraints), 1, (ProArray *)&native_constraints);
    if (status != PRO_TK_NO_ERROR) goto cleanup;
    for (index = 0; index < count; ++index) {
        ProAsmcompconstraint native = NULL;

        status = AllocateConstraint(assembly, component_model, component_id, &constraints[index], &native,
                                    &assembly_selections[index], &component_selections[index]);
        if (status == PRO_TK_NO_ERROR) status = ProArrayObjectAdd((ProArray *)&native_constraints, -1, 1, &native);
        if (status != PRO_TK_NO_ERROR) {
            if (native != NULL) ProAsmcompconstraintFree(native);
            goto cleanup;
        }
    }
    BridgeSetStage("solve_native_component_constraints");
    status = SetNativeConstraints(assembly, &component, native_constraints, constraints, count);
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage("regenerate_assembly_without_resolve_ui");
        status = RegenerateAssembly(assembly);
    }
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage("verify_regenerated_component_constraints");
        status = VerifyConstraints(assembly, &component, constraints, count);
    }
    if (status != PRO_TK_NO_ERROR && !RestorePlacement(assembly, &component, &previous))
        BridgeSetStage("assembly_constraint_rollback_failed");
    RefreshAssembly(assembly);

cleanup:
    if (native_constraints != NULL) ProAsmcompconstraintArrayFree(native_constraints);
    for (index = 0; index < count; ++index) {
        if (assembly_selections[index] != NULL) ProSelectionFree(&assembly_selections[index]);
        if (component_selections[index] != NULL) ProSelectionFree(&component_selections[index]);
    }
    FreePlacement(&previous);
    return status;
}
