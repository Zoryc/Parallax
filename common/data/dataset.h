#ifndef DATA_DATASET_H
#define DATA_DATASET_H

#include <glm/glm.hpp>
#include <tango_3d_reconstruction_api.h>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace oc {

    struct GridIndex {
        Tango3DR_GridIndex indices;

        bool operator==(const GridIndex &other) const;

        std::string toString() const {
            char buffer[32];
            sprintf(buffer, "%d %d %d", indices[0], indices[1], indices[2]);
            return "@ " + std::string(buffer);
        }
    };

    struct GridIndexHasher {
        std::size_t operator()(const oc::GridIndex &index) const {
            std::size_t val = std::hash<int>()(index.indices[0]);
            val = hash_combine(val, std::hash<int>()(index.indices[1]));
            val = hash_combine(val, std::hash<int>()(index.indices[2]));
            return val;
        }

        static std::size_t hash_combine(std::size_t val1, std::size_t val2) {
            return (val1 << 1) ^ val2;
        }
    };

    enum Pose { COLOR_CAMERA, OPENGL_CAMERA, SCREEN_CAMERA, MAX_CAMERA };

    /**
     * The scan dataset: per fused frame <n>.jpg (texture frame), <n>.mat (poses),
     * <n>.tms (timestamp, sharpness, intrinsics), <n>.pcl (point cloud), <n>.bin (mesh
     * preview for undo), plus state.txt, distortion.txt and rotation.txt.
     *
     * Writes are asynchronous on Android (review P3): every Write* serialises its data at
     * once and queues the file write on one writer thread ("3dr-writer"), so the frame
     * worker does not wait for storage. The queue is FIFO and holds a few frames; when it
     * is full the caller waits (back-pressure, no frame is lost). Every Read* first waits
     * until the queue is empty, so readers always see all earlier writes. Code that reads
     * dataset files itself (fopen) must call Flush() first.
     *
     * setprop debug.scanner.dataset_sync 1 writes synchronously (for measurements).
     */
    class Dataset {
    public:

        Dataset(std::string path);
        ~Dataset();
        std::string GetFileName(int index, std::string extension);
        std::string GetPath() { return dataset; }

        /** Waits until every queued write has reached the file system. */
        void Flush();
        /** Queued and running writer jobs (0 in sync mode). */
        int Pending();
        /** Runs a job on the writer thread, after the writes queued before it. */
        void Post(std::function<void()> job);

        std::vector<float> ReadDistortion();
        /** <index>.tms: timestamp sharpness cx cy fx fy (step 2+), only the timestamp in
         *  older datasets. Returns how many values were read (0 if there is no file). */
        int ReadFrameInfo(int index, double* values);
        /** The frame's point cloud. An empty cloud (and Errors::Report) if its .pcl is missing,
         *  e.g. the process was killed after the frame's state and pose were written but before
         *  its .pcl: callers that fuse with it check HasPointCloud first (the file exists and holds
         *  at least the point count). The timestamp is 0. */
        Tango3DR_PointCloud ReadPointCloud(int index);
        bool HasPointCloud(int index);
        /** The frame's poses; identity matrices (and an error in the log) if its .mat is
         *  missing: callers that fuse or texture with it check HasPose first. */
        std::vector<glm::mat4> ReadPose(int index);
        bool HasPose(int index);
        std::vector<std::pair<GridIndex, Tango3DR_Mesh*> > ReadPreview(int index, bool empty);
        void ReadState(int& count, int& width, int& height, double& cx, double& cy, double& fx, double& fy);
        float ReadYaw();

        void WriteDistortion(const std::vector<float>& data);
        void WritePointCloud(int index, const Tango3DR_PointCloud& t3dr_depth);
        void WritePose(int index, const std::vector<glm::mat4>& pose);
        void WritePreview(int index, const std::vector<std::pair<GridIndex, Tango3DR_Mesh*> >& preview);
        void WriteState(int count, int width, int height, double cx, double cy, double fx, double fy);
        void WriteYaw(float yaw);

        /** Writes bytes to a file (on the calling thread). */
        static bool WriteFile(const std::string& filename, const void* data, size_t size);
        /** WriteFile, and a failure goes to oc::Errors (status line, Java). */
        static bool WriteFileReported(const std::string& filename, const void* data, size_t size);

    private:
        /** Queues writing these bytes to the file (or writes now in sync mode). */
        void WriteAsync(const std::string& filename, std::string bytes, std::function<void(bool)> done = nullptr);

        std::string dataset;
        bool sync_;

    private:
        // last distortion written by this object: distortion.txt is rewritten only on change
        std::vector<float> written_distortion;
        bool distortion_written = false;
        std::atomic<bool> distortion_failed_{false};   // set on the writer thread
    };
}
#endif
