#ifndef ARCORE_ARCORE_H
#define ARCORE_ARCORE_H

#include <map>
#include <jni.h>
#include <arcore/camera.h>
#include <data/image.h>
#include <data/mesh.h>
#include <gl/renderer.h>

namespace oc {

    // Scanning guidance shown to the user (see ARCore::UpdateGuidance and
    // scanner/.../main/ScanGuidance.java, which mirrors these values).
    enum ScanHint {
        HINT_NONE = 0,
        HINT_TOO_FAST = 1,          // ARCore says "excessive motion", or the camera moves/turns too fast
        HINT_TURNING = 2,           // the camera turns in place: depth from motion needs sideways motion
        HINT_FEW_FEATURES = 3,      // ARCore: insufficient features
        HINT_DARK = 4,              // ARCore: insufficient light
        HINT_LITTLE_DEPTH = 5       // few fresh / confident raw depth pixels
    };

    // Counters for the camera-only depth front end. Logged once per second
    // (logcat tag "3DScanDepth") and used for the scanning hint.
    // Field names follow RoellinRacing/3DLiveScanner commit efea274.
    struct DepthTelemetry {
        int width = 0;
        int height = 0;
        int sampled = 0;            // pixels looked at in the last fresh frame
        int valid = 0;              // raw depth > 0
        int confident = 0;          // raw confidence >= threshold
        int accepted = 0;           // points produced
        int hole_filled = 0;        // low-confidence pixels filled from smoothed depth
        int rejected_outlier = 0;   // median / isolated-pixel test failed
        int rejected_range = 0;     // outside [kMinDepth, kMaxDepth]
        int acquire_status = 0;     // last ArFrame_acquireRawDepthImage16Bits status
        long long fresh_frames = 0;
        long long repeated_frames = 0;
        long long unavailable_frames = 0;
        long long smooth_frames = 0;    // ArFrame_acquireDepthImage16Bits successes
        long long smooth_fresh = 0;     // ... with a new timestamp
        long long camera_images = 0;    // CPU images used for texturing
        long long camera_image_failures = 0;
    };

    class ARCore {
    public:
        ARCore(void *env, void *context, bool faceMode, bool depthCamera = false);

        ~ARCore();

        void Clear(bool detach);

        void OnPause();

        void OnResume();

        void OnDisplayGeometryChanged(int display_rotation, int width, int height);

        void Configure(void* session, void* frame);

        float CountFrameError();

        bool Process(bool update = true);

        std::vector<glm::vec3> GetActiveAnchors();

        // Colour frame for texturing, taken from the CPU camera image (not the
        // screen), ow x oh pixels. The image covers the same view as the display, so
        // the display projection matrix describes it (see GetCameraImage in
        // arcore.cc). Returns nullptr when no CPU image is available.
        Image* GetCameraImage(int ow, int oh);

        std::vector<float> GetDistortion();

        // True when this frame will be fused (see arcore.cc).
        bool WillFuse();

        // Recording state from the caller; until it is called, WillFuse() infers it.
        void SetRecording(bool on) { recording_ = on ? 1 : 0; }

        Mesh GetFace(glm::mat4 matrix) { UpdateFace(matrix); return face_mesh; };

        static int GetHint();

        std::vector<glm::vec4> GetPointCloud() { UpdateFeaturePoints(); return points; }

        glm::mat4 GetProjection() { return projection_mat; }

        // ArFrame_getTimestamp of the current frame, in seconds.
        double GetTimestamp() { return frame_timestamp_ns * 1e-9; }

        glm::mat4 GetView() { return view_mat; }

        bool HasCoordinateSystem() { return has_coordinate_system_; }

        glm::vec3 HitTest(int x, int y);

        void RemoveFaceDetails() { face_not_all = true; }

        void RenderCamera(ARCoreCamera::Effect effect = ARCoreCamera::GRAYSCALE, int scale = 1);

        void SetNVScheme(ARCoreCamera::NightVisionScheme s) { camera.SetNVScheme(s); }

        void SetOffset(float value) { offset = value; }

        void SetResolution(float res) { resolution = res; }

        Image* GetDepthMap(bool confidence, bool increasing, int s = 1);

    private:
        glm::vec4 BackProject(const glm::mat4& sensor2world, float x, float y, float depth, float w);

        glm::mat4 GetMatrix(ArPose* ar_pose);

        glm::mat4 GetZeroTransform();

        void LogTelemetry();

        void SelectCameraConfig(bool depthCamera);

        bool UpdateAnchor();

        void UpdateFace(glm::mat4 matrix);

        void UpdateFeaturePoints();

        void UpdateGuidance();

        std::map<id3d, ArAnchor*> ar_anchor_list;
        ArSession *ar_session_ = nullptr;
        ArFrame *ar_frame_ = nullptr;
        std::pair<id3d, ArAnchor*> ar_zero_;
        Mesh face_mesh;

        ARCoreCamera camera;

        glm::mat4 view_mat;
        glm::mat4 projection_mat;
        glm::mat4 sensor_pose_;          // ArCamera_getPose (unrotated sensor frame), ARCore world
        float depth_fx_ = 0, depth_fy_ = 0, depth_cx_ = 0, depth_cy_ = 0; // texture intrinsics
        int depth_intr_w_ = 0, depth_intr_h_ = 0;
        ArTrackingState tracking_state_ = AR_TRACKING_STATE_STOPPED;
        ArTrackingFailureReason tracking_failure_ = AR_TRACKING_FAILURE_REASON_NONE;
        int64_t frame_timestamp_ns = 0;

        bool face_mode_;
        bool has_coordinate_system_;
        bool has_depth_sensor;
        std::vector<glm::vec4> points;
        float offset;
        float resolution;
        bool face_not_all = false;
        bool texture_initialized_ = false;
        bool useDepth;
        bool useDepthRaw;
        bool use_cpu_image_ = true;
        bool logged_intrinsics_ = false;
        bool logged_backprojection_ = false;
        int viewportWidth = 0;
        int viewportHeight = 0;
        int64_t lastDepthTimestamp;
        int64_t lastSmoothTimestamp = 0;
        DepthTelemetry depth_telemetry;

        // motion and depth quality for the scanning hint
        int64_t last_motion_ns = 0;
        glm::vec3 last_position = glm::vec3(0);
        glm::quat last_rotation = glm::quat(1, 0, 0, 0);
        float angular_speed = 0;     // deg/s, smoothed
        float linear_speed = 0;      // m/s, smoothed
        float depth_coverage = 0;    // share of confident raw pixels in fresh frames, smoothed
        float fresh_rate = 0;        // fresh raw depth frames per second, smoothed
        int64_t hint_since_ns = 0;
        int64_t hint_shown_ns_ = 0;
        int64_t tracking_since_ns_ = 0;
        int64_t cpu_image_ns_ = -1;          // frame whose colour came from the CPU image
        int64_t last_points_request_ns_ = 0; // last UpdateFeaturePoints (app.cc: recording)
        int recording_ = -1;                 // -1 unknown (inferred), 0 no, 1 yes
        int64_t last_fused_ns_ = 0;
        float colour_ms_ = 0;
        int64_t stats_depth_timestamp_ = 0;
        long long stats_fresh_ = 0, last_log_stats_fresh_ = 0;
        int pending_hint = HINT_NONE;
        int64_t last_log_ns = 0;
        long long last_log_fresh = 0, last_log_repeat = 0, last_log_unavail = 0;
        long long last_log_smooth = 0, last_log_smooth_fresh = 0, last_log_images = 0;
        long long frames_since_log = 0;
    };
}

#endif
