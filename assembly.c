#define WIN32_LEAN_AND_MEAN
#include <float.h>
#include <math.h>
#include <string.h>
#include <ProAsmcomp.h>
#include <ProAsmcomppath.h>
#include <ProCsys.h>
#include <ProFeatType.h>
#include <ProGeomitem.h>
#include <ProModelitem.h>
#include <ProFeature.h>
#include <ProSolid.h>
#include <ProArray.h>
#include "bridge.h"

static int finite_vector(const double *values, int count)
{
    int index;
    if (values == NULL) return 0;
    for (index = 0; index < count; ++index) {
        if (!_finite(values[index])) return 0;
    }
    return 1;
}

static void identity_matrix(ProMatrix matrix)
{
    int row, column;
    for (row = 0; row < 4; ++row) {
        for (column = 0; column < 4; ++column) matrix[row][column] = row == column ? 1.0 : 0.0;
    }
}

/* Creo stores basis vectors in the first three rows and translation in row four. */
static void placement_matrix(const double *translation_mm, const double *rotation_deg,
                             ProMatrix matrix)
{
    const double pi = 3.1415926535897932384626433832795;
    const double rx = rotation_deg[0] * pi / 180.0;
    const double ry = rotation_deg[1] * pi / 180.0;
    const double rz = rotation_deg[2] * pi / 180.0;
    const double cx = cos(rx), sx = sin(rx);
    const double cy = cos(ry), sy = sin(ry);
    const double cz = cos(rz), sz = sin(rz);

    matrix[0][0] = cz * cy;
    matrix[1][0] = cz * sy * sx - sz * cx;
    matrix[2][0] = cz * sy * cx + sz * sx;
    matrix[0][1] = sz * cy;
    matrix[1][1] = sz * sy * sx + cz * cx;
    matrix[2][1] = sz * sy * cx - cz * sx;
    matrix[0][2] = -sy;
    matrix[1][2] = cy * sx;
    matrix[2][2] = cy * cx;
    matrix[0][3] = 0.0;
    matrix[1][3] = 0.0;
    matrix[2][3] = 0.0;
    matrix[3][0] = translation_mm[0];
    matrix[3][1] = translation_mm[1];
    matrix[3][2] = translation_mm[2];
    matrix[3][3] = 1.0;
}

struct CsysSearch {
    ProSolid solid;
    ProGeomitem item;
    int found;
};

static ProError FindDefaultCsys(ProCsys csys, ProError status, ProAppData data)
{
    struct CsysSearch *search = (struct CsysSearch *)data;
    ProGeomitem item;
    ProName name = L"";
    if (status != PRO_TK_NO_ERROR) return status;
    if (search->found || ProCsysToGeomitem(search->solid, csys, &item) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    if (ProModelitemNameGet((ProModelitem *)&item, name) != PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    if (!_wcsicmp(name, L"PRT_CSYS_DEF") || !_wcsicmp(name, L"ASM_DEF_CSYS") ||
        !_wcsicmp(name, L"ASM_CSYS_DEF")) {
        search->item = item;
        search->found = 1;
    }
    return PRO_TK_NO_ERROR;
}

static ProError FindDefaultCsysItem(ProSolid solid, ProGeomitem *item)
{
    struct CsysSearch search = {0};
    ProError status;
    ProName names[] = { L"PRT_CSYS_DEF", L"ASM_DEF_CSYS", L"ASM_CSYS_DEF" };
    int index;
    if (solid == NULL || item == NULL) return PRO_TK_BAD_INPUTS;
    for (index = 0; index < (int)(sizeof(names) / sizeof(names[0])); ++index) {
        status = ProModelitemByNameInit((ProMdl)solid, PRO_CSYS, names[index], item);
        if (status == PRO_TK_NO_ERROR) return PRO_TK_NO_ERROR;
    }
    search.solid = solid;
    status = ProSolidCsysVisit(solid, FindDefaultCsys, NULL, &search);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    return search.found ? PRO_TK_NO_ERROR : PRO_TK_E_NOT_FOUND;
}

static ProError FixComponent(ProAssembly assembly, ProSolid component, ProFeature *feature)
{
    ProGeomitem assembly_csys, component_csys;
    ProSelection assembly_selection = NULL, component_selection = NULL;
    ProAsmcompconstraint constraint = NULL;
    ProAsmcompconstraint *constraints = NULL;
    ProAsmcomppath path;
    ProError status;

    BridgeSetStage("find_default_coordinate_systems_for_fixed_component");
    status = FindDefaultCsysItem((ProSolid)assembly, &assembly_csys);
    if (status != PRO_TK_NO_ERROR) return status;
    status = FindDefaultCsysItem(component, &component_csys);
    if (status != PRO_TK_NO_ERROR) return status;

    status = ProAsmcomppathInit((ProSolid)assembly, NULL, 0, &path);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSelectionAlloc(&path, &assembly_csys, &assembly_selection);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProSelectionAlloc(NULL, &component_csys, &component_selection);
    if (status != PRO_TK_NO_ERROR) {
        ProSelectionFree(&assembly_selection);
        return status;
    }
    status = ProAsmcompconstraintAlloc(&constraint);
    if (status == PRO_TK_NO_ERROR) status = ProAsmcompconstraintTypeSet(constraint, PRO_ASM_FIX);
    if (status == PRO_TK_NO_ERROR)
        status = ProAsmcompconstraintCompreferenceSet(constraint, component_selection, PRO_DATUM_SIDE_NONE);
    if (status == PRO_TK_NO_ERROR)
        status = ProAsmcompconstraintAsmreferenceSet(constraint, assembly_selection, PRO_DATUM_SIDE_NONE);
    if (status == PRO_TK_NO_ERROR)
        status = ProArrayAlloc(0, sizeof(*constraints), 1, (ProArray *)&constraints);
    if (status == PRO_TK_NO_ERROR) {
        status = ProArrayObjectAdd((ProArray *)&constraints, -1, 1, &constraint);
        BridgeSetStage("set_fixed_component_constraint");
        if (status == PRO_TK_NO_ERROR)
            status = ProAsmcompConstraintsSet(NULL, (ProAsmcomp *)feature, constraints);
        constraint = NULL;
    }
    if (constraint != NULL) ProAsmcompconstraintFree(constraint);
    if (constraints != NULL) ProAsmcompconstraintArrayFree(constraints);
    if (component_selection != NULL) ProSelectionFree(&component_selection);
    if (assembly_selection != NULL) ProSelectionFree(&assembly_selection);
    if (status == PRO_TK_NO_ERROR) {
        BridgeSetStage("regenerate_fixed_component");
        status = ProAsmcompRegenerate((ProAsmcomp *)feature, PRO_B_FALSE);
    }
    return status;
}

ProError BridgeAssemblyAddComponent(ProAssembly assembly, ProSolid component,
                                    const double *translation_mm, const double *rotation_deg,
                                    int fixed, ProFeature *feature)
{
    ProMatrix matrix;
    ProError status;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};

    if (assembly == NULL || component == NULL || feature == NULL ||
        !finite_vector(translation_mm, 3) || !finite_vector(rotation_deg, 3) ||
        (fixed != 0 && fixed != 1)) return PRO_TK_BAD_INPUTS;
    identity_matrix(matrix);
    placement_matrix(translation_mm, rotation_deg, matrix);
    BridgeSetStage("assemble_native_component");
    status = ProAsmcompAssemble(assembly, component, matrix, (ProAsmcomp *)feature);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!fixed) return PRO_TK_NO_ERROR;

    status = FixComponent(assembly, component, feature);
    if (status == PRO_TK_NO_ERROR) return status;
    ProFeatureDelete((ProSolid)assembly, &feature->id, 1, delete_options, 1);
    return status;
}

ProError BridgeAssemblyResolvePath(ProAssembly assembly, const BridgeComponentPath *path,
                                   ProAsmcomppath *native_path, ProMdl *model)
{
    ProMdl current = (ProMdl)assembly;
    ProMdlType model_type;
    ProFeature feature;
    ProFeatStatus feature_status;
    ProFeattype feature_type;
    ProIdTable ids;
    ProError status;
    int index;

    BridgeSetStage("resolve_assembly_component_path");
    if (assembly == NULL || path == NULL || native_path == NULL || model == NULL ||
        path->length < 0 || path->length > PRO_MAX_ASSEM_LEVEL)
        return PRO_TK_BAD_INPUTS;
    for (index = 0; index < path->length; ++index) {
        if (path->ids[index] <= 0) return PRO_TK_BAD_INPUTS;
        status = ProMdlTypeGet(current, &model_type);
        if (status != PRO_TK_NO_ERROR) return status;
        if (model_type != PRO_MDL_ASSEMBLY) return PRO_TK_BAD_CONTEXT;
        status = ProFeatureInit((ProSolid)current, path->ids[index], &feature);
        if (status != PRO_TK_NO_ERROR) return status;
        status = ProFeatureTypeGet(&feature, &feature_type);
        if (status != PRO_TK_NO_ERROR) return status;
        if (feature_type != PRO_FEAT_COMPONENT) return PRO_TK_INVALID_TYPE;
        status = ProFeatureStatusGet(&feature, &feature_status);
        if (status != PRO_TK_NO_ERROR) return status;
        if (feature_status != PRO_FEAT_ACTIVE) return PRO_TK_BAD_CONTEXT;
        status = ProAsmcompMdlGet((ProAsmcomp *)&feature, &current);
        if (status != PRO_TK_NO_ERROR) return status;
        ids[index] = path->ids[index];
    }
    status = ProMdlTypeGet(current, &model_type);
    if (status != PRO_TK_NO_ERROR) return status;
    if (model_type != PRO_MDL_PART && model_type != PRO_MDL_ASSEMBLY) return PRO_TK_INVALID_TYPE;
    status = ProAsmcomppathInit((ProSolid)assembly, path->length ? ids : NULL, path->length, native_path);
    if (status != PRO_TK_NO_ERROR) return status;
    *model = current;
    return PRO_TK_NO_ERROR;
}
