#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <ProArray.h>
#include <ProContour.h>
#include <ProDimension.h>
#include <ProEdge.h>
#include <ProElement.h>
#include <ProElempath.h>
#include <ProExtrude.h>
#include <ProFeatForm.h>
#include <ProFeatType.h>
#include <ProGeomitemdata.h>
#include <ProMdl.h>
#include <ProModelitem.h>
#include <ProReference.h>
#include <ProSecdim.h>
#include <ProSection.h>
#include <ProStdSection.h>
#include <ProUtil.h>

#include "bridge.h"

#define TRY(call) do { status = (call); if (status != PRO_TK_NO_ERROR) goto cleanup; } while (0)
#define SLOT_PI 3.14159265358979323846

typedef struct SlotFace {
    ProSolid solid;
    ProSurface surface;
    ProPlanedata plane;
    ProVector outward;
    ProGeomitem target;
    ProGeomitem orientation;
} SlotFace;

static double dot(const double *first, const double *second)
{
    return first[0] * second[0] + first[1] * second[1] + first[2] * second[2];
}

static ProError plane_data(ProGeomitem *item, ProPlanedata *plane)
{
    ProGeomitemdata *data = NULL;
    ProError status = ProGeomitemdataGet(item, &data);
    if (status == PRO_TK_NO_ERROR) {
        if (data == NULL || data->data.p_surface_data == NULL ||
            data->data.p_surface_data->type != PRO_SRF_PLANE) {
            status = PRO_TK_INVALID_TYPE;
        } else {
            *plane = data->data.p_surface_data->srf_shape.plane;
        }
    }
    if (data != NULL) ProGeomitemdataFree(&data);
    return status;
}

static ProError visit_edge(ProEdge edge, ProError status, ProAppData data)
{
    SlotFace *face = (SlotFace *)data;
    ProEnttype type;
    if (status != PRO_TK_NO_ERROR || face->orientation.owner != NULL) return status;
    status = ProEdgeTypeGet(edge, &type);
    if (status != PRO_TK_NO_ERROR || type != PRO_ENT_LINE) return status;
    return ProEdgeToGeomitem(face->solid, edge, &face->orientation);
}

static ProError visit_boundary(ProContour contour, ProError status, ProAppData data)
{
    SlotFace *face = (SlotFace *)data;
    ProContourTraversal traversal;
    if (status != PRO_TK_NO_ERROR || face->orientation.owner != NULL) return status;
    status = ProContourTraversalGet(contour, &traversal);
    if (status != PRO_TK_NO_ERROR || traversal != PRO_CONTOUR_TRAV_EXTERNAL) return status;
    return ProContourEdgeVisit(face->surface, contour, visit_edge, NULL, data);
}

static ProError visit_datum_plane(ProGeomitem *item, ProError status, ProAppData data)
{
    SlotFace *face = (SlotFace *)data;
    ProPlanedata plane;
    if (status != PRO_TK_NO_ERROR || face->orientation.owner != NULL) return status;
    if (plane_data(item, &plane) == PRO_TK_NO_ERROR && fabs(dot(plane.e3, face->outward)) < 1e-8) {
        face->orientation = *item;
    }
    return PRO_TK_NO_ERROR;
}

static ProError visit_datum(ProFeature *feature, ProError status, ProAppData data)
{
    SlotFace *face = (SlotFace *)data;
    ProFeattype type;
    ProFeatStatus active;
    if (status != PRO_TK_NO_ERROR || face->orientation.owner != NULL) return status;
    if (ProFeatureTypeGet(feature, &type) != PRO_TK_NO_ERROR || type != PRO_FEAT_DATUM ||
        ProFeatureStatusGet(feature, &active) != PRO_TK_NO_ERROR || active != PRO_FEAT_ACTIVE) {
        return PRO_TK_NO_ERROR;
    }
    status = ProFeatureGeomitemVisit(feature, PRO_SURFACE, visit_datum_plane, NULL, data);
    return status == PRO_TK_E_NOT_FOUND ? PRO_TK_NO_ERROR : status;
}

static ProError locate_face(SlotFace *face, int surface_id, double u, double v, ProPoint3d center)
{
    ProUvParam uv;
    ProUvStatus uv_status;
    ProError status;
    int axis;

    TRY(ProSurfaceInit((ProMdl)face->solid, surface_id, &face->surface));
    TRY(ProSurfaceToGeomitem(face->solid, face->surface, &face->target));
    TRY(plane_data(&face->target, &face->plane));
    for (axis = 0; axis < 3; ++axis) {
        center[axis] = face->plane.origin[axis] + u * face->plane.e1[axis] + v * face->plane.e2[axis];
    }
    TRY(ProSurfaceParamEval(face->solid, face->surface, center, uv));
    TRY(ProSurfaceUvpntVerify(face->solid, face->surface, uv, &uv_status));
    if (uv_status != PRO_UV_INSIDE) return PRO_TK_OUT_OF_RANGE;
    TRY(ProSurfaceXyzdataEval(face->surface, uv, center, NULL, NULL, face->outward));
    status = ProSurfaceContourVisit(face->surface, visit_boundary, NULL, face);
    if (status != PRO_TK_NO_ERROR && status != PRO_TK_E_NOT_FOUND) return status;
    if (face->orientation.owner == NULL) TRY(ProSolidFeatVisit(face->solid, visit_datum, NULL, face));
    if (face->orientation.owner == NULL) return PRO_TK_E_NOT_FOUND;

cleanup:
    return status;
}

static ProError add_element(ProElement parent, ProElemId id, ProElement *child)
{
    ProError status = ProElementAlloc(id, child);
    if (status == PRO_TK_NO_ERROR) {
        status = ProElemtreeElementAdd(parent, NULL, *child);
        if (status != PRO_TK_NO_ERROR) ProElementFree(child);
    }
    return status;
}

static ProError add_integer(ProElement parent, ProElemId id, int value)
{
    ProElement child;
    ProError status = add_element(parent, id, &child);
    if (status == PRO_TK_NO_ERROR) status = ProElementIntegerSet(child, value);
    return status;
}

static ProError add_reference(ProElement parent, ProElemId id, ProGeomitem *item)
{
    ProSelection selection = NULL;
    ProReference reference = NULL;
    ProElement child;
    ProError status;

    TRY(ProSelectionAlloc(NULL, item, &selection));
    TRY(ProSelectionToReference(selection, &reference));
    TRY(add_element(parent, id, &child));
    TRY(ProElementReferenceSet(child, reference));

cleanup:
    if (reference != NULL) ProReferenceFree(reference);
    if (selection != NULL) ProSelectionFree(&selection);
    return status;
}

static ProError find_element(ProElement tree, ProElemId *ids, int count, ProElement *element)
{
    ProElempath path = NULL;
    ProElempathItem items[3];
    ProError status;
    int index;

    for (index = 0; index < count; ++index) {
        items[index].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
        items[index].path_item.elem_id = ids[index];
    }
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, items, count));
    TRY(ProElemtreeElementGet(tree, path, element));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static ProError set_integer(ProElement tree, ProElemId id, int value)
{
    ProElement element;
    ProError status = find_element(tree, &id, 1, &element);
    if (status == PRO_TK_E_NOT_FOUND) return add_integer(tree, id, value);
    if (status == PRO_TK_NO_ERROR) status = ProElementIntegerSet(element, value);
    return status;
}

static ProError cut_tree(ProElement tree, SlotFace *face, double depth)
{
    ProElement section, setup, depth_tree, from, to, depth_value, draft;
    ProError status;

    TRY(add_integer(tree, PRO_E_FEATURE_FORM, PRO_EXTRUDE));
    TRY(add_integer(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_EXT_FEAT_TYPE_SOLID));
    TRY(add_integer(tree, PRO_E_REMOVE_MATERIAL, PRO_EXT_MATERIAL_REMOVE));
    TRY(add_integer(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_EXT_FEAT_FORM_NO_THIN));
    TRY(add_element(tree, PRO_E_STD_SECTION, &section));
    TRY(add_element(section, PRO_E_STD_SEC_SETUP_PLANE, &setup));
    TRY(add_reference(setup, PRO_E_STD_SEC_PLANE, &face->target));
    TRY(add_integer(setup, PRO_E_STD_SEC_PLANE_VIEW_DIR, PRO_SEC_VIEW_DIR_SIDE_ONE));
    TRY(add_integer(setup, PRO_E_STD_SEC_PLANE_ORIENT_DIR, PRO_SEC_ORIENT_DIR_UP));
    TRY(add_reference(setup, PRO_E_STD_SEC_PLANE_ORIENT_REF, &face->orientation));
    TRY(add_element(tree, PRO_E_STD_EXT_DEPTH, &depth_tree));
    TRY(add_element(depth_tree, PRO_E_EXT_DEPTH_FROM, &from));
    TRY(add_integer(from, PRO_E_EXT_DEPTH_FROM_TYPE, PRO_EXT_DEPTH_FROM_NONE));
    TRY(add_element(depth_tree, PRO_E_EXT_DEPTH_TO, &to));
    TRY(add_integer(to, PRO_E_EXT_DEPTH_TO_TYPE, depth > 0 ? PRO_EXT_DEPTH_TO_BLIND : PRO_EXT_DEPTH_TO_ALL));
    if (depth > 0) {
        TRY(add_element(to, PRO_E_EXT_DEPTH_TO_VALUE, &depth_value));
        TRY(ProElementDecimalsSet(depth_value, 8));
        TRY(ProElementDoubleSet(depth_value, depth));
    }
    TRY(add_element(tree, PRO_E_EXT_COMP_DRFT_ANG, &draft));
    TRY(add_integer(draft, PRO_E_EXT_DRFT_ANG, PRO_EXT_DRFT_ANG_NO_DRAFT));

cleanup:
    return status;
}

static int near_point(const double *first, const double *second, double tolerance)
{
    return fabs(first[0] - second[0]) <= tolerance && fabs(first[1] - second[1]) <= tolerance;
}

static ProError verify_profile(ProSection section, int *line_ids, int *arc_ids,
                               const Pro2dLinedef *lines, const Pro2dArcdef *arcs,
                               double tolerance)
{
    static char detail[256];
    Pro2dEntdef *entity;
    Pro2dLinedef *line;
    Pro2dArcdef *arc;
    ProSectionShape shape;
    ProError status;
    int index;

    BridgeSetStage("read the regenerated slot shape");
    TRY(ProSectionShapeGet(section, &shape));
    if (shape != PRO_SECSHAPE_1_CLOSED_LOOP) {
        sprintf_s(detail, sizeof(detail), "slot must have one closed loop (shape %d)", (int)shape);
        BridgeSetStage(detail);
        return PRO_TK_GENERAL_ERROR;
    }
    for (index = 0; index < 2; ++index) {
        BridgeSetStage("read the regenerated slot side");
        TRY(ProSectionEntityGet(section, line_ids[index], &entity));
        if (entity->type != PRO_2D_LINE) return PRO_TK_INVALID_TYPE;
        line = (Pro2dLinedef *)entity;
        if (!(near_point(line->end1, lines[index].end1, tolerance) &&
              near_point(line->end2, lines[index].end2, tolerance)) &&
            !(near_point(line->end2, lines[index].end1, tolerance) &&
              near_point(line->end1, lines[index].end2, tolerance))) {
            sprintf_s(detail, sizeof(detail),
                      "slot side %d moved: (%.9g, %.9g)-(%.9g, %.9g), expected (%.9g, %.9g)-(%.9g, %.9g)",
                      index + 1, line->end1[0], line->end1[1], line->end2[0], line->end2[1],
                      lines[index].end1[0], lines[index].end1[1], lines[index].end2[0], lines[index].end2[1]);
            BridgeSetStage(detail);
            return PRO_TK_GENERAL_ERROR;
        }

        BridgeSetStage("read the regenerated slot end");
        TRY(ProSectionEntityGet(section, arc_ids[index], &entity));
        if (entity->type != PRO_2D_ARC) return PRO_TK_INVALID_TYPE;
        arc = (Pro2dArcdef *)entity;
        if (!near_point(arc->center, arcs[index].center, tolerance) ||
            fabs(arc->radius - arcs[index].radius) > tolerance ||
            fabs(cos(arc->start_angle - arcs[index].start_angle) - 1.0) > 1e-8 ||
            fabs(cos(arc->end_angle - arcs[index].end_angle) - 1.0) > 1e-8) {
            sprintf_s(detail, sizeof(detail),
                      "slot end %d changed: center (%.9g, %.9g), R %.9g, angles %.9g, %.9g; expected (%.9g, %.9g), R %.9g, %.9g, %.9g",
                      index + 1, arc->center[0], arc->center[1], arc->radius, arc->start_angle, arc->end_angle,
                      arcs[index].center[0], arcs[index].center[1], arcs[index].radius,
                      arcs[index].start_angle, arcs[index].end_angle);
            BridgeSetStage(detail);
            return PRO_TK_GENERAL_ERROR;
        }
    }

cleanup:
    return status;
}

static ProError constrain_pair(ProSection section, int first, ProSectionPointType first_point,
                               int second, ProSectionPointType second_point, Pro2dPnt contact,
                               ProConstraintType type)
{
    ProSelection *selections = NULL;
    ProError status;
    int constraint_id;

    TRY(ProArrayAlloc(2, sizeof(*selections), 1, (ProArray *)&selections));
    selections[0] = selections[1] = NULL;
    TRY(ProSectionEntityGetSelected(section, first, first_point, contact, PRO_VALUE_UNUSED, &selections[0]));
    TRY(ProSectionEntityGetSelected(section, second, second_point, contact, PRO_VALUE_UNUSED, &selections[1]));
    status = ProSectionConstraintCreate(section, selections, 2, type, &constraint_id);
    if (status == PRO_TK_E_FOUND) status = PRO_TK_NO_ERROR;

cleanup:
    if (selections != NULL) {
        if (selections[0] != NULL) ProSelectionFree(&selections[0]);
        if (selections[1] != NULL) ProSelectionFree(&selections[1]);
        ProArrayFree((ProArray *)&selections);
    }
    return status;
}

static ProError build_profile(ProSection section, const double *center, const double *direction,
                              double length, double width, int *run_id, int *width_id)
{
    ProName precision_options[] = {L"default_dec_places", L"default_ang_dec_places"};
    ProLine saved_precision[_countof(precision_options)];
    ProPath precise = L"8";
    size_t precision_count = 0;
    Pro2dLinedef lines[2] = {{0}};
    Pro2dArcdef arcs[2] = {{0}};
    Pro2dPnt label, perpendicular;
    ProSectionPointType whole = PRO_ENT_WHOLE;
    ProWSecerror errors = NULL;
    ProError status, restore;
    int line_ids[2], arc_ids[2], axis, end;
    double radius = width / 2.0;
    double run = length - width;
    double start = atan2(direction[1], direction[0]) - SLOT_PI / 2.0;

    if (start < 0) start += 2.0 * SLOT_PI;
    perpendicular[0] = -direction[1];
    perpendicular[1] = direction[0];
    BridgeSetStage("use precise dimensions while solving the slot sketch");
    for (; precision_count < _countof(precision_options); ++precision_count) {
        TRY(ProConfigoptGet(precision_options[precision_count], saved_precision[precision_count]));
        TRY(ProConfigoptSet(precision_options[precision_count], precise));
    }
    BridgeSetStage("set slot sketch tolerance");
    TRY(ProSectionEpsilonSet(section, 1e-9));
    BridgeSetStage("enable Intent Manager for native slot constraints");
    TRY(ProSectionIntentManagerModeSet(section, PRO_B_TRUE));
    BridgeSetStage("add semicircular slot ends");
    for (end = 0; end < 2; ++end) {
        arcs[end].type = PRO_2D_ARC;
        arcs[end].radius = radius;
        arcs[end].start_angle = fmod(start + end * SLOT_PI, 2.0 * SLOT_PI);
        arcs[end].end_angle = fmod(arcs[end].start_angle + SLOT_PI, 2.0 * SLOT_PI);
        for (axis = 0; axis < 2; ++axis) {
            arcs[end].center[axis] = center[axis] + (end == 0 ? run : -run) * direction[axis] / 2.0;
        }
        TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&arcs[end], &arc_ids[end]));
    }
    BridgeSetStage("add straight slot sides");
    for (end = 0; end < 2; ++end) {
        lines[end].type = PRO_2D_LINE;
        for (axis = 0; axis < 2; ++axis) {
            double offset = (end == 0 ? radius : -radius) * perpendicular[axis];
            lines[end].end1[axis] = arcs[end].center[axis] + offset;
            lines[end].end2[axis] = arcs[1 - end].center[axis] + offset;
        }
        TRY(ProSectionEntityAdd(section, (Pro2dEntdef *)&lines[end], &line_ids[end]));
    }
    BridgeSetStage("tie both slot end radii");
    TRY(constrain_pair(section, arc_ids[0], PRO_ENT_WHOLE, arc_ids[1], PRO_ENT_WHOLE,
                       NULL, PRO_CONSTRAINT_EQUAL_RADII));
    for (end = 0; end < 2; ++end) {
        BridgeSetStage("join slot sides to semicircle endpoints");
        TRY(constrain_pair(section, line_ids[end], PRO_ENT_START, arc_ids[end], PRO_ENT_END,
                           lines[end].end1, PRO_CONSTRAINT_SAME_POINT));
        TRY(constrain_pair(section, line_ids[end], PRO_ENT_END, arc_ids[1 - end], PRO_ENT_START,
                           lines[end].end2, PRO_CONSTRAINT_SAME_POINT));
        BridgeSetStage("make the slot sides tangent to both ends");
        TRY(constrain_pair(section, line_ids[end], PRO_ENT_WHOLE, arc_ids[end], PRO_ENT_WHOLE,
                           lines[end].end1, PRO_CONSTRAINT_TANGENT_ENTS));
        TRY(constrain_pair(section, line_ids[end], PRO_ENT_WHOLE, arc_ids[1 - end], PRO_ENT_WHOLE,
                           lines[end].end2, PRO_CONSTRAINT_TANGENT_ENTS));
    }
    BridgeSetStage("create the slot straight-run dimension");
    for (axis = 0; axis < 2; ++axis) label[axis] = center[axis] + width * perpendicular[axis];
    TRY(ProSecdimCreate(section, line_ids, &whole, 1, PRO_TK_DIM_LINE, label, run_id));
    BridgeSetStage("create the slot width diameter dimension");
    for (axis = 0; axis < 2; ++axis) label[axis] = arcs[0].center[axis] + width * direction[axis];
    TRY(ProSecdimCreate(section, arc_ids, &whole, 1, PRO_TK_DIM_DIA, label, width_id));

    BridgeSetStage("solve slot profile during Intent Manager conversion");
    TRY(ProSectionIntentManagerModeSet(section, PRO_B_FALSE));
    BridgeSetStage("autodimension the slot profile");
    TRY(ProSecerrorAlloc(&errors));
    TRY(ProSectionAutodim(section, &errors));
    BridgeSetStage("set the exact slot straight run and width");
    TRY(ProSecdimValueSet(section, *run_id, run));
    TRY(ProSecdimValueSet(section, *width_id, width));
    BridgeSetStage("regenerate the dimensioned slot profile");
    TRY(ProSectionRegenerate(section, &errors));
    TRY(verify_profile(section, line_ids, arc_ids, lines, arcs, length * 1e-8 + 1e-5));

cleanup:
    if (errors != NULL) ProSecerrorFree(&errors);
    while (precision_count > 0) {
        --precision_count;
        restore = ProConfigoptSet(precision_options[precision_count], saved_precision[precision_count]);
        if (restore != PRO_TK_NO_ERROR && status == PRO_TK_NO_ERROR) {
            BridgeSetStage("restore the Creo sketch dimension precision");
            status = restore;
        }
    }
    return status;
}

static ProError dimension_label(ProSolid solid, int dim_id, const char *prefix, int feature_id)
{
    ProCharName text;
    ProName symbol;
    ProDimension dimension;
    ProBoolean driving;
    ProError status;

    TRY(ProModelitemInit((ProMdl)solid, dim_id, PRO_DIMENSION, &dimension));
    TRY(ProDimensionIsDriving(&dimension, &driving));
    if (!driving || sprintf_s(text, sizeof(text), "%s_%d", prefix, feature_id) < 0) return PRO_TK_GENERAL_ERROR;
    ProStringToWstring(symbol, text);
    TRY(ProDimensionSymbolSet(&dimension, symbol));

cleanup:
    return status;
}

static ProError label_profile(ProSolid solid, ProFeature *feature, int run_id, int width_id)
{
    ProSection section = NULL;
    ProIntlist section_ids = NULL, solid_ids = NULL;
    ProError status;
    int count, index, run = -1, width = -1;

    TRY(ProFeatureSectionCopy(feature, 0, &section));
    TRY(ProSectionDimensionIdsGet(section, &section_ids, &solid_ids, &count));
    for (index = 0; index < count; ++index) {
        if (section_ids[index] == run_id) run = solid_ids[index];
        if (section_ids[index] == width_id) width = solid_ids[index];
    }
    if (run < 0 || width < 0) {
        status = PRO_TK_E_NOT_FOUND;
        goto cleanup;
    }
    TRY(dimension_label(solid, run, "SLOT_RUN", feature->id));
    TRY(dimension_label(solid, width, "SLOT_WIDTH", feature->id));

cleanup:
    if (section_ids != NULL) ProArrayFree((ProArray *)&section_ids);
    if (solid_ids != NULL) ProArrayFree((ProArray *)&solid_ids);
    if (section != NULL) ProSectionFree(&section);
    return status;
}

static ProError label_depth(ProSolid solid, ProFeature *feature)
{
    ProElempath path = NULL;
    ProElempathItem items[3];
    ProError status;
    int id;

    items[0].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[0].path_item.elem_id = PRO_E_STD_EXT_DEPTH;
    items[1].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[1].path_item.elem_id = PRO_E_EXT_DEPTH_TO;
    items[2].type = PRO_ELEM_PATH_ITEM_TYPE_ID;
    items[2].path_item.elem_id = PRO_E_EXT_DEPTH_TO_VALUE;
    TRY(ProElempathAlloc(&path));
    TRY(ProElempathDataSet(path, items, 3));
    TRY(ProFeatureElemDimensionIdGet(feature, path, &id));
    TRY(dimension_label(solid, id, "SLOT_DEPTH", feature->id));

cleanup:
    if (path != NULL) ProElempathFree(&path);
    return status;
}

static ProError measure_slot_cut(ProSolid solid, ProFeature *feature, ProMassProperty *mass)
{
    ProBoolean incomplete;
    ProFeatStatus state;
    unsigned int flags;
    ProError status;

    BridgeSetStage("verify the slot cut is active");
    TRY(ProFeatureIsIncomplete(feature, &incomplete));
    TRY(ProFeatureStatusGet(feature, &state));
    TRY(ProFeatureStatusflagsGet(feature, &flags));
    if (incomplete || state != PRO_FEAT_ACTIVE ||
        (flags & (PRO_FEAT_STAT_FAILED | PRO_FEAT_STAT_UNREGENERATED | PRO_FEAT_STAT_CHILD_OF_FAILED))) {
        return PRO_TK_GENERAL_ERROR;
    }
    BridgeSetStage("measure material removed by the slot cut");
    TRY(ProSolidMassPropertyGet(solid, NULL, mass));

cleanup:
    return status;
}

ProError BridgeSlotCutCreate(ProSolid solid, int surface_id, double center_u, double center_v,
                             double length, double width, double angle_degrees, double depth,
                             ProFeature *feature)
{
    SlotFace face = {0};
    ProFeature created = {0};
    ProSelection placement = NULL;
    ProElement tree = NULL, extracted = NULL, retry_tree = NULL, sketcher, direction_element;
    ProElemId sketch_path[] = {PRO_E_STD_SECTION, PRO_E_SKETCHER};
    ProElemId direction_path = PRO_E_STD_DIRECTION;
    ProModelitem model;
    ProAppData value = NULL;
    ProSection section;
    ProFeatureCreateOptions *options = NULL;
    ProFeatureDeleteOptions delete_options[] = {PRO_FEAT_DELETE_NO_OPTS};
    ProErrorlist errors = {0};
    ProMassProperty before, after;
    ProError status, rollback;
    ProMatrix location;
    ProPoint3d center, delta;
    ProVector axis;
    Pro2dPnt section_center, direction;
    int index, run_id, width_id, cut_direction;
    double angle, projection, removed, area, length_floor;

    if (solid == NULL || feature == NULL || surface_id <= 0 ||
        !_finite(center_u) || !_finite(center_v) || !_finite(length) || !_finite(width) ||
        !_finite(angle_degrees) || !_finite(depth) || width <= 0 || length <= width || depth < 0) {
        return PRO_TK_BAD_INPUTS;
    }

    face.solid = solid;
    BridgeSetStage("locate planar slot face and sketch orientation");
    TRY(locate_face(&face, surface_id, center_u, center_v, center));
    TRY(ProSolidMassPropertyGet(solid, NULL, &before));
    if (!_finite(before.volume) || before.volume <= 0) return PRO_TK_BAD_INPUTS;

    BridgeSetStage("create native cut with an internal sketch");
    TRY(ProElementAlloc(PRO_E_FEATURE_TREE, &tree));
    TRY(cut_tree(tree, &face, depth));
    TRY(ProMdlToModelitem((ProMdl)solid, &model));
    TRY(ProSelectionAlloc(NULL, &model, &placement));
    TRY(ProArrayAlloc(1, sizeof(*options), 1, (ProArray *)&options));
    options[0] = PRO_FEAT_CR_INCOMPLETE_FEAT;
    TRY(ProFeatureWithoptionsCreate(placement, tree, options, PRO_REGEN_NO_FLAGS, &created, &errors));
    TRY(ProFeatureElemtreeExtract(&created, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &extracted));
    TRY(find_element(extracted, sketch_path, 2, &sketcher));
    TRY(ProElementSpecialvalueGet(sketcher, NULL, &value));
    if (value == NULL) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }

    BridgeSetStage("build slot profile in the target face frame");
    section = (ProSection)value;
    TRY(ProSectionLocationGet(section, location));
    projection = dot(location[2], face.outward);
    if (fabs(projection) < 1.0 - 1e-8) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    angle = fmod(angle_degrees, 360.0) * SLOT_PI / 180.0;
    for (index = 0; index < 3; ++index) {
        delta[index] = center[index] - location[3][index];
        axis[index] = cos(angle) * face.plane.e1[index] + sin(angle) * face.plane.e2[index];
    }
    for (index = 0; index < 2; ++index) {
        section_center[index] = dot(delta, location[index]);
        direction[index] = dot(axis, location[index]);
    }
    length_floor = sqrt(direction[0] * direction[0] + direction[1] * direction[1]);
    if (length_floor < 1.0 - 1e-8) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }
    direction[0] /= length_floor;
    direction[1] /= length_floor;
    TRY(build_profile(section, section_center, direction, length, width, &run_id, &width_id));

    BridgeSetStage("complete the inward slot cut");
    cut_direction = projection > 0 ? PRO_EXT_CR_IN_SIDE_TWO : PRO_EXT_CR_IN_SIDE_ONE;
    TRY(set_integer(extracted, PRO_E_STD_DIRECTION, cut_direction));
    TRY(set_integer(extracted, PRO_E_STD_MATRLSIDE, PRO_EXT_MATERIAL_SIDE_TWO));
    options[0] = PRO_FEAT_CR_NO_OPTS;
    TRY(ProFeatureWithoptionsRedefine(NULL, &created, extracted, options, PRO_REGEN_NO_FLAGS, &errors));

    TRY(measure_slot_cut(solid, &created, &after));
    if (after.volume == before.volume) {
        BridgeSetStage("read the actual direction of the slot cut that removed no material");
        TRY(ProFeatureElemtreeExtract(&created, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &retry_tree));
        TRY(find_element(retry_tree, &direction_path, 1, &direction_element));
        TRY(ProElementIntegerGet(direction_element, NULL, &cut_direction));
        if (cut_direction != PRO_EXT_CR_IN_SIDE_ONE && cut_direction != PRO_EXT_CR_IN_SIDE_TWO) {
            status = PRO_TK_GENERAL_ERROR;
            goto cleanup;
        }
        BridgeSetStage("retry the slot cut in the opposite direction");
        TRY(ProElementIntegerSet(direction_element, -cut_direction));
        TRY(ProFeatureWithoptionsRedefine(NULL, &created, retry_tree, options, PRO_REGEN_NO_FLAGS, &errors));
        TRY(measure_slot_cut(solid, &created, &after));
    }
    BridgeSetStage("verify the slot's removed volume");
    removed = before.volume - after.volume;
    area = (length - width) * width + SLOT_PI * width * width / 4.0;
    if (!_finite(removed) || removed <= 0 || after.volume <= 0 ||
        (depth > 0 && removed > area * depth * 1.001 + 1e-5)) {
        status = PRO_TK_GENERAL_ERROR;
        goto cleanup;
    }

    BridgeSetStage("label driving slot dimensions");
    TRY(label_profile(solid, &created, run_id, width_id));
    if (depth > 0) TRY(label_depth(solid, &created));
    *feature = created;

cleanup:
    if (retry_tree != NULL) ProFeatureElemtreeFree(&created, retry_tree);
    if (extracted != NULL) ProFeatureElemtreeFree(&created, extracted);
    if (tree != NULL) ProElementFree(&tree);
    if (placement != NULL) ProSelectionFree(&placement);
    if (options != NULL) ProArrayFree((ProArray *)&options);
    if (status != PRO_TK_NO_ERROR && created.id > 0) {
        rollback = ProFeatureDelete(solid, &created.id, 1, delete_options, 1);
        if (rollback != PRO_TK_NO_ERROR) {
            BridgeSetStage("remove the incomplete slot after failure");
            return rollback;
        }
    }
    return status;
}
