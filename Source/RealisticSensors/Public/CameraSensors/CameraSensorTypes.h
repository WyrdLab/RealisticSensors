#pragma once

#include "CoreMinimal.h"
#include "CameraSensorTypes.generated.h"

// ============================================================================
// Camera Intrinsics
// ============================================================================

// FCameraIntrinsics
//
// Camera intrinsic parameters for the pinhole camera model.
// Compatible with OpenCV, ROS, and standard camera calibration formats.
//
// PINHOLE CAMERA MODEL:
//   The intrinsic matrix K is defined as:
//   
//       | Fx   0  Cx |
//   K = |  0  Fy  Cy |
//       |  0   0   1 |
//   
//   Where:
//   - Fx, Fy: Focal lengths in pixels (typically equal for square pixels)
//   - Cx, Cy: Principal point (optical center) in pixels
//
// RELATIONSHIP TO FOV:
//   For a horizontal field of view Î¸ and image width W:
//   
//     Fx = W / (2 * tan(Î¸/2))
//   
//   Similarly for vertical FOV and Fy.
//
// UNITS:
//   - ImageWidth, ImageHeight: pixels (integer)
//   - Fx, Fy: pixels (float, derived from FOV and resolution)
//   - Cx, Cy: pixels (float, typically half the image dimensions)
//   - FOVDegrees: degrees (float)
//
// ASSUMPTIONS:
//   - Square pixels (Fx == Fy when computed from single FOV)
//   - Principal point at image center (Cx = Width/2, Cy = Height/2)
//   - No lens distortion (perfect pinhole projection)
//   - No skew between axes
//
// USAGE EXAMPLES:
//   // Create from FOV (most common):
//   FCameraIntrinsics K = FCameraIntrinsics::FromFOV(1920, 1080, 90.0f);
//   
//   // Access values:
//   float FocalLength = K.Fx;  // Same as K.Fy for square pixels
//   FVector2D PrincipalPoint(K.Cx, K.Cy);
//   
//   // Get 3x3 matrix for OpenCV:
//   TArray<float> CamMatrix = K.GetCameraMatrix();
//   // Result: [Fx, 0, Cx, 0, Fy, Cy, 0, 0, 1] (row-major)
//   
//   // Project 3D point to 2D (in camera coordinates):
//   float u = K.Fx * (X / Z) + K.Cx;
//   float v = K.Fy * (Y / Z) + K.Cy;
/** A camera sensor's pinhole intrinsics, in pixels: focal lengths Fx, Fy and principal point Cx, Cy
 *  of an ImageWidth x ImageHeight image (K = [Fx 0 Cx; 0 Fy Cy; 0 0 1]), from a horizontal FOV;
 *  square pixels, centred, no distortion, no skew. Compatible with OpenCV and ROS. */
USTRUCT(BlueprintType)
struct REALISTICSENSORS_API FCameraIntrinsics
{
    GENERATED_BODY()

    // =========================================================================
    // Image Dimensions
    // =========================================================================

    /** 
     * Image width in pixels.
     * 
     * Range: [1, 8192] (typical: 640-4096)
     * Common values: 640, 1280, 1920, 3840
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    int32 ImageWidth = 0;

    /** 
     * Image height in pixels.
     * 
     * Range: [1, 8192] (typical: 480-2160)
     * Common values: 480, 720, 1080, 2160
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    int32 ImageHeight = 0;

    // =========================================================================
    // Focal Length
    // =========================================================================

    /** 
     * Focal length in X direction (horizontal), in pixels.
     * 
     * Computed as: ImageWidth / (2 * tan(FOV/2))
     * 
     * Larger values = narrower FOV, more "zoomed in"
     * Smaller values = wider FOV (still a pinhole: no fisheye distortion)
     * 
     * For a 90deg FOV at 1920px width: Fx ~ 960 pixels
     * For a 60deg FOV at 1920px width: Fx ~ 1663 pixels
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    float Fx = 0.0f;

    /** 
     * Focal length in Y direction (vertical), in pixels.
     * 
     * For square pixels (most common): Fy == Fx
     * Different values indicate non-square pixels (rare).
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    float Fy = 0.0f;

    // =========================================================================
    // Principal Point
    // =========================================================================

    /** 
     * Principal point X coordinate (horizontal), in pixels.
     * 
     * This is where the optical axis intersects the image plane.
     * For centered optics: Cx = ImageWidth / 2.0
     * 
     * Note: This is NOT necessarily an integer value.
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    float Cx = 0.0f;

    /** 
     * Principal point Y coordinate (vertical), in pixels.
     * 
     * For centered optics: Cy = ImageHeight / 2.0
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    float Cy = 0.0f;

    // =========================================================================
    // Field of View
    // =========================================================================

    /** 
     * Horizontal field of view in degrees.
     * 
     * Range: [5.0, 170.0] (typical: 60-120)
     * 
     * Common values:
     * - 60deg: Telephoto-like, good for detail
     * - 90deg: Standard, good balance
     * - 110deg: Wide angle, common for automotive
     * - 120deg+: Ultra-wide, strong perspective stretch at the edges (no lens distortion is modelled)
     * 
     * Note: Stored for reference; Fx/Fy are the authoritative values.
     */
    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Realistic Sensors")
    float FOVDegrees = 90.0f;

    // =========================================================================
    // Factory Methods
    // =========================================================================

    /**
     * Compute intrinsics from image dimensions and horizontal FOV.
     * 
     * Uses the standard pinhole camera model:
     *   Fx = Width / (2 * tan(FOV/2))
     *   Fy = Fx  (square pixels assumed)
     *   Cx = Width / 2
     *   Cy = Height / 2
     * 
     * @param Width       Image width in pixels
     * @param Height      Image height in pixels
     * @param FOVDegrees  Horizontal field of view in degrees
     * @return Initialized FCameraIntrinsics
     * 
     * EXAMPLE:
     *   // 1080p with 90deg horizontal FOV:
     *   auto K = FCameraIntrinsics::FromFOV(1920, 1080, 90.0f);
     *   // K.Fx ~ 960, K.Fy ~ 960, K.Cx = 960, K.Cy = 540
     */
    static FCameraIntrinsics FromFOV(int32 Width, int32 Height, float FOVDegrees)
    {
        FCameraIntrinsics Result;
        Result.ImageWidth = Width;
        Result.ImageHeight = Height;
        Result.FOVDegrees = FOVDegrees;
        
        // Focal length from horizontal FOV
        // Formula: fx = (width/2) / tan(fov/2) = width / (2 * tan(fov/2))
        float FOVRadians = FMath::DegreesToRadians(FOVDegrees);
        Result.Fx = static_cast<float>(Width) / (2.0f * FMath::Tan(FOVRadians * 0.5f));
        Result.Fy = Result.Fx;  // Square pixels assumed
        
        // Principal point at image center
        Result.Cx = static_cast<float>(Width) * 0.5f;
        Result.Cy = static_cast<float>(Height) * 0.5f;
        
        return Result;
    }

    // =========================================================================
    // Matrix Accessors
    // =========================================================================

    /** 
     * Get 3x3 camera intrinsic matrix as flat array (row-major order).
     * 
     * @return Array of 9 floats representing:
     *         | Fx   0  Cx |
     *         |  0  Fy  Cy |
     *         |  0   0   1 |
     *         
     *         Stored as: [Fx, 0, Cx, 0, Fy, Cy, 0, 0, 1]
     * 
     * This format is directly compatible with:
     * - OpenCV cv::Mat (reshape to 3x3)
     * - NumPy arrays (reshape to (3,3))
     * - ROS CameraInfo.K field
     * 
     * USAGE:
     *   TArray<float> K = Intrinsics.GetCameraMatrix();
     *   // In Python: K_matrix = np.array(K).reshape(3, 3)
     */
    TArray<float> GetCameraMatrix() const
    {
        // Row-major order:
        // Row 0: [Fx,  0, Cx]
        // Row 1: [ 0, Fy, Cy]
        // Row 2: [ 0,  0,  1]
        return { Fx, 0.0f, Cx, 0.0f, Fy, Cy, 0.0f, 0.0f, 1.0f };
    }

};
