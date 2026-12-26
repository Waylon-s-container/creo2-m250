#ifndef CREO2_BRIDGE_H
#define CREO2_BRIDGE_H

#include <ProToolkit.h>
#include <ProSolid.h>
#include <ProFeature.h>
#include <ProAsmcomp.h>
#include <ProAsmcomppath.h>

PRO_BEGIN_C_DECLS

typedef struct BridgeSketchPlacement {
    int surface_id;
    int datum_plane_id;
} BridgeSketchPlacement;

typedef enum BridgeExtrudeDirection {
    BRIDGE_EXTRUDE_DEFAULT,
    BRIDGE_EXTRUDE_POSITIVE_Z,
    BRIDGE_EXTRUDE_NEGATIVE_Z,
    BRIDGE_EXTRUDE_POSITIVE_NORMAL,
    BRIDGE_EXTRUDE_NEGATIVE_NORMAL
} BridgeExtrudeDirection;

int BridgeInitialize(int argc, char **argv, char *version, char *build, wchar_t error[80]);
void BridgeTerminate(void);
const char *BridgeDesktopRead(char **fields, size_t count);
void BridgeSetStage(const char *stage);
void ReplyAdd(const char *format, ...);
void ReplyWideString(const wchar_t *value);
void ReplyVector(const double *vector);
void BridgeRefitCurrentView(ProMdl model);
ProError BridgeSketchCreate(ProSolid solid, double width_mm, double height_mm,
                            double center_x, double center_y, const BridgeSketchPlacement *placement,
                            ProFeature *feature);
ProError BridgeLineSketchCreate(ProSolid solid, double start_x, double start_y,
                                double end_x, double end_y, const BridgeSketchPlacement *placement,
                                ProFeature *feature, int *curve_id);
ProError BridgeCircleSketchCreate(ProSolid solid, double center_x, double center_y,
                                  double diameter_mm, const BridgeSketchPlacement *placement,
                                  ProFeature *feature, int *curve_id);
ProError BridgeRingSketchCreate(ProSolid solid, double center_x, double center_y, double outer, double inner,
                                 const BridgeSketchPlacement *placement, ProFeature *feature);
ProError BridgeArcSketchCreate(ProSolid solid, double center_x, double center_y, double radius_mm,
                               double start_deg, double sweep_deg, const BridgeSketchPlacement *placement,
                               ProFeature *feature, int *curve_id);
ProError BridgeResolveExtrudeDirection(ProMatrix location, BridgeExtrudeDirection direction, int *normal_sign);
ProError BridgeExtrudeCreate(ProSolid solid, int sketch_id, double depth_mm,
                             BridgeExtrudeDirection direction, ProFeature *feature);
ProError BridgeExtrudeCutCreate(ProSolid solid, int sketch_id, double depth_mm, BridgeExtrudeDirection direction,
                                int *feature_id);
ProError BridgeAxisCreate(ProSolid solid, int direction, double offset_mm, int *feature_id, int *axis_id);
ProError BridgeRevolveCreate(ProSolid solid, int sketch_id, int axis_id, double angle_deg,
                             int surface, int *feature_id);
ProError BridgeSweepCreate(ProSolid solid, int trajectory_id, int edge, double diameter_mm,
                           int surface, int *feature_id);
ProError BridgeFillSurfaceCreate(ProSolid solid, int sketch_id, int *feature_id);
ProError BridgeExtrudeSurfaceCreate(ProSolid solid, int sketch_id, double depth_mm,
                                    BridgeExtrudeDirection direction, int *feature_id);
ProError BridgeHoleCreate(ProSolid solid, int extrude_id, double x_mm,
                          double y_mm, double diameter_mm, int datum_xy, ProFeature *feature);
ProError BridgeFaceHoleCreate(ProSolid solid, int surface_id, double center_u_mm, double center_v_mm,
                              double diameter_mm, double depth_mm, ProFeature *feature);
ProError BridgeSlotCutCreate(ProSolid solid, int surface_id, double center_u, double center_v,
                             double length, double width, double angle_degrees, double depth,
                             ProFeature *feature);
ProError BridgeChamferCreate(ProSolid solid, int edge_id, double distance_mm, int *feature_id);
ProError BridgeRoundCreate(ProSolid solid, int edge_id, double radius_mm, int *feature_id);
ProError BridgeCircularPatternCreate(ProSolid solid, int seed_feature_id, int axis_id, int count, int *pattern_id);
ProError BridgeCircularPatternSetCount(ProSolid solid, int seed_feature_id, int count, int *pattern_id);
ProError BridgeCircularPatternGetCount(ProSolid solid, int seed_feature_id, int *count, int *pattern_id);
ProError BridgeSheetBaseCreate(ProSolid solid, int sketch_id, double thickness_mm, int *feature_id);
ProError BridgeSheetFlangeCreate(ProSolid solid, int edge_id, double height_mm, double angle_deg,
                                 double radius_mm, int *feature_id);
ProError BridgeSheetFlatPatternCreate(ProSolid solid, int fixed_surface_id, int *feature_id);
ProError BridgeAssemblyAddComponent(ProAssembly assembly, ProSolid component,
                                    const double *translation_mm, const double *rotation_deg,
                                    int fixed, ProFeature *feature);

typedef struct BridgeAssemblyComponentInfo {
    int id;
    int type_code;
    ProFamilyName model_name;
    ProMdlType model_type;
    ProBoolean placed;
    ProBoolean underconstrained;
    ProBoolean frozen;
    ProBoolean fixed;
    ProBoolean position_valid;
    ProMatrix position;
    int constraint_count;
} BridgeAssemblyComponentInfo;

ProError BridgeAssemblyInspect(ProAssembly assembly,
                               BridgeAssemblyComponentInfo **components,
                               int *count);
void BridgeAssemblyInspectFree(BridgeAssemblyComponentInfo **components);

#define BRIDGE_MAX_CONSTRAINTS 16
#define BRIDGE_MAX_EXPLODE_MOVES 32

typedef struct BridgeComponentPath {
    int length;
    ProIdTable ids;
} BridgeComponentPath;

ProError BridgeAssemblyResolvePath(ProAssembly assembly, const BridgeComponentPath *path,
                                   ProAsmcomppath *native_path, ProMdl *model);

typedef struct BridgeAssemblyReference {
    BridgeComponentPath path;
    ProType type;
    int id;
    ProDatumside side;
    ProBoolean datum_plane;
    ProBoolean valid;
} BridgeAssemblyReference;

typedef struct BridgeAssemblyConstraint {
    ProAsmcompConstrType type;
    BridgeAssemblyReference assembly_reference;
    BridgeAssemblyReference component_reference;
    double offset;
    ProBoolean offset_valid;
    int attributes;
} BridgeAssemblyConstraint;

ProError BridgeAssemblySetConstraints(ProAssembly assembly, int component_id,
                                     const BridgeAssemblyConstraint *constraints, int count);
ProError BridgeAssemblyGetConstraints(ProAssembly assembly, int component_id,
                                     BridgeAssemblyConstraint **constraints, int *count);
void BridgeAssemblyConstraintsFree(BridgeAssemblyConstraint **constraints);

typedef struct BridgeBomOccurrence {
    BridgeComponentPath path;
    ProFamilyName model_name;
    ProMdlType model_type;
    ProFeatStatus feature_status;
    ProBoolean available;
} BridgeBomOccurrence;

typedef struct BridgeBomItem {
    ProFamilyName model_name;
    ProMdlType model_type;
    int quantity;
    int available_quantity;
} BridgeBomItem;

typedef struct BridgeAssemblyBom {
    BridgeBomOccurrence *occurrences;
    int occurrence_count;
    BridgeBomItem *items;
    int item_count;
    ProBoolean complete;
} BridgeAssemblyBom;

ProError BridgeAssemblyBomGet(ProAssembly assembly, BridgeAssemblyBom *bom);
void BridgeAssemblyBomFree(BridgeAssemblyBom *bom);

typedef struct BridgeInterferencePair {
    BridgeComponentPath first_path;
    BridgeComponentPath second_path;
    ProFamilyName first_name;
    ProFamilyName second_name;
    double volume_mm3;
    ProBoolean volume_valid;
} BridgeInterferencePair;

ProError BridgeAssemblyInterference(ProAssembly assembly, BridgeInterferencePair **pairs, int *count);
void BridgeAssemblyInterferenceFree(BridgeInterferencePair **pairs);

typedef struct BridgeExplodeTranslation {
    BridgeComponentPath path;
    double translation[3];
} BridgeExplodeTranslation;

typedef struct BridgeExplodeMoveInfo {
    int type;
    double origin[3];
    double direction[3];
    double value;
    BridgeComponentPath *paths;
    int path_count;
} BridgeExplodeMoveInfo;

typedef struct BridgeExplodeView {
    int id;
    ProName name;
    BridgeExplodeMoveInfo *moves;
    int move_count;
} BridgeExplodeView;

typedef struct BridgeExplodeViews {
    ProBoolean exploded;
    ProName active_name;
    BridgeExplodeView *views;
    int view_count;
} BridgeExplodeViews;

ProError BridgeAssemblyExplodeCreate(ProAssembly assembly, ProName name,
                                     const BridgeExplodeTranslation *moves, int count, int replace, int activate);
ProError BridgeAssemblyExplodeShow(ProAssembly assembly, ProName name);
ProError BridgeAssemblyUnexplode(ProAssembly assembly);
ProError BridgeAssemblyExplodeViewsGet(ProAssembly assembly, BridgeExplodeViews *views);
void BridgeAssemblyExplodeViewsFree(BridgeExplodeViews *views);

PRO_END_C_DECLS

#endif
