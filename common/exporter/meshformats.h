#ifndef EXPORTER_MESHFORMATS_H
#define EXPORTER_MESHFORMATS_H

#include <string>
#include <vector>
#include "data/mesh.h"

namespace oc {

    /**
     * Export of a saved model into other formats (review R15).
     *
     * The input is the app's textured OBJ (File3d gives one triangle soup per material,
     * with per-corner positions, normals and UVs, and the material's texture image).
     *
     * - glTF 2.0 binary (.glb): one primitive per material, vertices welded per
     *   material (same position, normal and UV), 32-bit indices, the texture files
     *   embedded unchanged (PNG/JPEG bytes), KHR_materials_unlit because the scan's
     *   textures already contain the lighting. Y up, metres, as the OBJ.
     * - binary PLY (little endian): vertices welded by position over the whole model,
     *   float x y z, nx ny nz, uchar red green blue (the texture colour at each
     *   corner's UV, averaged per welded vertex), faces as uchar count + int indices.
     */
    class MeshFormats {
    public:
        /** Writes `meshes` as .glb. Returns false (and reports an Errors entry) on failure. */
        static bool WriteGLB(std::vector<Mesh>& meshes, const std::string& path);
        /** Writes `meshes` as binary PLY with vertex colours. */
        static bool WriteBinaryPLY(std::vector<Mesh>& meshes, const std::string& path);
        /** Loads the OBJ `input` and writes `output` (.glb or .ply by its extension). */
        static bool Convert(const std::string& input, const std::string& output);
    };
}

#endif
