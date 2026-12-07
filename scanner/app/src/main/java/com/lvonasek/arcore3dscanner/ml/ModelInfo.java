package com.lvonasek.arcore3dscanner.ml;

/**
 * The AI-depth model the app uses ("Enhance with AI depth", step 5): which file, where to get it,
 * how to check it and how to run it. The native side gets the same fields (AiDepth.nativeRebuild),
 * so another model only needs a new instance here and a new release asset.
 *
 * Models are converted with tools/ml/convert.py (see tools/ml/README.md); weights are never in git.
 */
public final class ModelInfo {

  /**
   * Base URL of the GitHub Release that hosts the model files. PLACEHOLDER: the repository is not
   * published yet. Replace OWNER/REPO and the tag when the model is uploaded as a release asset;
   * the file name and SHA-256 below must match the uploaded file.
   */
  public static final String RELEASE_URL = "https://github.com/OWNER/REPO/releases/download/ai-depth-model-1/";

  /** How the native code interprets the output (common/ml/depth_model.h DepthKind). */
  public static final int KIND_DISPARITY = 0, KIND_DEPTH = 1, KIND_METRIC_PROMPT = 2;

  public final String name;       // model family, e.g. "depth-anything-v2-small"
  public final String version;    // conversion: input size, precision, revision
  public final String file;       // file name, locally and in the release
  public final String sha256;     // of the release asset (lower-case hex)
  public final long bytes;        // size of the release asset
  public final String licence;    // licence of the weights
  public final int kind, width, height, promptWidth, promptHeight;
  public final boolean fp16;      // GPU arithmetic precision

  public ModelInfo(String name, String version, String file, String sha256, long bytes, String licence,
                   int kind, int width, int height, int promptWidth, int promptHeight, boolean fp16) {
    this.name = name;
    this.version = version;
    this.file = file;
    this.sha256 = sha256;
    this.bytes = bytes;
    this.licence = licence;
    this.kind = kind;
    this.width = width;
    this.height = height;
    this.promptWidth = promptWidth;
    this.promptHeight = promptHeight;
    this.fp16 = fp16;
  }

  public String getUrl() {
    return RELEASE_URL + file;
  }

  /**
   * The model chosen in step 5 Phase A (docs/TESTING.md, tools/ml/README.md): Depth Anything V2
   * Small (Apache-2.0), converted by tools/ml/convert.py at 518 x 294 (portrait), FP32 weights,
   * run on the GPU in FP16. The release asset must be exactly this file (SHA-256 below).
   */
  public static final ModelInfo DEFAULT = new ModelInfo(
          "depth-anything-v2-small", "518x294-fp32w-1", "da2s_518x294_fp32.tflite",
          "63fcd214d34e363dd3b2dc582d8c138d97032a5f9aff28c82a435c807f659ac2", 98228880L, "Apache-2.0",
          KIND_DISPARITY, 294, 518, 0, 0, true);
}
