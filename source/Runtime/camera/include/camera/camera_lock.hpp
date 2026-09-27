#pragma once

// Camera lock system: bidirectional sync between the view rig and the
// locked scene camera, one direction per evaluation, arbitration "user
// interaction wins" (Blender's lock-camera-to-view).
//
//   user navigated last tick  ->  rig pose authored onto the camera.
//        auto-key ON : a time sample at the playhead (camera animation
//                      authoring — "fly the view, key the camera");
//        auto-key OFF: the static default pose (reframing) — UNLESS the
//                      camera already carries keys: then the playhead
//                      sample. A Default write on a keyed camera is
//                      shadowed at time queries, so the follow branch
//                      would snap the view straight back (the
//                      "locked keyed camera can't rotate" freeze).
//   otherwise                 ->  camera sampled at the render time INTO
//                                 the rig (keyed animation during playback,
//                                 Inspector edits inbetween).
//
// Unlocked rigs are never touched by this system — a free camera does not
// follow animation unless it is locked to a camera that has keys.

#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>

#include "camera/api.h"
#include "camera/camera_rig.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera {

struct CAMERA_API CameraLockResult {
    bool keyed = false;          // authored a time sample at the playhead
    bool wrote_default = false;  // authored the static default pose
};

class CAMERA_API CameraLockSystem {
   public:
    static CameraLockResult update(
        CameraRig& rig,
        const pxr::UsdStageRefPtr& stage,
        pxr::UsdTimeCode render_time,
        bool auto_key);
};

}  // namespace camera

RUZINO_NAMESPACE_CLOSE_SCOPE
