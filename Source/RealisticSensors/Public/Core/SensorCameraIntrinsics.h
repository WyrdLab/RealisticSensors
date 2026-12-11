// ==========================================================================
// RealisticSensors Plugin - Camera intrinsics, typed
// ==========================================================================
//
// PURPOSE:
//   The camera model of one image as plain fields, for the two places that carry it: the frame's
//   timing record, which travels with the pixel data from capture to export
//   (FSensorTimingInfo::CameraIntrinsics), and the image record a sink receives
//   (FSensorOutputRecord::CameraIntrinsics). No UObject, no sink, no timing type is needed here.
//
// ==========================================================================
#pragma once

#include "CoreMinimal.h"

/** How a camera projects, as sensor_config.json spells it under "projection". */
enum class ESensorCameraProjection : uint8
{
    Perspective,    // "perspective": a pinhole — Fx, Fy, Cx, Cy apply
    Orthographic    // "orthographic": parallel rays — no pinhole (the config's "intrinsics" is null)
};

/** The spelling sensor_config.json writes under "projection" ("perspective" / "orthographic").
 *  @param Projection  The projection.
 *  @return "orthographic" for Orthographic; "perspective" for every other value. */
inline const TCHAR* GetCameraProjectionName(ESensorCameraProjection Projection)
{
    return Projection == ESensorCameraProjection::Orthographic ? TEXT("orthographic") : TEXT("perspective");
}

/**
 * The camera an image was taken with, as typed fields: the raster, the projection and — for a
 * perspective camera — the pinhole. ONE function produces it (UCameraSensorBase::DescribeCamera)
 * for its two readers, which read it at different MOMENTS: an image record carries the camera
 * snapshotted at that frame's capture (FSensorTimingInfo::CameraIntrinsics), and
 * sensor_config.json states under "resolution", "projection" and "intrinsics" the camera when
 * the config was written (init, session start and end). They agree for as long as the camera is
 * not reconfigured in between; after a change mid-session the frames captured before it carry
 * the old camera and the config on disk is the last one written.
 * Units: pixels. No distortion and no skew (the capture is an ideal pinhole).
 */
struct REALISTICSENSORS_API FSensorCameraIntrinsics
{
    ESensorCameraProjection Projection = ESensorCameraProjection::Perspective;
    /** The raster the model describes (the config's "resolution"). */
    int32 ImageWidth = 0;
    int32 ImageHeight = 0;
    /** The pinhole: focal lengths and principal point. Set for Perspective ONLY — an orthographic
     *  camera leaves them 0, as its config writes "intrinsics": null (its scale is the config's
     *  "ortho" block). Read them behind IsPinhole(). */
    double Fx = 0.0;
    double Fy = 0.0;
    double Cx = 0.0;
    double Cy = 0.0;

    /** Fx, Fy, Cx, Cy describe this camera.
     *  @return true for a Perspective camera. */
    bool IsPinhole() const { return Projection == ESensorCameraProjection::Perspective; }
};
