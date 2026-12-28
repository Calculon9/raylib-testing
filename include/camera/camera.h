/**********************************************************************************************
 *
 CAMERA MODULE
 *
 **********************************************************************************************/
#ifndef CAMERA_H
#define CAMERA_H
#include "common/common.h"
#include "math/coordinate_space.h"
#include "math/cvectors3d.h" // Matrix4x4, Ray3d (the camera in 3D)

// Forward declaration - full definition included at end of file
typedef struct ViewportRegion ViewportRegion;

//----------------------------------------------------------------------------------
// Macros and Defines
//----------------------------------------------------------------------------------
// Perspective ground camera limits. Distances are in view units (the viewport's logical game units
// after zoom), so the same numbers behave the same at any window size.
#define CAMERA_MAX_TILT 1.40f            // ~80 degrees: steeper looks almost horizontal
#define CAMERA_DEFAULT_DISTANCE 24.0f    // Camera-to-focus distance when `distance` is unset
#define CAMERA_MIN_DISTANCE 2.0f         // Closest the UI lets the camera sit to its focus
#define CAMERA_MAX_DISTANCE 200.0f       // Furthest the UI lets the camera sit from its focus
#define CAMERA_TILT_EPSILON 0.0001f      // Below this the camera is treated as flat top-down
// Ground beyond this many camera-distances from the camera is not drawn or searched (culling bound).
#define CAMERA_FAR_DEPTH_RATIO 6.0f
// Ground nearer than this many camera-distances is clipped away before projection (near plane).
#define CAMERA_NEAR_DEPTH_RATIO 0.1f

//----------------------------------------------------------------------------------
// Types and Structures Definition
//----------------------------------------------------------------------------------
typedef struct FrameTunnel
{
    Frame2d *source_frame;        // The Source coordinate frame
    Frame2d *destination_frame;   // The Destination coordinate frame
    Matrix3x3 source_to_dest_mtx; // Source-space coordinates mapped into destination space
    Matrix3x3 dest_to_source_mtx; // Destination-space coordinates mapped back into source space
} FrameTunnel;

// Camera is the adapter between a source coordinate space and a destination coordinate space.
typedef struct Camera2d
{
    Vector2d source_focus_coords; // Exactly where it is looking right now
    float zoom;                   // Exactly the zoom level right now
    float rotation;
    // Perspective ground view. tilt = 0 is the flat top-down view (pure affine, exactly as before).
    // A positive tilt pitches the camera back so the ground recedes toward a horizon; the view
    // matrix then becomes projective. The default (zero) keeps every existing camera top-down.
    float tilt;                   // Radians away from straight-down, 0 .. CAMERA_MAX_TILT
    float distance;               // Camera distance from the focus in view units; <= 0 = CAMERA_DEFAULT_DISTANCE
    // Height (source-space units, z up) of the point the camera looks at. The 2D view keeps it 0, so its ground
    // mapping is unchanged; the 3D view functions below (Camera_ViewProjection ..) use it.
    float focus_height;
    // How far the 3D view (and the visible ground box) reaches, in camera distances; <= 0 = CAMERA_FAR_DEPTH_RATIO. The
    // player camera (camera/player_camera_controller.h) puts its focus close to the eye, so it reaches much further in distances.
    float far_ratio;
    // The 3D view: worlds are drawn as real 3D geometry with a depth buffer (world_renderer3d.c) through the same
    // camera, instead of the 2D view's projected shapes. Simulation and editing are the same in both views.
    bool view_3d;

    // Your framing and matrix data goes here
    Frame2d frame;
    FrameTunnel tunnel;
} Camera2d;

typedef struct OrbitCameraController
{
    Camera2d *camera; // The lens this controller is moving

    // Desired State (where it WANTS to be)
    Vector2d target_source_focus_coords; // Source-space point the camera is moving toward
    float target_zoom;

    // Tuning Variables (how it feels)
    float base_pan_speed; // Units per second
    float zoom_speed;     // Multiplier per scroll tick
    float pan_smoothing;  // How fast it lerps to target (e.g., 10.0f)
    float zoom_smoothing; // How fast it zooms to target

    // Constraints (where it's allowed to go)
    bool use_bounds;
    Vector2d bounds_min;
    Vector2d bounds_max;
} OrbitCameraController;

typedef struct CameraViewBox
{
    Vector2d origin;     // Top-left corner of the camera's view in source space
    Vector2d dimensions; // Width and height of the camera's view in source space
} CameraViewBox;
//----------------------------------------------------------------------------------
// Global Variables Declaration (shared by several modules)
//----------------------------------------------------------------------------------

//----------------------------------------------------------------------------------
// Module Functions Declaration
//----------------------------------------------------------------------------------
// Camera2d CreateCamera2d(Frame2d destination_frame, Frame2d source_frame);
Camera2d CreateCamera2d(Frame2d *source_space_frame, Frame2d *destination_space_frame);
void Camera_SetDestinationFrame(Camera2d *cam, Frame2d *destination_frame);
void Camera_SetSourceFrame(Camera2d *cam, Frame2d *source_frame);
void Tunnel_SetSourceFrame(FrameTunnel *tunnel, Frame2d *source_space_frame);
void Tunnel_SetDestinationFrame(FrameTunnel *tunnel, Frame2d *destination_space_frame);
Basis2d Camera_GetSourceBasis(const Camera2d *cam);
Vector2d Camera_GetBasisScale(const Camera2d *cam);
Vector2d Camera_GetSourceOriginInDestination(const Camera2d *cam);
Vector2d Camera_GetDestinationOriginInSource(const Camera2d *cam);
Vector2d TransformCoordinates(Matrix3x3 transformation_mtx, Vector2d coordinates_to_transform);
OrbitCameraController CreateOrbitCameraController(Camera2d *camera);
void OrbitController_Pan(OrbitCameraController *cam_ctrl, Vector2d delta, float frame_time);
void OrbitController_Zoom(OrbitCameraController *ctrl, float zoom_factor);
void OrbitController_Rotate(OrbitCameraController *ctrl, float rotation_angle);
// Tilt the camera by `delta` radians (positive = further from top-down), clamped to
// 0 .. CAMERA_MAX_TILT, and rebuild the camera matrices.
void OrbitController_Tilt(OrbitCameraController *ctrl, float delta);
// Absolute setters used by the camera UI. Each clamps to its valid range and rebuilds the matrices (zoom
// sets the smoothed TARGET zoom instead, so the camera eases to it like a scroll zoom).
void OrbitController_SetTilt(OrbitCameraController *ctrl, float tilt_radians);       // 0 .. CAMERA_MAX_TILT
void OrbitController_SetDistance(OrbitCameraController *ctrl, float distance);        // CAMERA_MIN_DISTANCE .. CAMERA_MAX_DISTANCE
void OrbitController_SetRotation(OrbitCameraController *ctrl, float rotation_radians); // yaw, any angle
void OrbitController_SetZoom(OrbitCameraController *ctrl, float zoom);                 // > 0
void OrbitController_FollowTarget(OrbitCameraController *ctrl, Vector2d target);
void OrbitController_Update(OrbitCameraController *ctrl);
void UpdateCameraFull(Camera2d *cam);

// The homogeneous pixel-space column that RAISES a ground point by one VIEW unit of height under the tilted camera.
// A ground point g with matrix M projects from the homogeneous vector M*(g, 1); a point lifted by h view units
// projects from that vector plus h * column, then the usual divide by w. (Derivation: the camera maps a view-space
// point (X, Y, Z) to (X, Y cos(tilt) - Z sin(tilt), 1 - (Y sin(tilt) + Z cos(tilt)) / distance), so each unit of Z adds
// (0, -sin(tilt), -cos(tilt) / distance); the viewport-centre translation and iewport_to_pixel then carry it to
// pixels.) iewport_to_pixel is the game viewport's source-to-dest matrix. Returns the zero vector for a flat
// top-down camera, where nothing rises.
Vector3d Camera_GetHeightColumn(const Camera2d *cam, Matrix3x3 viewport_to_pixel);
// ---- The same camera in 3D ------------------------------------------------------------------------------------------
// The tilted camera is an exact pinhole camera (see Camera_GetHeightColumn), so its orbit settings (focus and
// focus_height, rotation, zoom, tilt, distance) also define a 3D view-projection. A point is (x, y, z) in the camera's
// source space with z the height in the same units (z up), and it lands on the same pixel as the 2D ground mapping
// plus height column puts it. A flat camera (tilt 0) is an orthographic top-down projection, as the 2D view is.

// The camera's far limit in camera distances: its far_ratio, or CAMERA_FAR_DEPTH_RATIO when that is unset.
float Camera_FarDepthRatio(const Camera2d *cam);

// Steepest tilt the eye camera may take: about 170 degrees from straight down, i.e. 80 degrees above level. The orbit
// controls keep 0 .. CAMERA_MAX_TILT; only Camera_PlaceEye goes past it (looking level and up).
#define CAMERA_EYE_MAX_TILT 2.97f

// Place the camera as an eye: at source-space point `eye` (z up), facing yaw `rotation` (the camera's rotation) and
// `tilt` (radians from straight down, 0 .. CAMERA_EYE_MAX_TILT; PI / 2 looks level), with a horizontal field of view of
// `fov` radians. The orbit camera's focus is put `focus_distance` source units ahead of the eye (its distance and zoom
// worked out to match), with its focus_height, so the ground mapping and the 3D view both see from the eye.
void Camera_PlaceEye(Camera2d *cam, Vector3d eye, float rotation, float tilt, float fov, float focus_distance);

// The camera's heading on the ground: the unit source-space direction (x, y) that points up the screen, which a tilted
// camera looks toward. It depends on the rotation only.
Vector2d Camera_Heading(const Camera2d *cam);

// The unit source-space direction (z up) the camera looks along: its heading tipped down by its tilt (straight down at
// tilt 0, level at PI / 2).
Vector3d Camera_LookDirection(const Camera2d *cam);
// Where the camera's eye is, in source space (z up): the focus point (source_focus_coords at focus_height) drawn back
// along the look direction by the camera distance (view units, so divided by zoom to source units). Camera_PlaceEye's
// inverse: placing an eye and asking for the eye position gives it back. For the orbit camera it is where the view is
// taken from.
Vector3d Camera_EyePosition(const Camera2d *cam);

// The 4x4 view-projection matrix: source space (x, y, z) to OpenGL-style clip space (x right and y up in -1 .. 1 over
// the camera's view, depth -1 at the near plane to 1 at the far one, CAMERA_NEAR / FAR_DEPTH_RATIO camera distances).
Matrix4x4 Camera_ViewProjection(const Camera2d *cam);

// The view-projection followed by the move to window pixels: source space (x, y, z, 1) to (px * w, py * w, depth, w),
// with (px, py) the pixel through `viewport_to_pixel` and depth / w the clip depth of Camera_ViewProjection. A 3D draw
// backend applies its own 2D pixel transform to the first two rows (gfx3d.h).
Matrix4x4 Camera_PixelProjection(const Camera2d *cam, Matrix3x3 viewport_to_pixel);

// The pixel that source-space point `point` projects to through `viewport_to_pixel` (the game viewport's source-to-dest
// matrix). *out_in_front (may be NULL) is false for a point on or behind the camera, whose pixel is meaningless.
Vector2d Camera_ProjectPoint3d(const Camera2d *cam, Vector3d point, Matrix3x3 viewport_to_pixel, bool *out_in_front);

// The ray from the camera through `pixel` into the scene, in source space (origin on the near plane, unit direction).
// `pixel_to_viewport` is the game viewport's dest-to-source matrix. A flat camera gives a straight-down ray.
Ray3d Camera_ScreenRay(const Camera2d *cam, Vector2d pixel, Matrix3x3 pixel_to_viewport);
// As Camera_ScreenRay, but returns false (leaving *out untouched) for a null camera, a missing source frame or a
// non-invertible view-projection, so a caller can fall back instead of using the fake straight-down ray.
bool Camera_TryScreenRay(const Camera2d *cam, Vector2d pixel, Matrix3x3 pixel_to_viewport, Ray3d *out);
// True for the tilted 3D view (view_3d and a tilt above CAMERA_TILT_EPSILON). Raised-world picking only runs here; a
// flat or 2D view keeps the exact ground-plane path.
bool Camera_IsTilted3dView(const Camera2d *cam);
// The source-space (x, y) where the screen ray through `pixel` meets the horizontal plane at height `z`. Returns false
// (leaving *out untouched) when there is no ray, the ray is parallel to the plane, or the plane is behind the camera.
bool Camera_PixelToPlanePoint(const Camera2d *cam, Vector2d pixel, Matrix3x3 pixel_to_viewport, float z, Vector2d *out);
// The depth (the 2D path's homogeneous w) of source-space point `point`; at height 0 it equals the ground depth.
float Camera_PointDepth(const Camera2d *cam, Matrix3x3 viewport_to_pixel, Vector3d point);

// Check that the 3D functions agree with the 2D ground mapping: projects sample ground and raised points both ways and
// casts screen rays back to the ground, over a sweep of tilts, yaws and distances on a copy of `cam`. Logs the largest
// pixel and ground errors and returns the largest pixel error. Read-only for `cam`.
float Camera_VerifyProjection(const Camera2d *cam, Matrix3x3 viewport_to_pixel);

CameraViewBox GetCameraView(Camera2d *cam, ViewportRegion viewport, Matrix3x3 M_cam_to_pixel);
// Box (in the source space of space_to_pixel_mtx) covering a viewport's pixel rectangle. A
// non-positive dimension means the matrix was not invertible and callers must not cull.
CameraViewBox GetViewportBoundsInSpace(const ViewportRegion *viewport, Matrix3x3 space_to_pixel_mtx);
// Vector2d GetCellIndicesFromCoordinates(Vector2d origin_coordinates, Vector2d input_coordinates, Basis2d basis);
// Field UpdateFieldCellValues(Field field);

// Include full ViewportRegion definition at end to avoid circular dependency
#include "system/viewport_system.h"

#endif
