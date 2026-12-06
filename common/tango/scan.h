#ifndef TANGO_SCAN_H
#define TANGO_SCAN_H

#include <map>
#include <unordered_map>
#include "data/mesh.h"
#include "gl/glsl.h"
#include "tango/retango.h"
#include "tango/texturize.h"

namespace oc {

    class TangoScan {
    public:
        TangoScan();
        ~TangoScan();
        void Add(GridIndex index, Tango3DR_Mesh* mesh) { meshes[index] = mesh; Touch(index); }
        const std::vector<std::pair<GridIndex, Tango3DR_Mesh*> >& Added() const { return added; }
        void Clear();
        void ClearContext();
        void ClearGeometry();
        void ClearLast() { lastMerged.clear(); }
        const std::vector<Component>& Components() const { return components; }
        Tango3DR_ReconstructionContext Context() { return context; }
        // const& (review P2): the map used to be copied for every frame drawn
        const std::unordered_map<GridIndex, Tango3DR_Mesh*, GridIndexHasher>& Data() const { return meshes; }
        /** Changes whenever a block is added, replaced or removed (for GPU buffer caches). */
        uint64_t Generation() const { return generation; }
        /** Changes whenever this block's mesh is replaced; 0 if there is no such block. */
        uint64_t Version(const GridIndex& index) const {
            auto it = versions.find(index);
            return it == versions.end() ? 0 : it->second;
        }
        void Delete(std::vector<GridIndex>& toDelete);
        std::string DebugInfo();
        std::vector<Mesh> Export();
        const std::vector<GridIndex>& Last() const { return lastMerged; }
        void Merge();
        void Merge(std::vector<std::pair<GridIndex, Tango3DR_Mesh *> >& data);
        void Reset3DR(double res, double dmin, double dmax, int noise, bool clearing = true);
        /** Creates the Tango3DR context; on failure reports it (Errors) and leaves
         *  Context() null, which Update and the callers check. */
        bool Setup3DR(double res, double dmin, double dmax, int noise, bool clearing = true);
        float Resolution() { return (float)res_; }
        bool Update(Retango* depth, double timestamp, Tango3DR_Pose* t3dr_depth_pose,
                    Tango3DR_ImageBuffer* t3dr_image, Tango3DR_Pose* t3dr_image_pose,
                    bool postprocessing);
    private:
        void Touch(const GridIndex& index) { versions[index] = ++generation; }
        void Forget(const GridIndex& index) { versions.erase(index); ++generation; }
        void ForgetAll() { versions.clear(); ++generation; }
        void GenerateComponents();
        void GenerateGraph();
        void MergeComponents();

        std::vector<std::pair<GridIndex, Tango3DR_Mesh*> > added;
        std::vector<Component> components;
        Tango3DR_ReconstructionContext context = nullptr;
        std::vector<GridIndex> lastMerged;
        std::unordered_map<GridIndex, Tango3DR_Mesh*, GridIndexHasher> meshes;
        std::unordered_map<GridIndex, uint64_t, GridIndexHasher> versions;
        uint64_t generation = 0;
        std::map<std::string, Edge> xorEdges;

        //setup
        bool clearing_;
        double res_;
        double dmin_;
        double dmax_;
        int noise_;

        //profiling
        int graph;
        int compo;
        int merge;
    };
}
#endif
