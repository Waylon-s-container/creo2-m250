#include <float.h>
#include <math.h>
#include <wchar.h>
#include <ProMdlUnits.h>
#include <ProPart.h>
#include "bridge.h"
#include "spatial_properties.h"

static int Positive(double value)
{
    return _finite(value) && value > 0.0;
}

static int FiniteVector(const double *value)
{
    return _finite(value[0]) && _finite(value[1]) && _finite(value[2]);
}

static void TransformPoint(const double *local, const ProMatrix to_root, double *root)
{
    int axis;
    for (axis = 0; axis < 3; ++axis)
        root[axis] = local[0] * to_root[0][axis] + local[1] * to_root[1][axis] +
                     local[2] * to_root[2][axis] + to_root[3][axis];
}

static void ReplyBounds(const char *key, const Pro3dPnt bounds[2])
{
    ReplyAdd(",\"%s\":{\"min\":", key);
    ReplyVector(bounds[0]);
    ReplyAdd(",\"max\":");
    ReplyVector(bounds[1]);
    ReplyAdd("}");
}

ProError BridgeComputeBounds(ProSolid solid, const ProMatrix to_root, Pro3dPnt local[2], Pro3dPnt root[2])
{
    Pro3dPnt corner, transformed;
    int index, axis;
    ProError status;
    if (!solid || !to_root || !local || !root) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("read_solid_regeneration_outline");
    status = ProSolidOutlineGet(solid, local);
    if (status != PRO_TK_NO_ERROR) return status;
    if (!FiniteVector(local[0]) || !FiniteVector(local[1])) return PRO_TK_INVALID_MATRIX;
    for (axis = 0; axis < 3; ++axis) {
        if (local[0][axis] > local[1][axis]) return PRO_TK_NOT_VALID;
        root[0][axis] = DBL_MAX;
        root[1][axis] = -DBL_MAX;
    }
    for (index = 0; index < 8; ++index) {
        for (axis = 0; axis < 3; ++axis) corner[axis] = local[(index >> axis) & 1][axis];
        TransformPoint(corner, to_root, transformed);
        if (!FiniteVector(transformed)) return PRO_TK_INVALID_MATRIX;
        for (axis = 0; axis < 3; ++axis) {
            if (transformed[axis] < root[0][axis]) root[0][axis] = transformed[axis];
            if (transformed[axis] > root[1][axis]) root[1][axis] = transformed[axis];
        }
    }
    return PRO_TK_NO_ERROR;
}

ProError BridgeReadBounds(ProSolid solid, const ProMatrix to_root)
{
    Pro3dPnt local[2], root[2], size;
    int axis;
    ProError status = BridgeComputeBounds(solid, to_root, local, root);
    if (status != PRO_TK_NO_ERROR) return status;
    for (axis = 0; axis < 3; ++axis) size[axis] = root[1][axis] - root[0][axis];
    if (!FiniteVector(size)) return PRO_TK_INVALID_MATRIX;
    ReplyAdd(",\"bounds_method\":\"transformed_local_outline_corners\"");
    ReplyBounds("local_bounds_mm", local);
    ReplyBounds("bounds_mm", root);
    ReplyAdd(",\"size_mm\":");
    ReplyVector(size);
    return PRO_TK_NO_ERROR;
}

static ProError UnitScale(ProUnitsystem *system, ProUnitType type, ProName target_name, double *scale)
{
    ProUnititem native, target;
    ProUnitConversion conversion = {0};
    ProError result = ProUnitsystemUnitGet(system, type, &native);
    if (result != PRO_TK_NO_ERROR) return result;
    if (!wcscmp(native.name, target_name)) {
        *scale = 1.0;
        return PRO_TK_NO_ERROR;
    }
    result = ProUnitInit(system->owner, target_name, &target);
    if (result == PRO_TK_NO_ERROR) result = ProUnitConversionCalculate(&native, &target, &conversion);
    if (result != PRO_TK_NO_ERROR) return result;
    if (!Positive(conversion.scale) || conversion.offset != 0) return PRO_TK_NOT_VALID;
    *scale = conversion.scale;
    return PRO_TK_NO_ERROR;
}

static ProError MassScaleToKg(ProMdl model, double *scale)
{
    ProUnitsystem system;
    ProUnitsystemType type;
    ProName kg = L"kg", newton = L"N", second = L"sec";
    double force, time;
    ProError status = ProMdlPrincipalunitsystemGet(model, &system);
    if (status != PRO_TK_NO_ERROR) return status;
    status = ProUnitsystemTypeGet(&system, &type);
    if (status != PRO_TK_NO_ERROR) return status;
    if (type == PRO_UNITSYSTEM_MLT) return UnitScale(&system, PRO_UNITTYPE_MASS, kg, scale);
    if (type != PRO_UNITSYSTEM_FLT) return PRO_TK_INVALID_TYPE;
    status = UnitScale(&system, PRO_UNITTYPE_FORCE, newton, &force);
    if (status != PRO_TK_NO_ERROR) return status;
    status = UnitScale(&system, PRO_UNITTYPE_TIME, second, &time);
    if (status != PRO_TK_NO_ERROR) return status;
    *scale = force * time * time / 0.001;
    return Positive(*scale) ? PRO_TK_NO_ERROR : PRO_TK_NOT_VALID;
}

static void ReplyTensor(const char *name, const double matrix[3][3])
{
    int row;
    ReplyAdd(",\"%s\":", name);
    if (!FiniteVector(matrix[0]) || !FiniteVector(matrix[1]) || !FiniteVector(matrix[2])) {
        ReplyAdd("null");
        return;
    }
    ReplyAdd("[");
    for (row = 0; row < 3; ++row) {
        if (row) ReplyAdd(",");
        ReplyVector(matrix[row]);
    }
    ReplyAdd("]");
}

static void ReplyInertia(const ProMassProperty *properties, const ProMatrix to_root,
                         const double *center, double scale)
{
    double cg[3][3] = {0}, origin[3][3], axes[3][3] = {0}, moments[3];
    double mass = properties->mass * scale;
    int row, column, first, second;
    for (row = 0; row < 3; ++row) {
        moments[row] = properties->principal_moments[row] * scale;
        for (column = 0; column < 3; ++column) {
            double shift = row == column ? 0.0 : -center[row] * center[column];
            for (first = 0; first < 3; ++first) {
                if (row == column && first != row) shift += center[first] * center[first];
                axes[row][column] += properties->principal_axes[first][row] * to_root[first][column];
                for (second = 0; second < 3; ++second)
                    cg[row][column] += to_root[first][row] * properties->cg_inertia_tensor[first][second] *
                                       to_root[second][column];
            }
            cg[row][column] *= scale;
            origin[row][column] = cg[row][column] + mass * shift;
        }
    }
    ReplyTensor("cg_inertia_kg_mm2", cg);
    ReplyTensor("origin_inertia_kg_mm2", origin);
    ReplyAdd(",\"principal_moments_kg_mm2\":");
    ReplyVector(moments);
    ReplyTensor("principal_axes", axes);
}

ProError BridgeReadMass(ProSolid solid, const ProMatrix to_root)
{
    ProMdlType type;
    ProMassProperty properties = {0};
    ProError result;
    double scale, mass, density, assigned_density = 0;
    Pro3dPnt center;
    const char *density_status = "assembly_unverified";
    int valid;
    if (!solid || !to_root) return PRO_TK_BAD_INPUTS;
    BridgeSetStage("convert_model_mass_units_to_kg");
    result = MassScaleToKg((ProMdl)solid, &scale);
    if (result != PRO_TK_NO_ERROR) return result;
    BridgeSetStage("read_native_mass_properties");
    result = ProMdlTypeGet((ProMdl)solid, &type);
    if (result == PRO_TK_NO_ERROR) result = ProSolidMassPropertyGet(solid, NULL, &properties);
    if (result != PRO_TK_NO_ERROR) return result;
    mass = properties.mass * scale;
    density = properties.density * scale;
    if (type == PRO_MDL_ASSEMBLY && Positive(properties.volume)) density = mass / properties.volume;
    valid = Positive(properties.volume) && Positive(mass) && Positive(density);
    if (!valid) density_status = "invalid";
    else if (type == PRO_MDL_PART) {
        result = ProPartDensityGet((ProPart)solid, &assigned_density);
        if (result == PRO_TK_E_NOT_FOUND) {
            density_status = "unassigned";
            valid = 0;
        } else if (result != PRO_TK_NO_ERROR) density_status = "unverified";
        else if (!Positive(assigned_density)) {
            density_status = "invalid";
            valid = 0;
        } else if (assigned_density == 1.0 || properties.density == 1.0) density_status = "possible_default";
        else density_status = "assigned";
    }
    ReplyAdd(",\"mass_scale_to_kg\":%.17g,\"density_status\":\"%s\",\"volume_mm3\":", scale, density_status);
    if (Positive(properties.volume)) ReplyAdd("%.17g", properties.volume);
    else ReplyAdd("null");
    if (type == PRO_MDL_ASSEMBLY || !valid || assigned_density == 1.0 || properties.density == 1.0 ||
        result != PRO_TK_NO_ERROR)
        ReplyAdd(",\"density_warning\":\"Verify material densities in Creo before using mass, center of gravity or inertia.\"");
    TransformPoint(properties.center_of_gravity, to_root, center);
    if (Positive(properties.volume) && FiniteVector(center)) {
        ReplyAdd(",\"local_centroid_mm\":");
        ReplyVector(properties.center_of_gravity);
        ReplyAdd(",\"centroid_mm\":");
        ReplyVector(center);
    } else ReplyAdd(",\"local_centroid_mm\":null,\"centroid_mm\":null");
    if (valid) {
        ReplyAdd(",\"mass_kg\":%.17g,\"density_kg_per_mm3\":%.17g", mass, density);
        ReplyInertia(&properties, to_root, center, scale);
    } else {
        ReplyAdd(",\"mass_kg\":null,\"density_kg_per_mm3\":null,\"cg_inertia_kg_mm2\":null,"
                 "\"origin_inertia_kg_mm2\":null,\"principal_moments_kg_mm2\":null,\"principal_axes\":null");
    }
    return PRO_TK_NO_ERROR;
}
