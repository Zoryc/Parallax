#ifndef TANGO_TEXTURIZE_H
#define TANGO_TEXTURIZE_H

#include <mutex>
#include <string>

#include <data/dataset.h>
#include <gl/opengl.h>

namespace oc {

    class TangoTexturize {
    public:
        TangoTexturize();
        /** Adds a texture frame to the dataset. The files are written asynchronously
         *  (Dataset); the frame image may change right after this returns. */
        void Add(Image* image, double timestamp, Tango3DR_CameraCalibration* camera, const std::vector<glm::mat4>& matrix, Dataset* dataset);
        void ApplyDistortion(Tango3DR_CameraCalibration& camera, std::vector<float>& frame_distortion);
        void ApplyFrames(Dataset* dataset);
        void ApplyFrames(Dataset* dataset, std::vector<int> frames);
        Tango3DR_CameraCalibration Camera() { return camera; }
        void Clear(Dataset* dataset);
        /** Creates the texturing context; reports an error (Errors) and returns false on failure. */
        bool CreateContext(Tango3DR_Mesh* mesh, bool verbose, bool ignoreConfig);
        Tango3DR_TexturingContext Context() { return context; }
        void DeleteLast(Dataset* dataset);
        Tango3DR_Pose Extract3DRPose(glm::mat4 matrix);
        /** The progress text (a copy): the service-progress thread reads it while Undo, the AI
         *  depth rebuild or texturing set it on another thread, so both go through event_mutex. */
        std::string GetEvent() { std::lock_guard<std::mutex> lock(event_mutex); return event; }
        int GetLatestIndex(Dataset* dataset);
        /** Index of the last frame added by Add, without reading the dataset (live scan). */
        int GetLastAdded() { return poses - 1; }
        int GetWidth() { return width; }
        int GetHeight() { return height; }
        /** Loads the mesh and creates the texturing context. False (error reported, or an
         *  empty mesh) means there is nothing to texture. */
        bool Init(std::string filename, bool verbose, bool ignoreConfig);
        /** Writes the textured mesh and destroys the context. False: error reported. */
        bool Process(std::string filename, bool verbose = true, bool poisson = false);
        /** Colour calibration of the dataset state (the last frame), image scaled by 1/scale. */
        Tango3DR_CameraCalibration GetCalibration(Dataset* dataset, int scale = 1);
        void SetCalibration(Tango3DR_ReconstructionContext context, Dataset* dataset, int scale = 1);
        /** Like SetCalibration, with frame `index`'s own intrinsics from its .tms if it has them. */
        void SetCalibration(Tango3DR_ReconstructionContext context, Dataset* dataset, int index, int scale);
        void SetDistortion(bool on) { useDistortion = on; }
        void SetEvent(std::string value) { std::lock_guard<std::mutex> lock(event_mutex); event = std::move(value); }
        void SetTextureParams(int detail, int res, int count) { meshSimplification = detail, textureResolution = res; textureCount = count; }
        void UpdatePoses(Dataset* dataset);

    private:
        void DestroyContext();
        void ScaleMesh(Tango3DR_Mesh* mesh, float s);

        int poses;
        std::mutex event_mutex;   // guards event only (a leaf lock: nothing is locked inside it)
        std::string event;
        Tango3DR_CameraCalibration camera;
        Tango3DR_TexturingContext context;
        int width, height;
        double cx, cy, fx, fy;
        bool useDistortion;

        int meshSimplification;
        int textureCount;
        int textureResolution;
        float scale;
    };
}
#endif
