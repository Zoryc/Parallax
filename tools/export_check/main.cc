// Command-line check of the model export (common/exporter/meshformats.cc) on an arm64
// Android device: converts a saved OBJ model to .glb and .ply without the app's UI.
// Build and run with tools/export_check/run.ps1 (see docs/TESTING.md).
#include <cstdio>
#include <string>
#include "exporter/meshformats.h"
#include "thread/errors.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        printf("usage: export_check <model.obj> <output.glb|output.ply> [...]\n");
        return 2;
    }
    int failures = 0;
    for (int i = 2; i < argc; i++) {
        bool ok = oc::MeshFormats::Convert(argv[1], argv[i]);
        printf("%s -> %s: %s %s\n", argv[1], argv[i], ok ? "OK" : "FAILED", oc::Errors::Take().c_str());
        if (!ok) failures++;
    }
    return failures ? 1 : 0;
}
